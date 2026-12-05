#include "batch_queue.h"
#include "quant_engine.h"

#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
    char *path;
    char *basename;
    size_t orig_size;
    size_t opt_size;
    int quality_score;
    int palette_colors;
    BatchStatus status;
    char detail[160];

    GtkWidget *row;
    GtkWidget *name_lbl;
    GtkWidget *meta_lbl;
    GtkWidget *badge_lbl;
    GtkWidget *remove_btn;
} BatchItem;

struct _BatchQueue {
    GtkWidget *root;
    GtkWindow *parent_window;
    GtkWidget *list_box;
    GtkWidget *count_lbl;
    GtkWidget *summary_lbl;
    GtkWidget *progress_bar;
    GtkWidget *btn_export_single;
    GtkWidget *btn_compress_all;
    GtkWidget *btn_clear;

    GtkWidget *save_path_entry;
    GtkWidget *save_path_recent_btn;
    GtkWidget *save_path_popover;
    GtkWidget *save_path_recent_list;
    GtkWidget *save_path_browse_btn;
    bool updating_save_path;

    GPtrArray *items;
    GHashTable *path_set;

    BatchSelectCb on_select;
    BatchGetConfigCb get_cfg;
    BatchActionCb on_export_single;
    BatchFinishedCb on_batch_done;
    gpointer cb_data;
    BatchSavePathChangedCb on_save_path_changed;
    gpointer save_path_cb_data;

    bool running;
    gint cancel_flag;
    gint completed_count;
    int total_batch_count;
    GThreadPool *pool;
};

static void batch_item_free(BatchItem *it) {
    if (!it) return;
    g_free(it->path);
    g_free(it->basename);
    g_free(it);
}

static BatchItem *find_item_by_path(BatchQueue *bq, const char *path) {
    if (!path) return NULL;
    for (guint i = 0; i < bq->items->len; i++) {
        BatchItem *it = g_ptr_array_index(bq->items, i);
        if (strcmp(it->path, path) == 0) return it;
    }
    return NULL;
}

static void refresh_item_row(BatchItem *it) {
    char orig_buf[32], opt_buf[32];
    quant_format_bytes(it->orig_size, orig_buf, sizeof(orig_buf));

    gtk_widget_remove_css_class(it->badge_lbl, "badge-saved");
    gtk_widget_remove_css_class(it->badge_lbl, "badge-warn");
    gtk_widget_remove_css_class(it->badge_lbl, "badge-err");
    gtk_widget_remove_css_class(it->badge_lbl, "badge-neutral");

    if (it->status == BATCH_STATUS_READY) {
        gtk_label_set_text(GTK_LABEL(it->meta_lbl), orig_buf);
        gtk_label_set_text(GTK_LABEL(it->badge_lbl), "Ready");
        gtk_widget_add_css_class(it->badge_lbl, "badge-neutral");
    } else if (it->status == BATCH_STATUS_RUNNING) {
        gtk_label_set_text(GTK_LABEL(it->meta_lbl), orig_buf);
        gtk_label_set_text(GTK_LABEL(it->badge_lbl), "Working…");
        gtk_widget_add_css_class(it->badge_lbl, "badge-neutral");
    } else if (it->status == BATCH_STATUS_ESTIMATED || it->status == BATCH_STATUS_SAVED) {
        quant_format_bytes(it->opt_size, opt_buf, sizeof(opt_buf));
        char meta[128];
        snprintf(meta, sizeof(meta), "%s → %s • Q%d • %dc",
                 orig_buf, opt_buf, it->quality_score, it->palette_colors);
        gtk_label_set_text(GTK_LABEL(it->meta_lbl), meta);

        double pct = 0.0;
        if (it->orig_size > 0) {
            pct = 100.0 * (1.0 - (double)it->opt_size / (double)it->orig_size);
        }
        char badge[48];
        if (it->status == BATCH_STATUS_SAVED) {
            snprintf(badge, sizeof(badge), pct >= 0 ? "Saved %.0f%%" : "+%.0f%%", fabs(pct));
            gtk_widget_add_css_class(it->badge_lbl, pct >= 0 ? "badge-saved" : "badge-warn");
        } else {
            snprintf(badge, sizeof(badge), pct >= 0 ? "~−%.0f%%" : "~+%.0f%%", fabs(pct));
            gtk_widget_add_css_class(it->badge_lbl, pct >= 0 ? "badge-saved" : "badge-warn");
        }
        gtk_label_set_text(GTK_LABEL(it->badge_lbl), badge);
    } else if (it->status == BATCH_STATUS_SKIPPED) {
        char meta[224];
        snprintf(meta, sizeof(meta), "%s • %s", orig_buf, it->detail[0] ? it->detail : "Skipped");
        gtk_label_set_text(GTK_LABEL(it->meta_lbl), meta);
        gtk_label_set_text(GTK_LABEL(it->badge_lbl), "Skipped");
        gtk_widget_add_css_class(it->badge_lbl, "badge-warn");
    } else {
        char meta[224];
        snprintf(meta, sizeof(meta), "%s • %s", orig_buf, it->detail[0] ? it->detail : "Error");
        gtk_label_set_text(GTK_LABEL(it->meta_lbl), meta);
        gtk_label_set_text(GTK_LABEL(it->badge_lbl), "Error");
        gtk_widget_add_css_class(it->badge_lbl, "badge-err");
    }
}

