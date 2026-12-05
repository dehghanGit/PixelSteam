#include "config_panel.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

struct _ConfigPanel {
    GtkWidget *root;
    GtkWindow *parent_window;
    QuantConfig cfg;
    bool updating;

    ConfigChangedCb on_changed;
    gpointer on_changed_data;
    ConfigActionCb on_save_default;
    gpointer on_save_default_data;

    GtkWidget *preset_dropdown;
    GtkWidget *default_badge;

    GtkAdjustment *adj_qmin;
    GtkAdjustment *adj_qmax;
    GtkAdjustment *adj_colors;
    GtkAdjustment *adj_speed;
    GtkAdjustment *adj_dither;
    GtkAdjustment *adj_posterize;

    GtkWidget *sw_strip;
    GtkWidget *sw_fast_zlib;
    GtkWidget *sw_skip_larger;
    GtkWidget *sw_iebug;
    GtkWidget *sw_transbug;

    GtkWidget *sw_resize;
    GtkWidget *resize_box;
    GtkAdjustment *adj_resize_w;
    GtkAdjustment *adj_resize_h;

    GtkWidget *output_mode_dd;
    GtkWidget *suffix_entry;
    GtkWidget *folder_row;
    GtkWidget *folder_label;
    GtkWidget *sw_overwrite;
};

static void emit_changed(ConfigPanel *cp) {
    if (cp->updating) return;
    if (cp->on_changed) {
        cp->on_changed(&cp->cfg, cp->on_changed_data);
    }
}

static void sync_preset_dropdown(ConfigPanel *cp) {
    size_t count = 0;
    quant_presets_get(&count);
    int match = quant_config_matching_preset(&cp->cfg);
    cp->updating = true;
    if (match >= 0) {
        gtk_drop_down_set_selected(GTK_DROP_DOWN(cp->preset_dropdown), (guint)match);
    } else {
        gtk_drop_down_set_selected(GTK_DROP_DOWN(cp->preset_dropdown), (guint)count);
    }
    cp->updating = false;
}

static void on_adj_changed(GtkAdjustment *adj, gpointer data) {
    (void)adj;
    ConfigPanel *cp = (ConfigPanel *)data;
    if (cp->updating) return;

    cp->updating = true;
    int qmin = (int)lround(gtk_adjustment_get_value(cp->adj_qmin));
    int qmax = (int)lround(gtk_adjustment_get_value(cp->adj_qmax));
    if (adj == cp->adj_qmin && qmin > qmax) {
        qmax = qmin;
        gtk_adjustment_set_value(cp->adj_qmax, qmax);
    } else if (adj == cp->adj_qmax && qmax < qmin) {
        qmin = qmax;
        gtk_adjustment_set_value(cp->adj_qmin, qmin);
    }

    cp->cfg.quality_min = qmin;
    cp->cfg.quality_max = qmax;
    cp->cfg.max_colors = (int)lround(gtk_adjustment_get_value(cp->adj_colors));
    cp->cfg.speed = (int)lround(gtk_adjustment_get_value(cp->adj_speed));
    cp->cfg.dithering = gtk_adjustment_get_value(cp->adj_dither);
    cp->cfg.posterize = (int)lround(gtk_adjustment_get_value(cp->adj_posterize));
    cp->cfg.resize_max_width = (int)lround(gtk_adjustment_get_value(cp->adj_resize_w));
    cp->cfg.resize_max_height = (int)lround(gtk_adjustment_get_value(cp->adj_resize_h));
    quant_config_sanitize(&cp->cfg);
    cp->updating = false;

    sync_preset_dropdown(cp);
    emit_changed(cp);
}

static void on_switch_toggled(GObject *obj, GParamSpec *pspec, gpointer data) {
    (void)obj;
    (void)pspec;
    ConfigPanel *cp = (ConfigPanel *)data;
    if (cp->updating) return;

    cp->cfg.strip_metadata = gtk_switch_get_active(GTK_SWITCH(cp->sw_strip));
    cp->cfg.fast_zlib = gtk_switch_get_active(GTK_SWITCH(cp->sw_fast_zlib));
    cp->cfg.skip_if_larger = gtk_switch_get_active(GTK_SWITCH(cp->sw_skip_larger));
    cp->cfg.ie_bug = gtk_switch_get_active(GTK_SWITCH(cp->sw_iebug));
    cp->cfg.last_index_transparent = gtk_switch_get_active(GTK_SWITCH(cp->sw_transbug));
    cp->cfg.resize_enabled = gtk_switch_get_active(GTK_SWITCH(cp->sw_resize));
    cp->cfg.overwrite_existing = gtk_switch_get_active(GTK_SWITCH(cp->sw_overwrite));

    gtk_widget_set_sensitive(cp->resize_box, cp->cfg.resize_enabled);
    sync_preset_dropdown(cp);
    emit_changed(cp);
}

