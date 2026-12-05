#include "window.h"
#include "batch_queue.h"
#include "config.h"
#include "config_panel.h"
#include "quant_engine.h"
#include "split_viewer.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    gatomicrefcount ref_count;
    char *path;
    QuantDecodedImage img;
} SharedDecoded;

static SharedDecoded *shared_decoded_new(const char *path, QuantDecodedImage *move_img) {
    SharedDecoded *sd = g_new0(SharedDecoded, 1);
    g_atomic_ref_count_init(&sd->ref_count);
    sd->path = g_strdup(path);
    sd->img = *move_img;
    memset(move_img, 0, sizeof(*move_img));
    return sd;
}

static SharedDecoded *shared_decoded_ref(SharedDecoded *sd) {
    if (sd) g_atomic_ref_count_inc(&sd->ref_count);
    return sd;
}

static void shared_decoded_unref(SharedDecoded *sd) {
    if (!sd) return;
    if (g_atomic_ref_count_dec(&sd->ref_count)) {
        quant_decoded_image_free(&sd->img);
        g_free(sd->path);
        g_free(sd);
    }
}

typedef struct {
    GtkWidget *win;
    AdwToastOverlay *toast_overlay;
    AdwOverlaySplitView *split_view;
    GtkWidget *header_stats_lbl;

    SplitViewer *viewer;
    ConfigPanel *config_panel;
    BatchQueue *queue;

    GtkWidget *btn_mode_orig;
    GtkWidget *btn_mode_split;
    GtkWidget *btn_mode_opt;
    bool syncing_mode_btns;

    QuantConfig cfg;
    SharedDecoded *current_decoded;
    QuantOutputResult current_output;

    gint preview_gen;
    guint debounce_id;
} AppState;

static void show_toast(AppState *st, const char *msg) {
    if (!st || !st->toast_overlay || !msg) return;
    AdwToast *toast = adw_toast_new(msg);
    adw_toast_set_timeout(toast, 3);
    adw_toast_overlay_add_toast(st->toast_overlay, toast);
}

static void update_header_stats(AppState *st) {
    if (!st->current_decoded) {
        gtk_label_set_text(GTK_LABEL(st->header_stats_lbl), "No image selected");
        return;
    }

    char obuf[32];
    quant_format_bytes(st->current_decoded->img.file_size, obuf, sizeof(obuf));

    if (!st->current_output.ok) {
        char buf[128];
        snprintf(buf, sizeof(buf), "%dx%d • %s • %s",
                 st->current_decoded->img.width,
                 st->current_decoded->img.height,
                 st->current_decoded->img.format_label,
                 obuf);
        gtk_label_set_text(GTK_LABEL(st->header_stats_lbl), buf);
        return;
    }

    char cbuf[32];
    quant_format_bytes(st->current_output.png_size, cbuf, sizeof(cbuf));
    double pct = 0.0;
    if (st->current_decoded->img.file_size > 0) {
        pct = 100.0 * (1.0 - (double)st->current_output.png_size / (double)st->current_decoded->img.file_size);
    }

    char buf[160];
    snprintf(buf, sizeof(buf), "%s → %s (%+.1f%%) • Q=%d • %d colors (%d-bit)",
             obuf, cbuf, -pct,
             st->current_output.quality_score,
             st->current_output.palette_colors,
             st->current_output.bit_depth);
    gtk_label_set_text(GTK_LABEL(st->header_stats_lbl), buf);
}

typedef struct {
    AppState *st;
    gint gen;
    SharedDecoded *sd;
    QuantConfig cfg;
    QuantOutputResult res;
} PreviewTask;

static bool preview_cancel_check(void *user_data) {
    PreviewTask *pt = (PreviewTask *)user_data;
    return g_atomic_int_get(&pt->st->preview_gen) != pt->gen;
}