static void refresh_summary(BatchQueue *bq) {
    char count_buf[48];
    snprintf(count_buf, sizeof(count_buf), "%u image%s", bq->items->len, bq->items->len == 1 ? "" : "s");
    gtk_label_set_text(GTK_LABEL(bq->count_lbl), count_buf);

    size_t total_orig = 0;
    size_t total_opt = 0;
    int counted_opt = 0;
    for (guint i = 0; i < bq->items->len; i++) {
        BatchItem *it = g_ptr_array_index(bq->items, i);
        total_orig += it->orig_size;
        if (it->status == BATCH_STATUS_SAVED || it->status == BATCH_STATUS_ESTIMATED) {
            total_opt += it->opt_size;
            counted_opt++;
        } else {
            total_opt += it->orig_size;
        }
    }

    if (bq->items->len == 0) {
        gtk_label_set_text(GTK_LABEL(bq->summary_lbl), "Queue empty");
    } else if (counted_opt > 0 && total_orig > 0) {
        char b1[32], b2[32];
        quant_format_bytes(total_orig, b1, sizeof(b1));
        quant_format_bytes(total_opt, b2, sizeof(b2));
        double pct = 100.0 * (1.0 - (double)total_opt / (double)total_orig);
        char sbuf[128];
        snprintf(sbuf, sizeof(sbuf), "%s → %s (%.1f%%)", b1, b2, pct);
        gtk_label_set_text(GTK_LABEL(bq->summary_lbl), sbuf);
    } else {
        char b1[32];
        quant_format_bytes(total_orig, b1, sizeof(b1));
        char sbuf[64];
        snprintf(sbuf, sizeof(sbuf), "Total: %s", b1);
        gtk_label_set_text(GTK_LABEL(bq->summary_lbl), sbuf);
    }

    bool has_items = bq->items->len > 0;
    gtk_widget_set_sensitive(bq->btn_clear, has_items && !bq->running);
    gtk_widget_set_sensitive(bq->btn_compress_all, has_items);
    gtk_widget_set_sensitive(bq->btn_export_single, has_items && !bq->running);
}

static void on_remove_item_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    BatchQueue *bq = (BatchQueue *)g_object_get_data(G_OBJECT(btn), "bq");
    BatchItem *it = (BatchItem *)user_data;
    if (!bq || !it || bq->running) return;

    GtkListBoxRow *sel = gtk_list_box_get_selected_row(GTK_LIST_BOX(bq->list_box));
    bool was_selected = (sel == GTK_LIST_BOX_ROW(it->row));

    g_hash_table_remove(bq->path_set, it->path);
    gtk_list_box_remove(GTK_LIST_BOX(bq->list_box), it->row);
    g_ptr_array_remove(bq->items, it);
    batch_item_free(it);

    if (was_selected) {
        if (bq->items->len > 0) {
            BatchItem *first = g_ptr_array_index(bq->items, 0);
            gtk_list_box_select_row(GTK_LIST_BOX(bq->list_box), GTK_LIST_BOX_ROW(first->row));
        } else if (bq->on_select) {
            bq->on_select(NULL, bq->cb_data);
        }
    }
    refresh_summary(bq);
}

static void on_row_selected(GtkListBox *box, GtkListBoxRow *row, gpointer data) {
    (void)box;
    BatchQueue *bq = (BatchQueue *)data;
    if (!bq->on_select) return;
    if (!row) {
        bq->on_select(NULL, bq->cb_data);
        return;
    }
    BatchItem *it = (BatchItem *)g_object_get_data(G_OBJECT(row), "batch-item");
    if (it) {
        bq->on_select(it->path, bq->cb_data);
    }
}

void batch_queue_add_path(BatchQueue *bq, const char *path, bool select_if_first) {
    if (!bq || !path) return;
    if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) return;
    if (!quant_is_supported_extension(path)) return;
    if (g_hash_table_contains(bq->path_set, path)) return;

    struct stat st;
    size_t sz = 0;
    if (g_stat(path, &st) == 0 && st.st_size >= 0) {
        sz = (size_t)st.st_size;
    }

    BatchItem *it = g_new0(BatchItem, 1);
    it->path = g_strdup(path);
    it->basename = g_path_get_basename(path);
    it->orig_size = sz;
    it->status = BATCH_STATUS_READY;

    it->row = gtk_list_box_row_new();
    g_object_set_data(G_OBJECT(it->row), "batch-item", it);

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_start(hbox, 8);
    gtk_widget_set_margin_end(hbox, 6);
    gtk_widget_set_margin_top(hbox, 6);
    gtk_widget_set_margin_bottom(hbox, 6);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(vbox, TRUE);

    it->name_lbl = gtk_label_new(it->basename);
    gtk_label_set_xalign(GTK_LABEL(it->name_lbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(it->name_lbl), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_add_css_class(it->name_lbl, "caption-heading");
    gtk_widget_set_tooltip_text(it->row, path);

    it->meta_lbl = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(it->meta_lbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(it->meta_lbl), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(it->meta_lbl, "caption");
    gtk_widget_add_css_class(it->meta_lbl, "dim-label");

    gtk_box_append(GTK_BOX(vbox), it->name_lbl);
    gtk_box_append(GTK_BOX(vbox), it->meta_lbl);

    it->badge_lbl = gtk_label_new("Ready");
    gtk_widget_set_valign(it->badge_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(it->badge_lbl, "queue-badge");

    it->remove_btn = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_widget_add_css_class(it->remove_btn, "flat");
    gtk_widget_add_css_class(it->remove_btn, "circular");
    gtk_widget_set_valign(it->remove_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(it->remove_btn, "Remove from queue");
    g_object_set_data(G_OBJECT(it->remove_btn), "bq", bq);
    g_signal_connect(it->remove_btn, "clicked", G_CALLBACK(on_remove_item_clicked), it);

    gtk_box_append(GTK_BOX(hbox), vbox);
    gtk_box_append(GTK_BOX(hbox), it->badge_lbl);
    gtk_box_append(GTK_BOX(hbox), it->remove_btn);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(it->row), hbox);

    refresh_item_row(it);

    g_hash_table_add(bq->path_set, g_strdup(path));
    g_ptr_array_add(bq->items, it);
    gtk_list_box_append(GTK_LIST_BOX(bq->list_box), it->row);

    if (select_if_first && bq->items->len == 1) {
        gtk_list_box_select_row(GTK_LIST_BOX(bq->list_box), GTK_LIST_BOX_ROW(it->row));
    }
    refresh_summary(bq);
}

static void scan_dir_recursive(BatchQueue *bq, const char *dir_path, bool select_first) {
    GDir *dir = g_dir_open(dir_path, 0, NULL);
    if (!dir) return;

    const char *name;
    while ((name = g_dir_read_name(dir)) != NULL) {
        if (name[0] == '.') continue;
        char *full = g_build_filename(dir_path, name, NULL);
        if (g_file_test(full, G_FILE_TEST_IS_DIR)) {
            scan_dir_recursive(bq, full, select_first);
        } else if (g_file_test(full, G_FILE_TEST_IS_REGULAR)) {
            batch_queue_add_path(bq, full, select_first);
        }
        g_free(full);
    }
    g_dir_close(dir);
}

void batch_queue_add_paths_recursive(BatchQueue *bq, const char *path, bool select_first) {
    if (!bq || !path) return;
    if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
        scan_dir_recursive(bq, path, select_first);
    } else {
        batch_queue_add_path(bq, path, select_first);
    }
}

void batch_queue_clear(BatchQueue *bq) {
    if (!bq || bq->running) return;
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(bq->list_box)) != NULL) {
        gtk_list_box_remove(GTK_LIST_BOX(bq->list_box), child);
    }
    for (guint i = 0; i < bq->items->len; i++) {
        batch_item_free(g_ptr_array_index(bq->items, i));
    }
    g_ptr_array_set_size(bq->items, 0);
    g_hash_table_remove_all(bq->path_set);
    if (bq->on_select) {
        bq->on_select(NULL, bq->cb_data);
    }
    refresh_summary(bq);
}