static void on_preset_selected(GObject *obj, GParamSpec *pspec, gpointer data) {
    (void)pspec;
    ConfigPanel *cp = (ConfigPanel *)data;
    if (cp->updating) return;

    guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(obj));
    size_t count = 0;
    const QuantPreset *presets = quant_presets_get(&count);
    if (sel < count) {
        QuantConfig next = cp->cfg;
        quant_config_apply_preset(&next, &presets[sel]);
        config_panel_set_config(cp, &next);
        emit_changed(cp);
    }
}

static void on_color_chip_clicked(GtkButton *btn, gpointer data) {
    ConfigPanel *cp = (ConfigPanel *)data;
    int val = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "color-val"));
    gtk_adjustment_set_value(cp->adj_colors, (double)val);
}

static void on_output_mode_selected(GObject *obj, GParamSpec *pspec, gpointer data) {
    (void)pspec;
    ConfigPanel *cp = (ConfigPanel *)data;
    if (cp->updating) return;

    guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(obj));
    cp->cfg.output_mode = (QuantOutputMode)sel;
    gtk_widget_set_visible(cp->suffix_entry, sel == OUTPUT_MODE_SUFFIX);
    gtk_widget_set_visible(cp->folder_row, sel == OUTPUT_MODE_FOLDER);
    emit_changed(cp);
}

static void on_suffix_changed(GtkEditable *editable, gpointer data) {
    ConfigPanel *cp = (ConfigPanel *)data;
    if (cp->updating) return;
    const char *txt = gtk_editable_get_text(editable);
    snprintf(cp->cfg.output_suffix, sizeof(cp->cfg.output_suffix), "%s", txt ? txt : "");
    emit_changed(cp);
}

static void on_folder_chosen(GObject *source, GAsyncResult *res, gpointer data) {
    ConfigPanel *cp = (ConfigPanel *)data;
    GtkFileDialog *dlg = GTK_FILE_DIALOG(source);
    GFile *folder = gtk_file_dialog_select_folder_finish(dlg, res, NULL);
    if (folder) {
        char *path = g_file_get_path(folder);
        if (path) {
            snprintf(cp->cfg.output_folder, sizeof(cp->cfg.output_folder), "%s", path);
            gtk_label_set_text(GTK_LABEL(cp->folder_label), path);
            quant_recent_paths_add(path);
            g_free(path);
            emit_changed(cp);
        }
        g_object_unref(folder);
    }
}

static void on_pick_folder_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    ConfigPanel *cp = (ConfigPanel *)data;
    GtkFileDialog *dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Select Output Folder");
    gtk_file_dialog_select_folder(dlg, cp->parent_window, NULL, on_folder_chosen, cp);
    g_object_unref(dlg);
}

static void on_save_default_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    ConfigPanel *cp = (ConfigPanel *)data;
    if (quant_config_save_as_default(&cp->cfg)) {
        gtk_widget_set_visible(cp->default_badge, TRUE);
        if (cp->on_save_default) {
            cp->on_save_default(cp->on_save_default_data);
        }
    }
}

static GtkWidget *make_slider_row(
    const char *title,
    const char *tooltip,
    GtkAdjustment *adj,
    int digits,
    GtkWidget *extra_widget
) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_tooltip_text(box, tooltip);

    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *lbl = gtk_label_new(title);
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_widget_set_hexpand(lbl, TRUE);
    gtk_widget_add_css_class(lbl, "caption-heading");
    gtk_box_append(GTK_BOX(top), lbl);

    if (extra_widget) {
        gtk_box_append(GTK_BOX(top), extra_widget);
    }

    GtkWidget *spin = gtk_spin_button_new(adj, gtk_adjustment_get_step_increment(adj), (guint)digits);
    gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(spin), TRUE);
    gtk_widget_set_size_request(spin, 78, -1);
    gtk_widget_add_css_class(spin, "monospace");
    gtk_box_append(GTK_BOX(top), spin);

    GtkWidget *scale = gtk_scale_new(GTK_ORIENTATION_HORIZONTAL, adj);
    gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
    gtk_scale_set_digits(GTK_SCALE(scale), digits);
    gtk_widget_set_hexpand(scale, TRUE);

    gtk_box_append(GTK_BOX(box), top);
    gtk_box_append(GTK_BOX(box), scale);
    return box;
}

