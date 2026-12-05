#pragma once

#include "config.h"
#include <gtk/gtk.h>
#include <stdbool.h>
#include <stddef.h>

typedef enum {
    BATCH_STATUS_READY = 0,
    BATCH_STATUS_ESTIMATED = 1,
    BATCH_STATUS_RUNNING = 2,
    BATCH_STATUS_SAVED = 3,
    BATCH_STATUS_SKIPPED = 4,
    BATCH_STATUS_ERROR = 5,
} BatchStatus;

typedef struct _BatchQueue BatchQueue;

typedef void (*BatchSelectCb)(const char *path, gpointer user_data);
typedef void (*BatchActionCb)(gpointer user_data);
typedef void (*BatchFinishedCb)(int saved, int skipped, int errors, size_t total_orig, size_t total_opt, gpointer user_data);
typedef const QuantConfig *(*BatchGetConfigCb)(gpointer user_data);
typedef void (*BatchSavePathChangedCb)(const char *folder_path, gpointer user_data);

BatchQueue *batch_queue_new(GtkWindow *parent_window);
GtkWidget *batch_queue_widget(BatchQueue *bq);

void batch_queue_set_callbacks(
    BatchQueue *bq,
    BatchSelectCb on_select,
    BatchGetConfigCb get_cfg,
    BatchActionCb on_export_single,
    BatchFinishedCb on_batch_done,
    gpointer user_data
);
void batch_queue_set_save_path_callback(BatchQueue *bq, BatchSavePathChangedCb on_save_path_changed, gpointer user_data);
void batch_queue_sync_save_path(BatchQueue *bq, const QuantConfig *cfg);

void batch_queue_add_path(BatchQueue *bq, const char *path, bool select_if_first);
void batch_queue_add_paths_recursive(BatchQueue *bq, const char *path, bool select_first);
void batch_queue_clear(BatchQueue *bq);

const char *batch_queue_get_selected_path(const BatchQueue *bq);
int batch_queue_count(const BatchQueue *bq);

/* Update live estimate shown in the queue row for a specific file */
void batch_queue_update_estimate(
    BatchQueue *bq,
    const char *path,
    size_t orig_size,
    size_t opt_size,
    int quality_score,
    int palette_colors,
    bool quality_too_low,
    bool skipped_larger
);

void batch_queue_mark_saved(
    BatchQueue *bq,
    const char *path,
    size_t orig_size,
    size_t opt_size,
    int quality_score,
    int palette_colors,
    const char *out_path
);

void batch_queue_mark_skipped(BatchQueue *bq, const char *path, const char *reason);
void batch_queue_mark_error(BatchQueue *bq, const char *path, const char *err);

void batch_queue_start_batch(BatchQueue *bq);
void batch_queue_cancel_batch(BatchQueue *bq);
bool batch_queue_is_running(const BatchQueue *bq);