const char *batch_queue_get_selected_path(const BatchQueue *bq) {
    if (!bq) return NULL;
    GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(bq->list_box));
    if (!row) return NULL;
    BatchItem *it = (BatchItem *)g_object_get_data(G_OBJECT(row), "batch-item");
    return it ? it->path : NULL;
}

int batch_queue_count(const BatchQueue *bq) {
    return bq ? (int)bq->items->len : 0;
}

void batch_queue_update_estimate(
    BatchQueue *bq,
    const char *path,
    size_t orig_size,
    size_t opt_size,
    int quality_score,
    int palette_colors,
    bool quality_too_low,
    bool skipped_larger
) {
    if (!bq || !path) return;
    BatchItem *it = find_item_by_path(bq, path);
    if (!it) return;
    if (orig_size > 0) it->orig_size = orig_size;
    it->opt_size = opt_size;
    it->quality_score = quality_score;
    it->palette_colors = palette_colors;
    if (quality_too_low) {
        it->status = BATCH_STATUS_SKIPPED;
        snprintf(it->detail, sizeof(it->detail), "Quality Q%d < min", quality_score);
    } else if (skipped_larger) {
        it->status = BATCH_STATUS_SKIPPED;
        snprintf(it->detail, sizeof(it->detail), "Not smaller than original");
    } else {
        it->status = BATCH_STATUS_ESTIMATED;
        it->detail[0] = '\0';
    }
    refresh_item_row(it);
    refresh_summary(bq);
}

void batch_queue_mark_saved(
    BatchQueue *bq,
    const char *path,
    size_t orig_size,
    size_t opt_size,
    int quality_score,
    int palette_colors,
    const char *out_path
) {
    if (!bq || !path) return;
    BatchItem *it = find_item_by_path(bq, path);
    if (!it) return;
    if (orig_size > 0) it->orig_size = orig_size;
    it->opt_size = opt_size;
    it->quality_score = quality_score;
    it->palette_colors = palette_colors;
    it->status = BATCH_STATUS_SAVED;
    if (out_path) {
        char *b = g_path_get_basename(out_path);
        snprintf(it->detail, sizeof(it->detail), "Saved → %s", b);
        g_free(b);
    }
    refresh_item_row(it);
    refresh_summary(bq);
}

void batch_queue_mark_skipped(BatchQueue *bq, const char *path, const char *reason) {
    if (!bq || !path) return;
    BatchItem *it = find_item_by_path(bq, path);
    if (!it) return;
    it->status = BATCH_STATUS_SKIPPED;
    snprintf(it->detail, sizeof(it->detail), "%s", reason ? reason : "Skipped");
    refresh_item_row(it);
    refresh_summary(bq);
}

void batch_queue_mark_error(BatchQueue *bq, const char *path, const char *err) {
    if (!bq || !path) return;
    BatchItem *it = find_item_by_path(bq, path);
    if (!it) return;
    it->status = BATCH_STATUS_ERROR;
    snprintf(it->detail, sizeof(it->detail), "%s", err ? err : "Failed");
    refresh_item_row(it);
    refresh_summary(bq);
}

/* --- Multi-threaded Batch Execution --- */

typedef struct {
    BatchQueue *bq;
    char *input_path;
    QuantConfig cfg;
} BatchJob;

typedef struct {
    BatchQueue *bq;
    char *input_path;
    char *output_path;
    BatchStatus status;
    size_t orig_size;
    size_t opt_size;
    int quality_score;
    int palette_colors;
    char detail[160];
} BatchJobResult;