static gboolean on_preview_done_idle(gpointer data) {
    PreviewTask *pt = (PreviewTask *)data;
    AppState *st = pt->st;

    if (g_atomic_int_get(&st->preview_gen) == pt->gen &&
        st->current_decoded == pt->sd) {
        split_viewer_set_loading(st->viewer, false);

        if (pt->res.ok && !pt->res.aborted) {
            quant_output_result_free(&st->current_output);
            st->current_output = pt->res;
            memset(&pt->res, 0, sizeof(pt->res));

            split_viewer_update_optimized(
                st->viewer,
                st->current_output.rgba_preview,
                st->current_output.width,
                st->current_output.height
            );

            char obuf[32], cbuf[32], orig_badge[96], opt_badge[128];
            quant_format_bytes(st->current_decoded->img.file_size, obuf, sizeof(obuf));
            quant_format_bytes(st->current_output.png_size, cbuf, sizeof(cbuf));
            snprintf(orig_badge, sizeof(orig_badge), "ORIGINAL • %dx%d • %s",
                     st->current_decoded->img.width,
                     st->current_decoded->img.height,
                     obuf);

            double pct = 0.0;
            if (st->current_decoded->img.file_size > 0) {
                pct = 100.0 * (1.0 - (double)st->current_output.png_size / (double)st->current_decoded->img.file_size);
            }

            if (st->current_output.quality_too_low) {
                snprintf(opt_badge, sizeof(opt_badge),
                         "OPTIMIZED • %s • Q%d (< min %d)",
                         cbuf, st->current_output.quality_score, st->cfg.quality_min);
            } else if (st->current_output.skipped_larger) {
                snprintf(opt_badge, sizeof(opt_badge),
                         "OPTIMIZED • %s (+larger) • Q%d",
                         cbuf, st->current_output.quality_score);
            } else {
                snprintf(opt_badge, sizeof(opt_badge),
                         "OPTIMIZED • %s (−%.1f%%) • Q%d • %dc",
                         cbuf, pct, st->current_output.quality_score, st->current_output.palette_colors);
            }

            split_viewer_set_badges(
                st->viewer,
                orig_badge,
                opt_badge,
                st->current_output.quality_too_low || st->current_output.skipped_larger
            );

            batch_queue_update_estimate(
                st->queue,
                st->current_decoded->path,
                st->current_decoded->img.file_size,
                st->current_output.png_size,
                st->current_output.quality_score,
                st->current_output.palette_colors,
                st->current_output.quality_too_low,
                st->current_output.skipped_larger
            );

            update_header_stats(st);
        } else if (!pt->res.aborted) {
            char opt_badge[300];
            snprintf(opt_badge, sizeof(opt_badge), "Error: %s",
                     pt->res.error_msg[0] ? pt->res.error_msg : "Quantization failed");
            split_viewer_set_badges(st->viewer, NULL, opt_badge, true);
            update_header_stats(st);
        }
    }

    quant_output_result_free(&pt->res);
    shared_decoded_unref(pt->sd);
    g_free(pt);
    return G_SOURCE_REMOVE;
}

static gpointer preview_thread_fn(gpointer data) {
    PreviewTask *pt = (PreviewTask *)data;
    if (g_atomic_int_get(&pt->st->preview_gen) == pt->gen) {
        quant_compress_image(
            &pt->sd->img,
            &pt->cfg,
            true,
            preview_cancel_check,
            pt,
            &pt->res
        );
    } else {
        pt->res.aborted = true;
    }
    g_idle_add(on_preview_done_idle, pt);
    return NULL;
}

static gboolean launch_preview_debounced(gpointer data) {
    AppState *st = (AppState *)data;
    st->debounce_id = 0;

    if (!st->current_decoded) return G_SOURCE_REMOVE;

    gint gen = g_atomic_int_get(&st->preview_gen);
    split_viewer_set_loading(st->viewer, true);

    PreviewTask *pt = g_new0(PreviewTask, 1);
    pt->st = st;
    pt->gen = gen;
    pt->sd = shared_decoded_ref(st->current_decoded);
    pt->cfg = st->cfg;

    GThread *t = g_thread_new("preview-quant", preview_thread_fn, pt);
    g_thread_unref(t);
    return G_SOURCE_REMOVE;
}

static void schedule_live_preview(AppState *st, bool immediate) {
    if (st->debounce_id) {
        g_source_remove(st->debounce_id);
        st->debounce_id = 0;
    }
    g_atomic_int_inc(&st->preview_gen);
    if (!st->current_decoded) return;

    if (immediate) {
        launch_preview_debounced(st);
    } else {
        st->debounce_id = g_timeout_add(45, launch_preview_debounced, st);
    }
}