static GtkWidget *make_switch_row(const char *title, const char *subtitle, GtkWidget **out_sw) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_margin_top(row, 2);
    gtk_widget_set_margin_bottom(row, 2);

    GtkWidget *txt = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_hexpand(txt, TRUE);
    GtkWidget *t = gtk_label_new(title);
    gtk_widget_set_halign(t, GTK_ALIGN_START);
    gtk_widget_add_css_class(t, "caption-heading");
    gtk_box_append(GTK_BOX(txt), t);

    if (subtitle) {
        GtkWidget *s = gtk_label_new(subtitle);
        gtk_widget_set_halign(s, GTK_ALIGN_START);
        gtk_widget_add_css_class(s, "caption");
        gtk_widget_add_css_class(s, "dim-label");
        gtk_box_append(GTK_BOX(txt), s);
    }

    GtkWidget *sw = gtk_switch_new();
    gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(row), txt);
    gtk_box_append(GTK_BOX(row), sw);
    *out_sw = sw;
    return row;
}

ConfigPanel *config_panel_new(const QuantConfig *initial_cfg, GtkWindow *parent_window) {
    ConfigPanel *cp = g_new0(ConfigPanel, 1);
    cp->parent_window = parent_window;
    if (initial_cfg) {
        cp->cfg = *initial_cfg;
        quant_config_sanitize(&cp->cfg);
    } else {
        quant_config_load_default(&cp->cfg);
    }

    cp->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(cp->root, "config-card");

    /* Top Preset + Save Default row */
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *title_lbl = gtk_label_new("Compression Settings");
    gtk_widget_add_css_class(title_lbl, "heading");
    gtk_widget_set_halign(title_lbl, GTK_ALIGN_START);

    size_t p_count = 0;
    const QuantPreset *presets = quant_presets_get(&p_count);
    const char **p_names = g_new0(const char *, p_count + 2);
    for (size_t i = 0; i < p_count; i++) p_names[i] = presets[i].name;
    p_names[p_count] = "Custom";
    p_names[p_count + 1] = NULL;

    cp->preset_dropdown = gtk_drop_down_new_from_strings(p_names);
    g_free(p_names);
    gtk_widget_set_tooltip_text(cp->preset_dropdown, "Choose a compression preset");
    g_signal_connect(cp->preset_dropdown, "notify::selected", G_CALLBACK(on_preset_selected), cp);

    cp->default_badge = gtk_label_new("Custom Default Saved");
    gtk_widget_add_css_class(cp->default_badge, "status-pill");
    gtk_widget_set_visible(cp->default_badge, quant_config_has_user_default());

    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);

    GtkWidget *save_def_btn = gtk_button_new_with_label("Set as Default");
    gtk_widget_set_tooltip_text(save_def_btn, "Save current configuration as the startup default");
    gtk_widget_add_css_class(save_def_btn, "pill");
    g_signal_connect(save_def_btn, "clicked", G_CALLBACK(on_save_default_clicked), cp);

    gtk_box_append(GTK_BOX(header), title_lbl);
    gtk_box_append(GTK_BOX(header), cp->preset_dropdown);
    gtk_box_append(GTK_BOX(header), cp->default_badge);
    gtk_box_append(GTK_BOX(header), spacer);
    gtk_box_append(GTK_BOX(header), save_def_btn);
    gtk_box_append(GTK_BOX(cp->root), header);

    /* Adjustments */
    cp->adj_qmin = gtk_adjustment_new(cp->cfg.quality_min, 0, 100, 1, 5, 0);
    cp->adj_qmax = gtk_adjustment_new(cp->cfg.quality_max, 0, 100, 1, 5, 0);
    cp->adj_colors = gtk_adjustment_new(cp->cfg.max_colors, 2, 256, 1, 16, 0);
    cp->adj_speed = gtk_adjustment_new(cp->cfg.speed, 1, 11, 1, 1, 0);
    cp->adj_dither = gtk_adjustment_new(cp->cfg.dithering, 0.0, 1.0, 0.05, 0.1, 0);
    cp->adj_posterize = gtk_adjustment_new(cp->cfg.posterize, 0, 4, 1, 1, 0);
    cp->adj_resize_w = gtk_adjustment_new(cp->cfg.resize_max_width, 16, 16384, 16, 128, 0);
    cp->adj_resize_h = gtk_adjustment_new(cp->cfg.resize_max_height, 16, 16384, 16, 128, 0);

    g_signal_connect(cp->adj_qmin, "value-changed", G_CALLBACK(on_adj_changed), cp);
    g_signal_connect(cp->adj_qmax, "value-changed", G_CALLBACK(on_adj_changed), cp);
    g_signal_connect(cp->adj_colors, "value-changed", G_CALLBACK(on_adj_changed), cp);
    g_signal_connect(cp->adj_speed, "value-changed", G_CALLBACK(on_adj_changed), cp);
    g_signal_connect(cp->adj_dither, "value-changed", G_CALLBACK(on_adj_changed), cp);
    g_signal_connect(cp->adj_posterize, "value-changed", G_CALLBACK(on_adj_changed), cp);
    g_signal_connect(cp->adj_resize_w, "value-changed", G_CALLBACK(on_adj_changed), cp);
    g_signal_connect(cp->adj_resize_h, "value-changed", G_CALLBACK(on_adj_changed), cp);

    /* 2-column grid for sliders */
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 18);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);

    /* Color quick chips */
    GtkWidget *color_chips = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
    gtk_widget_add_css_class(color_chips, "linked");
    const int chip_vals[] = {256, 128, 64, 32};
    for (int i = 0; i < 4; i++) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", chip_vals[i]);
        GtkWidget *cb = gtk_button_new_with_label(buf);
        gtk_widget_add_css_class(cb, "chip-btn");
        g_object_set_data(G_OBJECT(cb), "color-val", GINT_TO_POINTER(chip_vals[i]));
        g_signal_connect(cb, "clicked", G_CALLBACK(on_color_chip_clicked), cp);
        gtk_box_append(GTK_BOX(color_chips), cb);
    }

    GtkWidget *r_qmin = make_slider_row(
        "Min Quality", "Skip/fail if visual quality falls below this threshold (0–100)",
        cp->adj_qmin, 0, NULL);
    GtkWidget *r_qmax = make_slider_row(
        "Max Quality", "Target quality ceiling — uses fewer colors when achievable (0–100)",
        cp->adj_qmax, 0, NULL);
    GtkWidget *r_colors = make_slider_row(
        "Max Palette Colors", "Maximum colors in output PNG palette (2–256)",
        cp->adj_colors, 0, color_chips);
    GtkWidget *r_speed = make_slider_row(
        "Speed / Effort", "1 = slowest/best quality, 3–4 = balanced, 11 = fastest",
        cp->adj_speed, 0, NULL);
    GtkWidget *r_dither = make_slider_row(
        "Dithering (Floyd-Steinberg)", "0.00 = ordered/smooth, 1.00 = full error diffusion",
        cp->adj_dither, 2, NULL);
    GtkWidget *r_posterize = make_slider_row(
        "Posterize Bits", "Truncate color precision by N bits (0 = off, 1–4 = smaller)",
        cp->adj_posterize, 0, NULL);

    gtk_grid_attach(GTK_GRID(grid), r_qmin, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), r_qmax, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), r_colors, 2, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), r_speed, 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), r_dither, 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), r_posterize, 2, 1, 1, 1);
    gtk_box_append(GTK_BOX(cp->root), grid);

    /* Compact options & output expander */
    GtkWidget *opt_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_widget_set_margin_top(opt_bar, 2);

    GtkWidget *sw1 = make_switch_row("Strip Metadata", "Remove optional PNG chunks", &cp->sw_strip);
    GtkWidget *sw2 = make_switch_row("Skip if Larger", "Only save smaller files", &cp->sw_skip_larger);
    GtkWidget *sw3 = make_switch_row("Fast Zlib", "Faster encode, larger file", &cp->sw_fast_zlib);
    gtk_widget_set_hexpand(sw1, TRUE);
    gtk_widget_set_hexpand(sw2, TRUE);
    gtk_widget_set_hexpand(sw3, TRUE);
    gtk_box_append(GTK_BOX(opt_bar), sw1);
    gtk_box_append(GTK_BOX(opt_bar), sw2);
    gtk_box_append(GTK_BOX(opt_bar), sw3);
    gtk_box_append(GTK_BOX(cp->root), opt_bar);

    /* Expander for Output Destination, Resize & Compatibility */
    GtkWidget *expander = gtk_expander_new("Output Destination, Resize & Advanced Options");
    GtkWidget *exp_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_top(exp_box, 8);

    /* Output mode row */
    GtkWidget *out_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *out_lbl = gtk_label_new("Output Mode:");
    gtk_widget_add_css_class(out_lbl, "caption-heading");
    const char *out_modes[] = {"Add Suffix Alongside Original", "Save to Output Folder", "Overwrite Originals", NULL};
    cp->output_mode_dd = gtk_drop_down_new_from_strings(out_modes);
    g_signal_connect(cp->output_mode_dd, "notify::selected", G_CALLBACK(on_output_mode_selected), cp);

    cp->suffix_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(cp->suffix_entry), "-fs8.png");
    gtk_widget_set_size_request(cp->suffix_entry, 130, -1);
    g_signal_connect(cp->suffix_entry, "changed", G_CALLBACK(on_suffix_changed), cp);

    cp->folder_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    cp->folder_label = gtk_label_new("(Choose folder…)");
    gtk_label_set_ellipsize(GTK_LABEL(cp->folder_label), PANGO_ELLIPSIZE_START);
    gtk_widget_set_size_request(cp->folder_label, 180, -1);
    gtk_widget_add_css_class(cp->folder_label, "dim-label");
    GtkWidget *pick_btn = gtk_button_new_with_label("Browse…");
    g_signal_connect(pick_btn, "clicked", G_CALLBACK(on_pick_folder_clicked), cp);
    gtk_box_append(GTK_BOX(cp->folder_row), cp->folder_label);
    gtk_box_append(GTK_BOX(cp->folder_row), pick_btn);

    GtkWidget *ow_box = make_switch_row("Overwrite Existing", NULL, &cp->sw_overwrite);

    gtk_box_append(GTK_BOX(out_row), out_lbl);
    gtk_box_append(GTK_BOX(out_row), cp->output_mode_dd);
    gtk_box_append(GTK_BOX(out_row), cp->suffix_entry);
    gtk_box_append(GTK_BOX(out_row), cp->folder_row);
    gtk_box_append(GTK_BOX(out_row), ow_box);
    gtk_box_append(GTK_BOX(exp_box), out_row);

    /* Resize & Compatibility row */
    GtkWidget *adv_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    GtkWidget *res_sw_row = make_switch_row("Resize Down", "Fit within max bounds", &cp->sw_resize);
    cp->resize_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *w_spin = gtk_spin_button_new(cp->adj_resize_w, 16, 0);
    GtkWidget *x_lbl = gtk_label_new("×");
    GtkWidget *h_spin = gtk_spin_button_new(cp->adj_resize_h, 16, 0);
    gtk_box_append(GTK_BOX(cp->resize_box), w_spin);
    gtk_box_append(GTK_BOX(cp->resize_box), x_lbl);
    gtk_box_append(GTK_BOX(cp->resize_box), h_spin);

    GtkWidget *sw_ie = make_switch_row("IE6 Alpha", "Round alpha >238", &cp->sw_iebug);
    GtkWidget *sw_tr = make_switch_row("Transbug", "Transparent last index", &cp->sw_transbug);

    gtk_box_append(GTK_BOX(adv_row), res_sw_row);
    gtk_box_append(GTK_BOX(adv_row), cp->resize_box);
    gtk_box_append(GTK_BOX(adv_row), sw_ie);
    gtk_box_append(GTK_BOX(adv_row), sw_tr);
    gtk_box_append(GTK_BOX(exp_box), adv_row);

    gtk_expander_set_child(GTK_EXPANDER(expander), exp_box);
    gtk_box_append(GTK_BOX(cp->root), expander);

    g_signal_connect(cp->sw_strip, "notify::active", G_CALLBACK(on_switch_toggled), cp);
    g_signal_connect(cp->sw_fast_zlib, "notify::active", G_CALLBACK(on_switch_toggled), cp);
    g_signal_connect(cp->sw_skip_larger, "notify::active", G_CALLBACK(on_switch_toggled), cp);
    g_signal_connect(cp->sw_iebug, "notify::active", G_CALLBACK(on_switch_toggled), cp);
    g_signal_connect(cp->sw_transbug, "notify::active", G_CALLBACK(on_switch_toggled), cp);
    g_signal_connect(cp->sw_resize, "notify::active", G_CALLBACK(on_switch_toggled), cp);
    g_signal_connect(cp->sw_overwrite, "notify::active", G_CALLBACK(on_switch_toggled), cp);

    config_panel_set_config(cp, &cp->cfg);
    return cp;
}