static gboolean on_batch_item_idle(gpointer data) {
    BatchJobResult *r = (BatchJobResult *)data;
    BatchQueue *bq = r->bq;

    if (r->status == BATCH_STATUS_SAVED) {
        batch_queue_mark_saved(bq, r->input_path, r->orig_size, r->opt_size,
                               r->quality_score, r->palette_colors, r->output_path);
    } else if (r->status == BATCH_STATUS_SKIPPED) {
        batch_queue_mark_skipped(bq, r->input_path, r->detail);
    } else {
        batch_queue_mark_error(bq, r->input_path, r->detail);
    }

    int done = g_atomic_int_add(&bq->completed_count, 1) + 1;
    if (bq->total_batch_count > 0) {
        double frac = (double)done / (double)bq->total_batch_count;
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bq->progress_bar), frac);
        char ptxt[64];
        snprintf(ptxt, sizeof(ptxt), "%d / %d", done, bq->total_batch_count);
        gtk_progress_bar_set_text(GTK_PROGRESS_BAR(bq->progress_bar), ptxt);
    }

    if (done >= bq->total_batch_count) {
        bq->running = false;
        gtk_widget_set_visible(bq->progress_bar, FALSE);
        gtk_button_set_label(GTK_BUTTON(bq->btn_compress_all), "Compress All");
        gtk_widget_remove_css_class(bq->btn_compress_all, "destructive-action");
        gtk_widget_add_css_class(bq->btn_compress_all, "suggested-action");

        if (bq->pool) {
            g_thread_pool_free(bq->pool, FALSE, FALSE);
            bq->pool = NULL;
        }

        int saved = 0, skipped = 0, errors = 0;
        size_t t_orig = 0, t_opt = 0;
        for (guint i = 0; i < bq->items->len; i++) {
            BatchItem *it = g_ptr_array_index(bq->items, i);
            t_orig += it->orig_size;
            if (it->status == BATCH_STATUS_SAVED) {
                saved++;
                t_opt += it->opt_size;
            } else {
                t_opt += it->orig_size;
                if (it->status == BATCH_STATUS_SKIPPED) skipped++;
                else if (it->status == BATCH_STATUS_ERROR) errors++;
            }
        }
        refresh_summary(bq);
        if (bq->on_batch_done) {
            bq->on_batch_done(saved, skipped, errors, t_orig, t_opt, bq->cb_data);
        }
    }

    g_free(r->input_path);
    g_free(r->output_path);
    g_free(r);
    return G_SOURCE_REMOVE;
}

static bool batch_cancel_check(void *data) {
    BatchQueue *bq = (BatchQueue *)data;
    return g_atomic_int_get(&bq->cancel_flag) != 0;
}

static void batch_worker(gpointer job_ptr, gpointer user_data) {
    (void)user_data;
    BatchJob *job = (BatchJob *)job_ptr;
    BatchQueue *bq = job->bq;

    BatchJobResult *res = g_new0(BatchJobResult, 1);
    res->bq = bq;
    res->input_path = g_strdup(job->input_path);

    if (g_atomic_int_get(&bq->cancel_flag)) {
        res->status = BATCH_STATUS_SKIPPED;
        snprintf(res->detail, sizeof(res->detail), "Cancelled");
        g_idle_add(on_batch_item_idle, res);
        g_free(job->input_path);
        g_free(job);
        return;
    }

    char *err = NULL;
    QuantDecodedImage dec = {0};
    if (!quant_decode_file(job->input_path, &dec, &err)) {
        res->status = BATCH_STATUS_ERROR;
        snprintf(res->detail, sizeof(res->detail), "%s", err ? err : "Decode error");
        g_free(err);
        g_idle_add(on_batch_item_idle, res);
        g_free(job->input_path);
        g_free(job);
        return;
    }
    res->orig_size = dec.file_size;

    QuantOutputResult qout = {0};
    quant_compress_image(&dec, &job->cfg, false, batch_cancel_check, bq, &qout);

    if (qout.aborted) {
        res->status = BATCH_STATUS_SKIPPED;
        snprintf(res->detail, sizeof(res->detail), "Cancelled");
    } else if (qout.quality_too_low) {
        res->status = BATCH_STATUS_SKIPPED;
        snprintf(res->detail, sizeof(res->detail), "Quality < min (%d%%)", job->cfg.quality_min);
    } else if (!qout.ok) {
        res->status = BATCH_STATUS_ERROR;
        snprintf(res->detail, sizeof(res->detail), "%.155s", qout.error_msg[0] ? qout.error_msg : "Quantize error");
    } else if (qout.skipped_larger) {
        res->status = BATCH_STATUS_SKIPPED;
        snprintf(res->detail, sizeof(res->detail), "Output not smaller");
    } else {
        char *out_path = quant_build_output_path(job->input_path, &job->cfg);
        bool overwrite = job->cfg.overwrite_existing || (job->cfg.output_mode == OUTPUT_MODE_OVERWRITE);
        char *werr = NULL;
        if (quant_write_file_atomic(out_path, qout.png_bytes, qout.png_size, overwrite, &werr)) {
            res->status = BATCH_STATUS_SAVED;
            res->opt_size = qout.png_size;
            res->quality_score = qout.quality_score;
            res->palette_colors = qout.palette_colors;
            res->output_path = out_path;
        } else {
            if (werr && strstr(werr, "Destination exists")) {
                res->status = BATCH_STATUS_SKIPPED;
                snprintf(res->detail, sizeof(res->detail), "File exists");
            } else {
                res->status = BATCH_STATUS_ERROR;
                snprintf(res->detail, sizeof(res->detail), "%s", werr ? werr : "Write failed");
            }
            g_free(werr);
            g_free(out_path);
        }
    }

    quant_output_result_free(&qout);
    quant_decoded_image_free(&dec);
    g_idle_add(on_batch_item_idle, res);
    g_free(job->input_path);
    g_free(job);
}