static void on_queue_select(const char *path, gpointer user_data) {
    AppState *st = (AppState *)user_data;

    if (st->debounce_id) {
        g_source_remove(st->debounce_id);
        st->debounce_id = 0;
    }
    g_atomic_int_inc(&st->preview_gen);

    shared_decoded_unref(st->current_decoded);
    st->current_decoded = NULL;
    quant_output_result_free(&st->current_output);

    if (!path) {
        split_viewer_clear(st->viewer);
        split_viewer_set_loading(st->viewer, false);
        update_header_stats(st);
        return;
    }

    char *err = NULL;
    QuantDecodedImage dec = {0};
    if (!quant_decode_file(path, &dec, &err)) {
        split_viewer_clear(st->viewer);
        split_viewer_set_loading(st->viewer, false);
        batch_queue_mark_error(st->queue, path, err ? err : "Failed to decode");
        show_toast(st, err ? err : "Failed to decode image");
        g_free(err);
        update_header_stats(st);
        return;
    }

    st->current_decoded = shared_decoded_new(path, &dec);

    char obuf[32], orig_badge[96];
    quant_format_bytes(st->current_decoded->img.file_size, obuf, sizeof(obuf));
    snprintf(orig_badge, sizeof(orig_badge), "ORIGINAL • %dx%d • %s",
             st->current_decoded->img.width,
             st->current_decoded->img.height,
             obuf);
    split_viewer_set_badges(st->viewer, orig_badge, "OPTIMIZED • Quantizing…", false);
    split_viewer_set_images(
        st->viewer,
        st->current_decoded->img.rgba,
        st->current_decoded->img.width,
        st->current_decoded->img.height,
        NULL, 0, 0
    );
    update_header_stats(st);
    schedule_live_preview(st, true);
}

static const QuantConfig *on_queue_get_cfg(gpointer user_data) {
    AppState *st = (AppState *)user_data;
    return &st->cfg;
}

static void on_export_single(gpointer user_data) {
    AppState *st = (AppState *)user_data;
    if (!st->current_decoded) {
        show_toast(st, "Select an image first");
        return;
    }

    QuantOutputResult tmp_res = {0};
    const QuantOutputResult *use_res = &st->current_output;
    if (!use_res->ok || use_res->aborted) {
        quant_compress_image(&st->current_decoded->img, &st->cfg, false, NULL, NULL, &tmp_res);
        use_res = &tmp_res;
    }

    if (use_res->quality_too_low) {
        show_toast(st, "Skipped: quality below configured minimum");
        batch_queue_mark_skipped(st->queue, st->current_decoded->path, "Quality below min");
        quant_output_result_free(&tmp_res);
        return;
    }
    if (!use_res->ok) {
        show_toast(st, use_res->error_msg[0] ? use_res->error_msg : "Compression failed");
        quant_output_result_free(&tmp_res);
        return;
    }
    if (use_res->skipped_larger) {
        show_toast(st, "Skipped: output is not smaller than original");
        batch_queue_mark_skipped(st->queue, st->current_decoded->path, "Output not smaller");
        quant_output_result_free(&tmp_res);
        return;
    }

    char *out_path = quant_build_output_path(st->current_decoded->path, &st->cfg);
    if (st->cfg.output_mode == OUTPUT_MODE_FOLDER && st->cfg.output_folder[0] != '\0') {
        quant_recent_paths_add(st->cfg.output_folder);
    }
    bool overwrite = st->cfg.overwrite_existing || (st->cfg.output_mode == OUTPUT_MODE_OVERWRITE);
    char *err = NULL;
    if (quant_write_file_atomic(out_path, use_res->png_bytes, use_res->png_size, overwrite, &err)) {
        batch_queue_mark_saved(
            st->queue,
            st->current_decoded->path,
            st->current_decoded->img.file_size,
            use_res->png_size,
            use_res->quality_score,
            use_res->palette_colors,
            out_path
        );
        char *base = g_path_get_basename(out_path);
        char cbuf[32];
        quant_format_bytes(use_res->png_size, cbuf, sizeof(cbuf));
        char msg[192];
        snprintf(msg, sizeof(msg), "Saved %s (%s)", base, cbuf);
        show_toast(st, msg);
        g_free(base);
    } else {
        show_toast(st, err ? err : "Failed to save file");
        g_free(err);
    }
    g_free(out_path);
    quant_output_result_free(&tmp_res);
}