GtkWidget *config_panel_widget(ConfigPanel *cp) {
    return cp ? cp->root : NULL;
}

void config_panel_set_config(ConfigPanel *cp, const QuantConfig *cfg) {
    if (!cp || !cfg) return;
    cp->updating = true;
    cp->cfg = *cfg;
    quant_config_sanitize(&cp->cfg);

    gtk_adjustment_set_value(cp->adj_qmin, cp->cfg.quality_min);
    gtk_adjustment_set_value(cp->adj_qmax, cp->cfg.quality_max);
    gtk_adjustment_set_value(cp->adj_colors, cp->cfg.max_colors);
    gtk_adjustment_set_value(cp->adj_speed, cp->cfg.speed);
    gtk_adjustment_set_value(cp->adj_dither, cp->cfg.dithering);
    gtk_adjustment_set_value(cp->adj_posterize, cp->cfg.posterize);
    gtk_adjustment_set_value(cp->adj_resize_w, cp->cfg.resize_max_width);
    gtk_adjustment_set_value(cp->adj_resize_h, cp->cfg.resize_max_height);

    gtk_switch_set_active(GTK_SWITCH(cp->sw_strip), cp->cfg.strip_metadata);
    gtk_switch_set_active(GTK_SWITCH(cp->sw_fast_zlib), cp->cfg.fast_zlib);
    gtk_switch_set_active(GTK_SWITCH(cp->sw_skip_larger), cp->cfg.skip_if_larger);
    gtk_switch_set_active(GTK_SWITCH(cp->sw_iebug), cp->cfg.ie_bug);
    gtk_switch_set_active(GTK_SWITCH(cp->sw_transbug), cp->cfg.last_index_transparent);
    gtk_switch_set_active(GTK_SWITCH(cp->sw_resize), cp->cfg.resize_enabled);
    gtk_widget_set_sensitive(cp->resize_box, cp->cfg.resize_enabled);
    gtk_switch_set_active(GTK_SWITCH(cp->sw_overwrite), cp->cfg.overwrite_existing);

    gtk_drop_down_set_selected(GTK_DROP_DOWN(cp->output_mode_dd), (guint)cp->cfg.output_mode);
    gtk_editable_set_text(GTK_EDITABLE(cp->suffix_entry), cp->cfg.output_suffix);
    gtk_label_set_text(GTK_LABEL(cp->folder_label),
                       cp->cfg.output_folder[0] ? cp->cfg.output_folder : "(Choose folder…)");
    gtk_widget_set_visible(cp->suffix_entry, cp->cfg.output_mode == OUTPUT_MODE_SUFFIX);
    gtk_widget_set_visible(cp->folder_row, cp->cfg.output_mode == OUTPUT_MODE_FOLDER);

    gtk_widget_set_visible(cp->default_badge, quant_config_has_user_default());
    cp->updating = false;
    sync_preset_dropdown(cp);
}

void config_panel_get_config(const ConfigPanel *cp, QuantConfig *out_cfg) {
    if (!cp || !out_cfg) return;
    *out_cfg = cp->cfg;
}

void config_panel_set_on_changed(ConfigPanel *cp, ConfigChangedCb cb, gpointer user_data) {
    if (!cp) return;
    cp->on_changed = cb;
    cp->on_changed_data = user_data;
}

void config_panel_set_on_save_default(ConfigPanel *cp, ConfigActionCb cb, gpointer user_data) {
    if (!cp) return;
    cp->on_save_default = cb;
    cp->on_save_default_data = user_data;
}