void batch_queue_start_batch(BatchQueue *bq) {
    if (!bq || bq->running || bq->items->len == 0) return;

    QuantConfig cfg;
    if (bq->get_cfg) {
        cfg = *bq->get_cfg(bq->cb_data);
    } else {
        quant_config_load_default(&cfg);
    }

    if (cfg.output_mode == OUTPUT_MODE_FOLDER && cfg.output_folder[0] != '\0') {
        quant_recent_paths_add(cfg.output_folder);
    }

    bq->running = true;
    g_atomic_int_set(&bq->cancel_flag, 0);
    g_atomic_int_set(&bq->completed_count, 0);
    bq->total_batch_count = (int)bq->items->len;

    gtk_widget_set_visible(bq->progress_bar, TRUE);
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bq->progress_bar), 0.0);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(bq->progress_bar), "Starting…");
    gtk_button_set_label(GTK_BUTTON(bq->btn_compress_all), "Cancel Batch");
    gtk_widget_remove_css_class(bq->btn_compress_all, "suggested-action");
    gtk_widget_add_css_class(bq->btn_compress_all, "destructive-action");
    refresh_summary(bq);

    guint threads = g_get_num_processors();
    if (threads < 2) threads = 2;
    if (threads > 8) threads = 8;
    bq->pool = g_thread_pool_new(batch_worker, NULL, (gint)threads, FALSE, NULL);

    for (guint i = 0; i < bq->items->len; i++) {
        BatchItem *it = g_ptr_array_index(bq->items, i);
        it->status = BATCH_STATUS_RUNNING;
        it->detail[0] = '\0';
        refresh_item_row(it);

        BatchJob *job = g_new0(BatchJob, 1);
        job->bq = bq;
        job->input_path = g_strdup(it->path);
        job->cfg = cfg;
        g_thread_pool_push(bq->pool, job, NULL);
    }
}

void batch_queue_cancel_batch(BatchQueue *bq) {
    if (!bq || !bq->running) return;
    g_atomic_int_set(&bq->cancel_flag, 1);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(bq->progress_bar), "Cancelling…");
}

bool batch_queue_is_running(const BatchQueue *bq) {
    return bq ? bq->running : false;
}

static void on_files_chosen(GObject *src, GAsyncResult *res, gpointer data) {
    BatchQueue *bq = (BatchQueue *)data;
    GtkFileDialog *dlg = GTK_FILE_DIALOG(src);
    GListModel *files = gtk_file_dialog_open_multiple_finish(dlg, res, NULL);
    if (files) {
        guint n = g_list_model_get_n_items(files);
        for (guint i = 0; i < n; i++) {
            GFile *f = G_FILE(g_list_model_get_item(files, i));
            char *path = g_file_get_path(f);
            if (path) {
                batch_queue_add_path(bq, path, true);
                g_free(path);
            }
            g_object_unref(f);
        }
        g_object_unref(files);
    }
}

static void on_folder_chosen(GObject *src, GAsyncResult *res, gpointer data) {
    BatchQueue *bq = (BatchQueue *)data;
    GtkFileDialog *dlg = GTK_FILE_DIALOG(src);
    GFile *folder = gtk_file_dialog_select_folder_finish(dlg, res, NULL);
    if (folder) {
        char *path = g_file_get_path(folder);
        if (path) {
            batch_queue_add_paths_recursive(bq, path, true);
            g_free(path);
        }
        g_object_unref(folder);
    }
}

static void on_add_files_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    BatchQueue *bq = (BatchQueue *)data;
    GtkFileDialog *dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Add Images");
    GtkFileFilter *flt = gtk_file_filter_new();
    gtk_file_filter_set_name(flt, "Supported Images (PNG, JPEG, WebP, GIF, BMP, TIFF)");
    gtk_file_filter_add_mime_type(flt, "image/png");
    gtk_file_filter_add_mime_type(flt, "image/jpeg");
    gtk_file_filter_add_mime_type(flt, "image/webp");
    gtk_file_filter_add_mime_type(flt, "image/gif");
    gtk_file_filter_add_mime_type(flt, "image/bmp");
    gtk_file_filter_add_mime_type(flt, "image/tiff");
    GListStore *filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    g_list_store_append(filters, flt);
    gtk_file_dialog_set_filters(dlg, G_LIST_MODEL(filters));
    g_object_unref(flt);
    g_object_unref(filters);

    gtk_file_dialog_open_multiple(dlg, bq->parent_window, NULL, on_files_chosen, bq);
    g_object_unref(dlg);
}

static void on_add_folder_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    BatchQueue *bq = (BatchQueue *)data;
    GtkFileDialog *dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Add Folder Recursively");
    gtk_file_dialog_select_folder(dlg, bq->parent_window, NULL, on_folder_chosen, bq);
    g_object_unref(dlg);
}

static void on_clear_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    batch_queue_clear((BatchQueue *)data);
}

static void emit_save_path_changed(BatchQueue *bq, const char *expanded_path) {
    if (bq->on_save_path_changed) {
        bq->on_save_path_changed(expanded_path ? expanded_path : "", bq->save_path_cb_data);
    }
}

static void apply_save_path_selection(BatchQueue *bq, const char *raw_path, bool add_to_recent) {
    if (!bq) return;
    char *expanded = quant_path_expand(raw_path);
    char *display = quant_path_display(expanded);

    bq->updating_save_path = true;
    gtk_editable_set_text(GTK_EDITABLE(bq->save_path_entry), display);
    gtk_editable_set_position(GTK_EDITABLE(bq->save_path_entry), -1);
    gtk_widget_set_tooltip_text(
        bq->save_path_entry,
        expanded[0] ? expanded : "Export folder (leave empty to save alongside original)"
    );
    bq->updating_save_path = false;

    if (add_to_recent && expanded[0] != '\0') {
        quant_recent_paths_add(expanded);
    }
    emit_save_path_changed(bq, expanded);

    g_free(display);
    g_free(expanded);
}