static void on_batch_done(int saved, int skipped, int errors, size_t total_orig, size_t total_opt, gpointer user_data) {
    AppState *st = (AppState *)user_data;
    char b1[32], b2[32];
    quant_format_bytes(total_orig, b1, sizeof(b1));
    quant_format_bytes(total_opt, b2, sizeof(b2));
    double pct = total_orig > 0 ? 100.0 * (1.0 - (double)total_opt / (double)total_orig) : 0.0;
    char msg[192];
    snprintf(msg, sizeof(msg), "Batch complete: %d saved, %d skipped, %d errors (%s → %s, −%.1f%%)",
             saved, skipped, errors, b1, b2, pct);
    show_toast(st, msg);
}

static void on_config_changed(const QuantConfig *cfg, gpointer user_data) {
    AppState *st = (AppState *)user_data;
    bool output_changed = (st->cfg.output_mode != cfg->output_mode) ||
                          (strcmp(st->cfg.output_folder, cfg->output_folder) != 0);
    st->cfg = *cfg;
    if (output_changed) {
        batch_queue_sync_save_path(st->queue, &st->cfg);
    }
    schedule_live_preview(st, false);
}

static void on_sidebar_save_path_changed(const char *folder_path, gpointer user_data) {
    AppState *st = (AppState *)user_data;
    if (folder_path && folder_path[0] != '\0') {
        st->cfg.output_mode = OUTPUT_MODE_FOLDER;
        snprintf(st->cfg.output_folder, sizeof(st->cfg.output_folder), "%s", folder_path);
    } else {
        st->cfg.output_folder[0] = '\0';
        if (st->cfg.output_mode == OUTPUT_MODE_FOLDER) {
            st->cfg.output_mode = OUTPUT_MODE_SUFFIX;
        }
    }
    config_panel_set_config(st->config_panel, &st->cfg);
}

static void on_save_default_toast(gpointer user_data) {
    AppState *st = (AppState *)user_data;
    show_toast(st, "Current settings saved as your startup default");
}

/* --- View Option Row Handlers --- */

static void sync_mode_buttons(AppState *st, SplitViewMode mode) {
    st->syncing_mode_btns = true;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(st->btn_mode_orig), mode == VIEW_MODE_ORIGINAL);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(st->btn_mode_split), mode == VIEW_MODE_SPLIT);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(st->btn_mode_opt), mode == VIEW_MODE_OPTIMIZED);
    st->syncing_mode_btns = false;
}

static void on_mode_orig_toggled(GtkToggleButton *btn, gpointer data) {
    AppState *st = (AppState *)data;
    if (st->syncing_mode_btns || !gtk_toggle_button_get_active(btn)) return;
    split_viewer_set_mode(st->viewer, VIEW_MODE_ORIGINAL);
    sync_mode_buttons(st, VIEW_MODE_ORIGINAL);
}

static void on_mode_split_toggled(GtkToggleButton *btn, gpointer data) {
    AppState *st = (AppState *)data;
    if (st->syncing_mode_btns || !gtk_toggle_button_get_active(btn)) return;
    split_viewer_set_mode(st->viewer, VIEW_MODE_SPLIT);
    sync_mode_buttons(st, VIEW_MODE_SPLIT);
}

static void on_mode_opt_toggled(GtkToggleButton *btn, gpointer data) {
    AppState *st = (AppState *)data;
    if (st->syncing_mode_btns || !gtk_toggle_button_get_active(btn)) return;
    split_viewer_set_mode(st->viewer, VIEW_MODE_OPTIMIZED);
    sync_mode_buttons(st, VIEW_MODE_OPTIMIZED);
}

static void on_reset_nub_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    AppState *st = (AppState *)data;
    split_viewer_set_mode(st->viewer, VIEW_MODE_SPLIT);
    split_viewer_reset_nub(st->viewer);
    sync_mode_buttons(st, VIEW_MODE_SPLIT);
}

static void on_reset_config_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    AppState *st = (AppState *)data;
    quant_config_load_default(&st->cfg);
    config_panel_set_config(st->config_panel, &st->cfg);
    batch_queue_sync_save_path(st->queue, &st->cfg);
    schedule_live_preview(st, true);
    show_toast(st, quant_config_has_user_default()
                   ? "Reset to your saved default configuration"
                   : "Reset to Balanced default configuration");
}

/* --- Drag and Drop --- */

