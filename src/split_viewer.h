#pragma once

#include <gtk/gtk.h>
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    VIEW_MODE_ORIGINAL = 0,
    VIEW_MODE_SPLIT = 1,
    VIEW_MODE_OPTIMIZED = 2,
} SplitViewMode;

typedef enum {
    CANVAS_BG_CHECKER = 0,
    CANVAS_BG_DARK = 1,
    CANVAS_BG_LIGHT = 2,
} CanvasBgMode;

typedef struct _SplitViewer SplitViewer;

SplitViewer *split_viewer_new(void);
GtkWidget *split_viewer_widget(SplitViewer *sv);

void split_viewer_set_images(
    SplitViewer *sv,
    const uint8_t *orig_rgba, int orig_w, int orig_h,
    const uint8_t *opt_rgba, int opt_w, int opt_h
);
void split_viewer_update_optimized(
    SplitViewer *sv,
    const uint8_t *opt_rgba, int opt_w, int opt_h
);
void split_viewer_clear(SplitViewer *sv);

void split_viewer_set_mode(SplitViewer *sv, SplitViewMode mode);
SplitViewMode split_viewer_get_mode(const SplitViewer *sv);

void split_viewer_set_split_pos(SplitViewer *sv, double pos);
double split_viewer_get_split_pos(const SplitViewer *sv);
void split_viewer_reset_nub(SplitViewer *sv);

void split_viewer_set_bg_mode(SplitViewer *sv, CanvasBgMode bg);
CanvasBgMode split_viewer_get_bg_mode(const SplitViewer *sv);

void split_viewer_zoom_fit(SplitViewer *sv);
void split_viewer_zoom_100(SplitViewer *sv);
void split_viewer_zoom_in(SplitViewer *sv);
void split_viewer_zoom_out(SplitViewer *sv);

void split_viewer_set_loading(SplitViewer *sv, bool loading);
void split_viewer_set_badges(
    SplitViewer *sv,
    const char *orig_text,
    const char *opt_text,
    bool is_warning
);