static void on_save_path_entry_changed(GtkEditable *editable, gpointer data) {
    BatchQueue *bq = (BatchQueue *)data;
    if (bq->updating_save_path) return;

    const char *txt = gtk_editable_get_text(editable);
    char *expanded = quant_path_expand(txt);
    gtk_widget_set_tooltip_text(
        bq->save_path_entry,
        expanded[0] ? expanded : "Export folder (leave empty to save alongside original)"
    );
    emit_save_path_changed(bq, expanded);
    g_free(expanded);
}

static void on_save_path_entry_activate(GtkEntry *entry, gpointer data) {
    (void)entry;
    BatchQueue *bq = (BatchQueue *)data;
    const char *txt = gtk_editable_get_text(GTK_EDITABLE(bq->save_path_entry));
    apply_save_path_selection(bq, txt, true);
}

static void on_save_path_entry_focus_leave(GtkEventControllerFocus *ctrl, gpointer data) {
    (void)ctrl;
    BatchQueue *bq = (BatchQueue *)data;
    const char *txt = gtk_editable_get_text(GTK_EDITABLE(bq->save_path_entry));
    char *expanded = quant_path_expand(txt);
    if (expanded[0] != '\0') {
        quant_recent_paths_add(expanded);
    }
    g_free(expanded);
}

static void rebuild_recent_paths_popover(BatchQueue *bq) {
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(bq->save_path_recent_list)) != NULL) {
        gtk_list_box_remove(GTK_LIST_BOX(bq->save_path_recent_list), child);
    }

    char *active_path = quant_path_expand(gtk_editable_get_text(GTK_EDITABLE(bq->save_path_entry)));
    GPtrArray *recents = quant_recent_paths_load();

    if (recents->len == 0) {
        GtkWidget *row = gtk_list_box_row_new();
        gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
        gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
        GtkWidget *lbl = gtk_label_new("No recent export paths");
        gtk_widget_add_css_class(lbl, "dim-label");
        gtk_widget_add_css_class(lbl, "caption");
        gtk_widget_set_margin_top(lbl, 8);
        gtk_widget_set_margin_bottom(lbl, 8);
        gtk_widget_set_margin_start(lbl, 10);
        gtk_widget_set_margin_end(lbl, 10);
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), lbl);
        gtk_list_box_append(GTK_LIST_BOX(bq->save_path_recent_list), row);
    } else {
        guint limit = recents->len > QUANT_MAX_RECENT_PATHS ? QUANT_MAX_RECENT_PATHS : recents->len;
        for (guint i = 0; i < limit; i++) {
            const char *path = (const char *)g_ptr_array_index(recents, i);
            char *disp = quant_path_display(path);

            GtkWidget *row = gtk_list_box_row_new();
            gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
            gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
            g_object_set_data_full(G_OBJECT(row), "recent-path", g_strdup(path), g_free);
            gtk_widget_set_tooltip_text(row, path);

            GtkWidget *rbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            gtk_widget_set_margin_top(rbox, 5);
            gtk_widget_set_margin_bottom(rbox, 5);
            gtk_widget_set_margin_start(rbox, 8);
            gtk_widget_set_margin_end(rbox, 8);

            GtkWidget *lbl = gtk_label_new(disp);
            gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_START);
            gtk_label_set_max_width_chars(GTK_LABEL(lbl), 32);
            gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
            gtk_widget_set_hexpand(lbl, TRUE);
            gtk_box_append(GTK_BOX(rbox), lbl);

            if (active_path[0] != '\0' && strcmp(active_path, path) == 0) {
                GtkWidget *chk = gtk_image_new_from_icon_name("object-select-symbolic");
                gtk_widget_add_css_class(chk, "dim-label");
                gtk_box_append(GTK_BOX(rbox), chk);
            }

            gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), rbox);
            gtk_list_box_append(GTK_LIST_BOX(bq->save_path_recent_list), row);
            g_free(disp);
        }
    }

    g_ptr_array_unref(recents);
    g_free(active_path);
}

static void on_recent_popover_show(GtkWidget *popover, gpointer data) {
    (void)popover;
    rebuild_recent_paths_popover((BatchQueue *)data);
}

static void on_recent_path_row_activated(GtkListBox *box, GtkListBoxRow *row, gpointer data) {
    (void)box;
    BatchQueue *bq = (BatchQueue *)data;
    const char *path = g_object_get_data(G_OBJECT(row), "recent-path");
    if (!path) return;

    gtk_popover_popdown(GTK_POPOVER(bq->save_path_popover));
    apply_save_path_selection(bq, path, true);
}

static void on_save_folder_chosen(GObject *src, GAsyncResult *res, gpointer data) {
    BatchQueue *bq = (BatchQueue *)data;
    GtkFileDialog *dlg = GTK_FILE_DIALOG(src);
    GFile *folder = gtk_file_dialog_select_folder_finish(dlg, res, NULL);
    if (folder) {
        char *path = g_file_get_path(folder);
        if (path) {
            apply_save_path_selection(bq, path, true);
            g_free(path);
        }
        g_object_unref(folder);
    }
}

static void on_pick_save_folder_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    BatchQueue *bq = (BatchQueue *)data;
    GtkFileDialog *dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Select Export Folder");

    char *cur = quant_path_expand(gtk_editable_get_text(GTK_EDITABLE(bq->save_path_entry)));
    if (cur[0] != '\0' && g_file_test(cur, G_FILE_TEST_IS_DIR)) {
        GFile *init = g_file_new_for_path(cur);
        gtk_file_dialog_set_initial_folder(dlg, init);
        g_object_unref(init);
    }
    g_free(cur);

    gtk_file_dialog_select_folder(dlg, bq->parent_window, NULL, on_save_folder_chosen, bq);
    g_object_unref(dlg);
}