static gboolean on_drop_files(GtkDropTarget *target, const GValue *value, double x, double y, gpointer data) {
    (void)target;
    (void)x;
    (void)y;
    AppState *st = (AppState *)data;
    if (G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST)) {
        GSList *files = g_value_get_boxed(value);
        for (GSList *l = files; l != NULL; l = l->next) {
            GFile *f = G_FILE(l->data);
            char *path = g_file_get_path(f);
            if (path) {
                batch_queue_add_paths_recursive(st->queue, path, true);
                g_free(path);
            }
        }
        return TRUE;
    }
    return FALSE;
}

/* --- Header Actions --- */

static void on_toggle_sidebar_clicked(GtkToggleButton *btn, gpointer data) {
    AppState *st = (AppState *)data;
    adw_overlay_split_view_set_show_sidebar(st->split_view, gtk_toggle_button_get_active(btn));
}

static void on_theme_cycle_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    (void)data;
    AdwStyleManager *sm = adw_style_manager_get_default();
    AdwColorScheme cur = adw_style_manager_get_color_scheme(sm);
    if (cur == ADW_COLOR_SCHEME_DEFAULT || cur == ADW_COLOR_SCHEME_PREFER_DARK) {
        adw_style_manager_set_color_scheme(sm, ADW_COLOR_SCHEME_FORCE_LIGHT);
    } else if (cur == ADW_COLOR_SCHEME_FORCE_LIGHT) {
        adw_style_manager_set_color_scheme(sm, ADW_COLOR_SCHEME_FORCE_DARK);
    } else {
        adw_style_manager_set_color_scheme(sm, ADW_COLOR_SCHEME_DEFAULT);
    }
}

static void on_factory_reset_action(GSimpleAction *act, GVariant *param, gpointer data) {
    (void)act;
    (void)param;
    AppState *st = (AppState *)data;
    quant_config_reset_factory_default();
    quant_config_init_factory(&st->cfg);
    config_panel_set_config(st->config_panel, &st->cfg);
    batch_queue_sync_save_path(st->queue, &st->cfg);
    schedule_live_preview(st, true);
    show_toast(st, "Restored factory default configuration");
}

static void on_about_action(GSimpleAction *act, GVariant *param, gpointer data) {
    (void)act;
    (void)param;
    AppState *st = (AppState *)data;
    adw_show_about_dialog(
        st->win,
        "application-name", "PixelSteam Studio",
        "version", "1.0.0",
        "developer-name", "Powered by libimagequant 2.18.0",
        "comments", "Modern batch & single PNG lossy palette compressor with live split comparison viewer.",
        "website", "https://github.com/kornelski/pngquant",
        "license-type", GTK_LICENSE_GPL_3_0,
        NULL
    );
}

static gboolean on_key_pressed(
    GtkEventControllerKey *ctrl,
    guint keyval,
    guint keycode,
    GdkModifierType state,
    gpointer data
) {
    (void)ctrl;
    (void)keycode;
    AppState *st = (AppState *)data;
    bool ctrl_down = (state & GDK_CONTROL_MASK) != 0;

    if (!ctrl_down) {
        /* Ignore single-key shortcuts while typing inside an Entry/SpinButton */
        GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(st->win));
        if (focus && (GTK_IS_EDITABLE(focus) || GTK_IS_TEXT(focus))) {
            return FALSE;
        }
        if (keyval == GDK_KEY_1) {
            split_viewer_set_mode(st->viewer, VIEW_MODE_ORIGINAL);
            sync_mode_buttons(st, VIEW_MODE_ORIGINAL);
            return TRUE;
        } else if (keyval == GDK_KEY_2) {
            split_viewer_set_mode(st->viewer, VIEW_MODE_SPLIT);
            sync_mode_buttons(st, VIEW_MODE_SPLIT);
            return TRUE;
        } else if (keyval == GDK_KEY_3) {
            split_viewer_set_mode(st->viewer, VIEW_MODE_OPTIMIZED);
            sync_mode_buttons(st, VIEW_MODE_OPTIMIZED);
            return TRUE;
        } else if (keyval == GDK_KEY_0) {
            on_reset_nub_clicked(NULL, st);
            return TRUE;
        }
    } else {
        if (keyval == GDK_KEY_s || keyval == GDK_KEY_S) {
            if (state & GDK_SHIFT_MASK) {
                batch_queue_start_batch(st->queue);
            } else {
                on_export_single(st);
            }
            return TRUE;
        }
    }
    return FALSE;
}