static void on_export_single_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    BatchQueue *bq = (BatchQueue *)data;
    if (bq->on_export_single) {
        bq->on_export_single(bq->cb_data);
    }
}

static void on_compress_all_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    BatchQueue *bq = (BatchQueue *)data;
    if (bq->running) {
        batch_queue_cancel_batch(bq);
    } else {
        batch_queue_start_batch(bq);
    }
}

BatchQueue *batch_queue_new(GtkWindow *parent_window) {
    BatchQueue *bq = g_new0(BatchQueue, 1);
    bq->parent_window = parent_window;
    bq->items = g_ptr_array_new();
    bq->path_set = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

    bq->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(bq->root, 290, -1);
    gtk_widget_add_css_class(bq->root, "sidebar-panel");

    /* Top action bar */
    GtkWidget *top_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_start(top_bar, 10);
    gtk_widget_set_margin_end(top_bar, 10);
    gtk_widget_set_margin_top(top_bar, 10);
    gtk_widget_set_margin_bottom(top_bar, 8);

    bq->count_lbl = gtk_label_new("0 images");
    gtk_widget_add_css_class(bq->count_lbl, "heading");
    gtk_widget_set_hexpand(bq->count_lbl, TRUE);
    gtk_label_set_xalign(GTK_LABEL(bq->count_lbl), 0.0f);

    GtkWidget *btn_add = gtk_button_new_from_icon_name("list-add-symbolic");
    gtk_widget_set_tooltip_text(btn_add, "Add image files");
    g_signal_connect(btn_add, "clicked", G_CALLBACK(on_add_files_clicked), bq);

    GtkWidget *btn_dir = gtk_button_new_from_icon_name("folder-open-symbolic");
    gtk_widget_set_tooltip_text(btn_dir, "Add folder (recursive)");
    g_signal_connect(btn_dir, "clicked", G_CALLBACK(on_add_folder_clicked), bq);

    bq->btn_clear = gtk_button_new_from_icon_name("edit-clear-all-symbolic");
    gtk_widget_set_tooltip_text(bq->btn_clear, "Clear queue");
    g_signal_connect(bq->btn_clear, "clicked", G_CALLBACK(on_clear_clicked), bq);

    gtk_box_append(GTK_BOX(top_bar), bq->count_lbl);
    gtk_box_append(GTK_BOX(top_bar), btn_add);
    gtk_box_append(GTK_BOX(top_bar), btn_dir);
    gtk_box_append(GTK_BOX(top_bar), bq->btn_clear);
    gtk_box_append(GTK_BOX(bq->root), top_bar);
    gtk_box_append(GTK_BOX(bq->root), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    /* Scrollable list */
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);

    bq->list_box = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(bq->list_box), GTK_SELECTION_SINGLE);
    gtk_widget_add_css_class(bq->list_box, "navigation-sidebar");
    g_signal_connect(bq->list_box, "row-selected", G_CALLBACK(on_row_selected), bq);

    GtkWidget *placeholder = gtk_label_new("Drop images or click + to begin");
    gtk_widget_add_css_class(placeholder, "dim-label");
    gtk_widget_set_margin_top(placeholder, 24);
    gtk_widget_set_margin_bottom(placeholder, 24);
    gtk_list_box_set_placeholder(GTK_LIST_BOX(bq->list_box), placeholder);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), bq->list_box);
    gtk_box_append(GTK_BOX(bq->root), scroll);
    gtk_box_append(GTK_BOX(bq->root), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    /* Bottom summary & action footer */
    GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(footer, 10);
    gtk_widget_set_margin_end(footer, 10);
    gtk_widget_set_margin_top(footer, 10);
    gtk_widget_set_margin_bottom(footer, 10);

    bq->summary_lbl = gtk_label_new("Queue empty");
    gtk_widget_add_css_class(bq->summary_lbl, "caption");
    gtk_widget_add_css_class(bq->summary_lbl, "monospace");
    gtk_label_set_xalign(GTK_LABEL(bq->summary_lbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(bq->summary_lbl), PANGO_ELLIPSIZE_END);

    bq->progress_bar = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(bq->progress_bar), TRUE);
    gtk_widget_set_visible(bq->progress_bar, FALSE);

    /* Save Path field: [~/images/compress/][dropdown][folder] */
    GtkWidget *save_path_wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    GtkWidget *save_path_lbl = gtk_label_new("Save Path");
    gtk_widget_add_css_class(save_path_lbl, "caption");
    gtk_widget_add_css_class(save_path_lbl, "dim-label");
    gtk_label_set_xalign(GTK_LABEL(save_path_lbl), 0.0f);

    GtkWidget *save_path_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(save_path_row, "linked");

    bq->save_path_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(bq->save_path_entry), "Same folder (-fs8.png)");
    gtk_widget_set_hexpand(bq->save_path_entry, TRUE);
    gtk_widget_add_css_class(bq->save_path_entry, "save-path-entry");
    g_signal_connect(bq->save_path_entry, "changed", G_CALLBACK(on_save_path_entry_changed), bq);
    g_signal_connect(bq->save_path_entry, "activate", G_CALLBACK(on_save_path_entry_activate), bq);
    GtkEventController *sp_focus = gtk_event_controller_focus_new();
    g_signal_connect(sp_focus, "leave", G_CALLBACK(on_save_path_entry_focus_leave), bq);
    gtk_widget_add_controller(bq->save_path_entry, sp_focus);

    bq->save_path_popover = gtk_popover_new();
    gtk_popover_set_position(GTK_POPOVER(bq->save_path_popover), GTK_POS_TOP);
    gtk_widget_add_css_class(bq->save_path_popover, "recent-paths-popover");
    bq->save_path_recent_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(bq->save_path_recent_list), GTK_SELECTION_NONE);
    gtk_widget_set_size_request(bq->save_path_recent_list, 260, -1);
    gtk_widget_add_css_class(bq->save_path_recent_list, "recent-paths-list");
    g_signal_connect(bq->save_path_recent_list, "row-activated", G_CALLBACK(on_recent_path_row_activated), bq);
    gtk_popover_set_child(GTK_POPOVER(bq->save_path_popover), bq->save_path_recent_list);
    g_signal_connect(bq->save_path_popover, "show", G_CALLBACK(on_recent_popover_show), bq);

    bq->save_path_recent_btn = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(bq->save_path_recent_btn), "pan-down-symbolic");
    gtk_menu_button_set_always_show_arrow(GTK_MENU_BUTTON(bq->save_path_recent_btn), FALSE);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(bq->save_path_recent_btn), bq->save_path_popover);
    gtk_widget_set_tooltip_text(bq->save_path_recent_btn, "Recent export paths");

    bq->save_path_browse_btn = gtk_button_new_from_icon_name("folder-symbolic");
    gtk_widget_set_tooltip_text(bq->save_path_browse_btn, "Select export folder");
    g_signal_connect(bq->save_path_browse_btn, "clicked", G_CALLBACK(on_pick_save_folder_clicked), bq);

    gtk_box_append(GTK_BOX(save_path_row), bq->save_path_entry);
    gtk_box_append(GTK_BOX(save_path_row), bq->save_path_recent_btn);
    gtk_box_append(GTK_BOX(save_path_row), bq->save_path_browse_btn);

    gtk_box_append(GTK_BOX(save_path_wrap), save_path_lbl);
    gtk_box_append(GTK_BOX(save_path_wrap), save_path_row);

    GtkWidget *btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    bq->btn_export_single = gtk_button_new_with_label("Save Current");
    gtk_widget_set_tooltip_text(bq->btn_export_single, "Export only the currently previewed image");
    gtk_widget_set_hexpand(bq->btn_export_single, TRUE);
    g_signal_connect(bq->btn_export_single, "clicked", G_CALLBACK(on_export_single_clicked), bq);

    bq->btn_compress_all = gtk_button_new_with_label("Compress All");
    gtk_widget_set_tooltip_text(bq->btn_compress_all, "Compress and export all queued images");
    gtk_widget_add_css_class(bq->btn_compress_all, "suggested-action");
    gtk_widget_set_hexpand(bq->btn_compress_all, TRUE);
    g_signal_connect(bq->btn_compress_all, "clicked", G_CALLBACK(on_compress_all_clicked), bq);

    gtk_box_append(GTK_BOX(btn_row), bq->btn_export_single);
    gtk_box_append(GTK_BOX(btn_row), bq->btn_compress_all);

    gtk_box_append(GTK_BOX(footer), bq->summary_lbl);
    gtk_box_append(GTK_BOX(footer), bq->progress_bar);
    gtk_box_append(GTK_BOX(footer), save_path_wrap);
    gtk_box_append(GTK_BOX(footer), btn_row);
    gtk_box_append(GTK_BOX(bq->root), footer);

    refresh_summary(bq);
    return bq;
}