static void on_window_destroy(GtkWidget *w, gpointer data) {
    (void)w;
    AppState *st = (AppState *)data;
    if (st->debounce_id) g_source_remove(st->debounce_id);
    g_atomic_int_inc(&st->preview_gen);
    shared_decoded_unref(st->current_decoded);
    quant_output_result_free(&st->current_output);
    g_free(st);
}

GtkWidget *app_window_new(AdwApplication *app) {
    AppState *st = g_new0(AppState, 1);
    quant_config_load_default(&st->cfg);

    st->win = adw_application_window_new(GTK_APPLICATION(app));
    gtk_window_set_title(GTK_WINDOW(st->win), "PixelSteam Studio");
    gtk_window_set_default_size(GTK_WINDOW(st->win), 1240, 840);
    g_object_set_data(G_OBJECT(st->win), "app-state", st);
    g_signal_connect(st->win, "destroy", G_CALLBACK(on_window_destroy), st);

    /* Window actions */
    static const GActionEntry win_actions[] = {
        {"factory-reset", on_factory_reset_action, NULL, NULL, NULL, {0}},
        {"about", on_about_action, NULL, NULL, NULL, {0}},
    };
    g_action_map_add_action_entries(G_ACTION_MAP(st->win), win_actions, G_N_ELEMENTS(win_actions), st);

    /* Root ToolbarView inside ToastOverlay */
    GtkWidget *toolbar_view = adw_toolbar_view_new();
    GtkWidget *header = adw_header_bar_new();

    GtkWidget *sidebar_btn = gtk_toggle_button_new();
    gtk_button_set_icon_name(GTK_BUTTON(sidebar_btn), "sidebar-show-symbolic");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(sidebar_btn), TRUE);
    gtk_widget_set_tooltip_text(sidebar_btn, "Toggle batch queue sidebar");
    g_signal_connect(sidebar_btn, "toggled", G_CALLBACK(on_toggle_sidebar_clicked), st);
    adw_header_bar_pack_start(ADW_HEADER_BAR(header), sidebar_btn);

    /* Title + Live Stats Pill */
    GtkWidget *title_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *app_title = gtk_label_new("PixelSteam Studio");
    gtk_widget_add_css_class(app_title, "title");
    st->header_stats_lbl = gtk_label_new("No image selected");
    gtk_widget_add_css_class(st->header_stats_lbl, "header-stats-pill");
    gtk_widget_add_css_class(st->header_stats_lbl, "monospace");
    gtk_box_append(GTK_BOX(title_box), app_title);
    gtk_box_append(GTK_BOX(title_box), st->header_stats_lbl);
    adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), title_box);

    /* Right header buttons */
    GtkWidget *theme_btn = gtk_button_new_from_icon_name("weather-clear-night-symbolic");
    gtk_widget_set_tooltip_text(theme_btn, "Switch Light / Dark / System theme");
    g_signal_connect(theme_btn, "clicked", G_CALLBACK(on_theme_cycle_clicked), st);

    GMenu *menu = g_menu_new();
    g_menu_append(menu, "Restore Factory Defaults", "win.factory-reset");
    g_menu_append(menu, "About PixelSteam Studio", "win.about");
    GtkWidget *menu_btn = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu_btn), "open-menu-symbolic");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menu_btn), G_MENU_MODEL(menu));
    g_object_unref(menu);

    adw_header_bar_pack_end(ADW_HEADER_BAR(header), menu_btn);
    adw_header_bar_pack_end(ADW_HEADER_BAR(header), theme_btn);
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), header);

    /* OverlaySplitView: Sidebar (Batch Queue) + Content (Viewer + View Row + Config) */
    st->split_view = ADW_OVERLAY_SPLIT_VIEW(adw_overlay_split_view_new());
    adw_overlay_split_view_set_min_sidebar_width(st->split_view, 270);
    adw_overlay_split_view_set_max_sidebar_width(st->split_view, 360);

    st->queue = batch_queue_new(GTK_WINDOW(st->win));
    batch_queue_set_callbacks(st->queue, on_queue_select, on_queue_get_cfg, on_export_single, on_batch_done, st);
    batch_queue_set_save_path_callback(st->queue, on_sidebar_save_path_changed, st);
    batch_queue_sync_save_path(st->queue, &st->cfg);
    adw_overlay_split_view_set_sidebar(st->split_view, batch_queue_widget(st->queue));

    /* Main Workspace Box */
    GtkWidget *main_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(main_box, 12);
    gtk_widget_set_margin_end(main_box, 12);
    gtk_widget_set_margin_top(main_box, 10);
    gtk_widget_set_margin_bottom(main_box, 12);

    /* 1. Live Split Comparison Viewer */
    st->viewer = split_viewer_new();
    gtk_widget_set_size_request(split_viewer_widget(st->viewer), -1, 300);
    gtk_box_append(GTK_BOX(main_box), split_viewer_widget(st->viewer));

    /* 2. View Option Row */
    GtkWidget *view_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(view_row, "view-option-row");

    GtkWidget *mode_group = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(mode_group, "linked");

    st->btn_mode_orig = gtk_toggle_button_new_with_label("Original Only");
    gtk_widget_set_tooltip_text(st->btn_mode_orig, "Display only original image (Key: 1)");
    st->btn_mode_split = gtk_toggle_button_new_with_label("Split Nub");
    gtk_widget_set_tooltip_text(st->btn_mode_split, "Display split comparison with draggable nub (Key: 2)");
    st->btn_mode_opt = gtk_toggle_button_new_with_label("Optimized Only");
    gtk_widget_set_tooltip_text(st->btn_mode_opt, "Display only optimized image (Key: 3)");

    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(st->btn_mode_split), TRUE);
    g_signal_connect(st->btn_mode_orig, "toggled", G_CALLBACK(on_mode_orig_toggled), st);
    g_signal_connect(st->btn_mode_split, "toggled", G_CALLBACK(on_mode_split_toggled), st);
    g_signal_connect(st->btn_mode_opt, "toggled", G_CALLBACK(on_mode_opt_toggled), st);

    gtk_box_append(GTK_BOX(mode_group), st->btn_mode_orig);
    gtk_box_append(GTK_BOX(mode_group), st->btn_mode_split);
    gtk_box_append(GTK_BOX(mode_group), st->btn_mode_opt);

    GtkWidget *reset_nub_btn = gtk_button_new_with_label("Reset Nub Position");
    gtk_widget_set_tooltip_text(reset_nub_btn, "Center the split nub at 50% (Key: 0)");
    g_signal_connect(reset_nub_btn, "clicked", G_CALLBACK(on_reset_nub_clicked), st);

    GtkWidget *row_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(row_spacer, TRUE);

    GtkWidget *reset_cfg_btn = gtk_button_new_with_label("Reset Config");
    gtk_widget_set_tooltip_text(reset_cfg_btn, "Reset all sliders and options to default configuration");
    g_signal_connect(reset_cfg_btn, "clicked", G_CALLBACK(on_reset_config_clicked), st);

    gtk_box_append(GTK_BOX(view_row), mode_group);
    gtk_box_append(GTK_BOX(view_row), reset_nub_btn);
    gtk_box_append(GTK_BOX(view_row), row_spacer);
    gtk_box_append(GTK_BOX(view_row), reset_cfg_btn);
    gtk_box_append(GTK_BOX(main_box), view_row);

    /* 3. Config Editor */
    st->config_panel = config_panel_new(&st->cfg, GTK_WINDOW(st->win));
    config_panel_set_on_changed(st->config_panel, on_config_changed, st);
    config_panel_set_on_save_default(st->config_panel, on_save_default_toast, st);

    GtkWidget *cfg_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(cfg_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(cfg_scroll), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(cfg_scroll), 300);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(cfg_scroll), config_panel_widget(st->config_panel));
    gtk_box_append(GTK_BOX(main_box), cfg_scroll);

    adw_overlay_split_view_set_content(st->split_view, main_box);
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar_view), GTK_WIDGET(st->split_view));

    st->toast_overlay = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
    adw_toast_overlay_set_child(st->toast_overlay, toolbar_view);
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(st->win), GTK_WIDGET(st->toast_overlay));

    /* Drag and drop files/folders anywhere on window */
    GtkDropTarget *drop = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
    g_signal_connect(drop, "drop", G_CALLBACK(on_drop_files), st);
    gtk_widget_add_controller(st->win, GTK_EVENT_CONTROLLER(drop));

    /* Keyboard shortcuts */
    GtkEventController *keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), st);
    gtk_widget_add_controller(st->win, keys);

    return st->win;
}

void app_window_open_path(GtkWidget *win, const char *path) {
    AppState *st = (AppState *)g_object_get_data(G_OBJECT(win), "app-state");
    if (!st || !path) return;
    batch_queue_add_paths_recursive(st->queue, path, true);
}