GtkWidget *batch_queue_widget(BatchQueue *bq) {
    return bq ? bq->root : NULL;
}

void batch_queue_set_callbacks(
    BatchQueue *bq,
    BatchSelectCb on_select,
    BatchGetConfigCb get_cfg,
    BatchActionCb on_export_single,
    BatchFinishedCb on_batch_done,
    gpointer user_data
) {
    if (!bq) return;
    bq->on_select = on_select;
    bq->get_cfg = get_cfg;
    bq->on_export_single = on_export_single;
    bq->on_batch_done = on_batch_done;
    bq->cb_data = user_data;
}

void batch_queue_set_save_path_callback(BatchQueue *bq, BatchSavePathChangedCb on_save_path_changed, gpointer user_data) {
    if (!bq) return;
    bq->on_save_path_changed = on_save_path_changed;
    bq->save_path_cb_data = user_data;
}

void batch_queue_sync_save_path(BatchQueue *bq, const QuantConfig *cfg) {
    if (!bq || !cfg) return;
    bq->updating_save_path = true;
    if (cfg->output_mode == OUTPUT_MODE_FOLDER && cfg->output_folder[0] != '\0') {
        char *disp = quant_path_display(cfg->output_folder);
        gtk_editable_set_text(GTK_EDITABLE(bq->save_path_entry), disp);
        gtk_editable_set_position(GTK_EDITABLE(bq->save_path_entry), -1);
        gtk_widget_set_tooltip_text(bq->save_path_entry, cfg->output_folder);
        g_free(disp);
    } else if (cfg->output_mode == OUTPUT_MODE_OVERWRITE) {
        gtk_editable_set_text(GTK_EDITABLE(bq->save_path_entry), "");
        gtk_entry_set_placeholder_text(GTK_ENTRY(bq->save_path_entry), "Overwrite original files");
        gtk_widget_set_tooltip_text(
            bq->save_path_entry,
            "Export destination: overwrite original files (enter or choose a folder to export elsewhere)"
        );
    } else {
        gtk_editable_set_text(GTK_EDITABLE(bq->save_path_entry), "");
        gtk_entry_set_placeholder_text(GTK_ENTRY(bq->save_path_entry), "Same folder (-fs8.png)");
        gtk_widget_set_tooltip_text(
            bq->save_path_entry,
            "Export folder (leave empty to save alongside original)"
        );
    }
    bq->updating_save_path = false;
}
