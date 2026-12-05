#include "split_viewer.h"

#include <cairo.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

struct _SplitViewer {
    GtkWidget *overlay;
    GtkWidget *drawing_area;

    GtkWidget *empty_box;
    GtkWidget *orig_badge;
    GtkWidget *opt_badge;
    GtkWidget *loading_pill;
    GtkWidget *zoom_label;

    cairo_surface_t *orig_surface;
    cairo_surface_t *opt_surface;
    cairo_pattern_t *checker_pattern;

    int orig_w, orig_h;
    int opt_w, opt_h;

    SplitViewMode mode;
    CanvasBgMode bg_mode;
    double split_pos; /* 0.0 .. 1.0 */

    bool fit_mode;
    double zoom;      /* 1.0 = 100% */
    double pan_x;     /* offset from center in widget px */
    double pan_y;

    bool dragging_nub;
    bool panning;
    bool hovering_nub;
    double drag_start_x;
    double drag_start_y;
    double pan_start_x;
    double pan_start_y;
    double last_mouse_x;
    double last_mouse_y;
};

static cairo_surface_t *rgba_to_cairo_surface(const uint8_t *rgba, int w, int h) {
    if (!rgba || w <= 0 || h <= 0) return NULL;
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    cairo_surface_flush(surf);
    uint8_t *dst = cairo_image_surface_get_data(surf);
    int stride = cairo_image_surface_get_stride(surf);

    for (int y = 0; y < h; y++) {
        const uint8_t *srow = rgba + (size_t)y * (size_t)w * 4;
        uint32_t *drow = (uint32_t *)(dst + (size_t)y * (size_t)stride);
        for (int x = 0; x < w; x++) {
            uint8_t r = srow[x * 4 + 0];
            uint8_t g = srow[x * 4 + 1];
            uint8_t b = srow[x * 4 + 2];
            uint8_t a = srow[x * 4 + 3];
            if (a == 255) {
                drow[x] = (0xFFu << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
            } else if (a == 0) {
                drow[x] = 0;
            } else {
                uint32_t pr = (uint32_t)((r * a + 127) / 255);
                uint32_t pg = (uint32_t)((g * a + 127) / 255);
                uint32_t pb = (uint32_t)((b * a + 127) / 255);
                drow[x] = ((uint32_t)a << 24) | (pr << 16) | (pg << 8) | pb;
            }
        }
    }
    cairo_surface_mark_dirty(surf);
    return surf;
}

static cairo_pattern_t *create_checker_pattern(void) {
    const int s = 12;
    cairo_surface_t *tile = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, s * 2, s * 2);
    cairo_t *cr = cairo_create(tile);
    cairo_set_source_rgb(cr, 0.16, 0.17, 0.19);
    cairo_rectangle(cr, 0, 0, s * 2, s * 2);
    cairo_fill(cr);

    cairo_set_source_rgb(cr, 0.21, 0.22, 0.25);
    cairo_rectangle(cr, 0, 0, s, s);
    cairo_rectangle(cr, s, s, s, s);
    cairo_fill(cr);
    cairo_destroy(cr);

    cairo_pattern_t *pat = cairo_pattern_create_for_surface(tile);
    cairo_pattern_set_extend(pat, CAIRO_EXTEND_REPEAT);
    cairo_surface_destroy(tile);
    return pat;
}

static void compute_image_geometry(
    SplitViewer *sv,
    int widget_w, int widget_h,
    double *out_scale,
    double *out_x, double *out_y,
    double *out_w, double *out_h
) {
    int ref_w = sv->orig_w > 0 ? sv->orig_w : sv->opt_w;
    int ref_h = sv->orig_h > 0 ? sv->orig_h : sv->opt_h;
    if (ref_w <= 0 || ref_h <= 0 || widget_w <= 0 || widget_h <= 0) {
        *out_scale = 1.0;
        *out_x = *out_y = *out_w = *out_h = 0;
        return;
    }

    double scale = sv->zoom;
    if (sv->fit_mode) {
        double pad = 28.0;
        double avail_w = fmax(32.0, (double)widget_w - pad * 2.0);
        double avail_h = fmax(32.0, (double)widget_h - pad * 2.0);
        double sx = avail_w / (double)ref_w;
        double sy = avail_h / (double)ref_h;
        scale = fmin(sx, sy);
        if (scale > 4.0) scale = 4.0;
        if (scale < 0.05) scale = 0.05;
        sv->zoom = scale;
    }

    double draw_w = (double)ref_w * scale;
    double draw_h = (double)ref_h * scale;
    double x = ((double)widget_w - draw_w) * 0.5 + (sv->fit_mode ? 0.0 : sv->pan_x);
    double y = ((double)widget_h - draw_h) * 0.5 + (sv->fit_mode ? 0.0 : sv->pan_y);

    *out_scale = scale;
    *out_x = x;
    *out_y = y;
    *out_w = draw_w;
    *out_h = draw_h;
}

static void compute_split_bounds(
    double widget_w,
    double img_x, double img_w,
    double *out_left, double *out_right
) {
    double left = fmax(16.0, img_x);
    double right = fmin(widget_w - 16.0, img_x + img_w);
    if (right - left < 32.0) {
        left = 16.0;
        right = fmax(48.0, widget_w - 16.0);
    }
    *out_left = left;
    *out_right = right;
}

static void update_zoom_label(SplitViewer *sv) {
    if (!sv->zoom_label) return;
    int pct = (int)lround(sv->zoom * 100.0);
    char buf[32];
    snprintf(buf, sizeof(buf), "%d%%", pct);
    gtk_label_set_text(GTK_LABEL(sv->zoom_label), buf);
}

static void draw_surface_scaled(
    cairo_t *cr,
    cairo_surface_t *surf,
    int surf_w, int surf_h,
    double x, double y, double w, double h
) {
    if (!surf || surf_w <= 0 || surf_h <= 0) return;
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, w / (double)surf_w, h / (double)surf_h);
    cairo_set_source_surface(cr, surf, 0, 0);
    cairo_pattern_t *pat = cairo_get_source(cr);
    double scale = w / (double)surf_w;
    cairo_pattern_set_filter(pat, scale >= 2.0 ? CAIRO_FILTER_NEAREST : CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_restore(cr);
}

static void on_draw(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer user_data) {
    (void)area;
    SplitViewer *sv = (SplitViewer *)user_data;

    /* Canvas backdrop */
    cairo_set_source_rgb(cr, 0.10, 0.11, 0.13);
    cairo_paint(cr);

    if (!sv->orig_surface && !sv->opt_surface) {
        return;
    }

    double scale = 1.0, img_x = 0, img_y = 0, img_w = 0, img_h = 0;
    compute_image_geometry(sv, width, height, &scale, &img_x, &img_y, &img_w, &img_h);

    /* Subtle drop shadow around image frame */
    cairo_save(cr);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.45);
    cairo_rectangle(cr, img_x - 1, img_y - 1, img_w + 2, img_h + 2);
    cairo_fill(cr);
    cairo_restore(cr);

    /* Transparency background clipped to image rect */
    cairo_save(cr);
    cairo_rectangle(cr, img_x, img_y, img_w, img_h);
    cairo_clip(cr);

    if (sv->bg_mode == CANVAS_BG_CHECKER) {
        cairo_set_source(cr, sv->checker_pattern);
        cairo_paint(cr);
    } else if (sv->bg_mode == CANVAS_BG_DARK) {
        cairo_set_source_rgb(cr, 0.07, 0.08, 0.09);
        cairo_paint(cr);
    } else {
        cairo_set_source_rgb(cr, 0.94, 0.95, 0.96);
        cairo_paint(cr);
    }

    if (sv->mode == VIEW_MODE_ORIGINAL) {
        draw_surface_scaled(cr, sv->orig_surface, sv->orig_w, sv->orig_h, img_x, img_y, img_w, img_h);
    } else if (sv->mode == VIEW_MODE_OPTIMIZED) {
        cairo_surface_t *s = sv->opt_surface ? sv->opt_surface : sv->orig_surface;
        int sw = sv->opt_surface ? sv->opt_w : sv->orig_w;
        int sh = sv->opt_surface ? sv->opt_h : sv->orig_h;
        draw_surface_scaled(cr, s, sw, sh, img_x, img_y, img_w, img_h);
    } else {
        /* Split comparison mode */
        double left_bound = 0, right_bound = 0;
        compute_split_bounds((double)width, img_x, img_w, &left_bound, &right_bound);
        double split_x = left_bound + sv->split_pos * (right_bound - left_bound);

        /* Left side: Original */
        cairo_save(cr);
        cairo_rectangle(cr, 0, 0, split_x, (double)height);
        cairo_clip(cr);
        draw_surface_scaled(cr, sv->orig_surface, sv->orig_w, sv->orig_h, img_x, img_y, img_w, img_h);
        cairo_restore(cr);

        /* Right side: Optimized */
        cairo_save(cr);
        cairo_rectangle(cr, split_x, 0, (double)width - split_x, (double)height);
        cairo_clip(cr);
        cairo_surface_t *s = sv->opt_surface ? sv->opt_surface : sv->orig_surface;
        int sw = sv->opt_surface ? sv->opt_w : sv->orig_w;
        int sh = sv->opt_surface ? sv->opt_h : sv->orig_h;
        draw_surface_scaled(cr, s, sw, sh, img_x, img_y, img_w, img_h);
        cairo_restore(cr);
    }
    cairo_restore(cr);

    /* Thin subtle image border */
    cairo_save(cr);
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14);
    cairo_set_line_width(cr, 1.0);
    cairo_rectangle(cr, img_x + 0.5, img_y + 0.5, img_w - 1.0, img_h - 1.0);
    cairo_stroke(cr);
    cairo_restore(cr);

    /* Draw Nub Splitter line + interactive handle on top */
    if (sv->mode == VIEW_MODE_SPLIT) {
        double left_bound = 0, right_bound = 0;
        compute_split_bounds((double)width, img_x, img_w, &left_bound, &right_bound);
        double split_x = left_bound + sv->split_pos * (right_bound - left_bound);
        double cy = (double)height * 0.5;

        double line_top = fmax(8.0, img_y);
        double line_bot = fmin((double)height - 8.0, img_y + img_h);
        if (line_bot - line_top < 80.0) {
            line_top = 8.0;
            line_bot = (double)height - 8.0;
        }

        /* Shadow behind divider line */
        cairo_save(cr);
        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.55);
        cairo_set_line_width(cr, 4.0);
        cairo_move_to(cr, split_x, line_top);
        cairo_line_to(cr, split_x, line_bot);
        cairo_stroke(cr);

        /* Crisp white/accent divider line */
        if (sv->dragging_nub || sv->hovering_nub) {
            cairo_set_source_rgba(cr, 0.45, 0.78, 1.0, 0.98);
        } else {
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.92);
        }
        cairo_set_line_width(cr, 2.0);
        cairo_move_to(cr, split_x, line_top);
        cairo_line_to(cr, split_x, line_bot);
        cairo_stroke(cr);

        /* Circular Nub Handle */
        double radius = (sv->dragging_nub || sv->hovering_nub) ? 19.0 : 17.0;

        /* Soft drop shadow */
        cairo_arc(cr, split_x, cy + 2.0, radius + 2.0, 0, 2 * G_PI);
        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.45);
        cairo_fill(cr);

        /* Nub body */
        cairo_arc(cr, split_x, cy, radius, 0, 2 * G_PI);
        if (sv->dragging_nub) {
            cairo_set_source_rgb(cr, 0.22, 0.55, 0.96);
        } else if (sv->hovering_nub) {
            cairo_set_source_rgb(cr, 0.19, 0.23, 0.29);
        } else {
            cairo_set_source_rgb(cr, 0.13, 0.15, 0.19);
        }
        cairo_fill_preserve(cr);

        /* Nub border */
        if (sv->dragging_nub || sv->hovering_nub) {
            cairo_set_source_rgb(cr, 0.55, 0.82, 1.0);
        } else {
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.88);
        }
        cairo_set_line_width(cr, 2.0);
        cairo_stroke(cr);

        /* Left & right chevrons inside nub */
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_set_line_width(cr, 1.8);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

        /* Left arrow < */
        cairo_move_to(cr, split_x - 4.0, cy - 4.5);
        cairo_line_to(cr, split_x - 8.5, cy);
        cairo_line_to(cr, split_x - 4.0, cy + 4.5);
        cairo_stroke(cr);

        /* Right arrow > */
        cairo_move_to(cr, split_x + 4.0, cy - 4.5);
        cairo_line_to(cr, split_x + 8.5, cy);
        cairo_line_to(cr, split_x + 4.0, cy + 4.5);
        cairo_stroke(cr);

        /* Tiny vertical grip bar in center */
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.65);
        cairo_set_line_width(cr, 1.5);
        cairo_move_to(cr, split_x, cy - 5.0);
        cairo_line_to(cr, split_x, cy + 5.0);
        cairo_stroke(cr);

        cairo_restore(cr);
    }
}

static double current_split_x(SplitViewer *sv, int w, int h) {
    double scale = 1.0, img_x = 0, img_y = 0, img_w = 0, img_h = 0;
    compute_image_geometry(sv, w, h, &scale, &img_x, &img_y, &img_w, &img_h);
    double left_bound = 0, right_bound = 0;
    compute_split_bounds((double)w, img_x, img_w, &left_bound, &right_bound);
    return left_bound + sv->split_pos * (right_bound - left_bound);
}

static void update_split_from_x(SplitViewer *sv, double x) {
    int w = gtk_widget_get_width(sv->drawing_area);
    int h = gtk_widget_get_height(sv->drawing_area);
    double scale = 1.0, img_x = 0, img_y = 0, img_w = 0, img_h = 0;
    compute_image_geometry(sv, w, h, &scale, &img_x, &img_y, &img_w, &img_h);
    double left_bound = 0, right_bound = 0;
    compute_split_bounds((double)w, img_x, img_w, &left_bound, &right_bound);
    double span = right_bound - left_bound;
    if (span <= 1.0) return;
    double pos = (x - left_bound) / span;
    if (pos < 0.0) pos = 0.0;
    if (pos > 1.0) pos = 1.0;
    sv->split_pos = pos;
    gtk_widget_queue_draw(sv->drawing_area);
}

static bool is_near_nub(SplitViewer *sv, double x, double y) {
    if (sv->mode != VIEW_MODE_SPLIT) return false;
    if (!sv->orig_surface && !sv->opt_surface) return false;
    int w = gtk_widget_get_width(sv->drawing_area);
    int h = gtk_widget_get_height(sv->drawing_area);
    double sx = current_split_x(sv, w, h);
    double cy = (double)h * 0.5;
    double dx = fabs(x - sx);
    double dy = fabs(y - cy);
    /* Hit along the line (±18px) or around the circular nub (±26px) */
    return (dx <= 18.0) || (dx * dx + dy * dy <= 26.0 * 26.0);
}

static void on_motion(GtkEventControllerMotion *ctrl, double x, double y, gpointer user_data) {
    (void)ctrl;
    SplitViewer *sv = (SplitViewer *)user_data;
    sv->last_mouse_x = x;
    sv->last_mouse_y = y;

    if (sv->dragging_nub) {
        update_split_from_x(sv, x);
        return;
    }

    if (sv->panning) {
        sv->fit_mode = false;
        sv->pan_x = sv->pan_start_x + (x - sv->drag_start_x);
        sv->pan_y = sv->pan_start_y + (y - sv->drag_start_y);
        gtk_widget_queue_draw(sv->drawing_area);
        return;
    }

    bool near = is_near_nub(sv, x, y);
    if (near != sv->hovering_nub) {
        sv->hovering_nub = near;
        gtk_widget_set_cursor_from_name(sv->drawing_area, near ? "col-resize" : NULL);
        gtk_widget_queue_draw(sv->drawing_area);
    }
}

static void on_leave(GtkEventControllerMotion *ctrl, gpointer user_data) {
    (void)ctrl;
    SplitViewer *sv = (SplitViewer *)user_data;
    if (sv->hovering_nub && !sv->dragging_nub) {
        sv->hovering_nub = false;
        gtk_widget_set_cursor_from_name(sv->drawing_area, NULL);
        gtk_widget_queue_draw(sv->drawing_area);
    }
}

static void on_drag_begin(GtkGestureDrag *gesture, double start_x, double start_y, gpointer user_data) {
    SplitViewer *sv = (SplitViewer *)user_data;
    if (!sv->orig_surface && !sv->opt_surface) return;

    guint btn = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture));
    sv->drag_start_x = start_x;
    sv->drag_start_y = start_y;

    if (btn == GDK_BUTTON_MIDDLE || btn == GDK_BUTTON_SECONDARY) {
        sv->panning = true;
        sv->pan_start_x = sv->pan_x;
        sv->pan_start_y = sv->pan_y;
        gtk_widget_set_cursor_from_name(sv->drawing_area, "grabbing");
        return;
    }

    if (sv->mode == VIEW_MODE_SPLIT) {
        if (is_near_nub(sv, start_x, start_y) || sv->fit_mode) {
            sv->dragging_nub = true;
            gtk_widget_set_cursor_from_name(sv->drawing_area, "col-resize");
            update_split_from_x(sv, start_x);
            return;
        }
    }

    /* When zoomed in and not on the nub, left-drag pans */
    sv->panning = true;
    sv->pan_start_x = sv->pan_x;
    sv->pan_start_y = sv->pan_y;
    gtk_widget_set_cursor_from_name(sv->drawing_area, "grabbing");
}

static void on_drag_update(GtkGestureDrag *gesture, double offset_x, double offset_y, gpointer user_data) {
    (void)gesture;
    SplitViewer *sv = (SplitViewer *)user_data;
    double x = sv->drag_start_x + offset_x;
    if (sv->dragging_nub) {
        update_split_from_x(sv, x);
    } else if (sv->panning) {
        sv->fit_mode = false;
        sv->pan_x = sv->pan_start_x + offset_x;
        sv->pan_y = sv->pan_start_y + offset_y;
        gtk_widget_queue_draw(sv->drawing_area);
    }
}

static void on_drag_end(GtkGestureDrag *gesture, double offset_x, double offset_y, gpointer user_data) {
    (void)gesture;
    (void)offset_x;
    (void)offset_y;
    SplitViewer *sv = (SplitViewer *)user_data;
    sv->dragging_nub = false;
    sv->panning = false;
    gtk_widget_set_cursor_from_name(sv->drawing_area, sv->hovering_nub ? "col-resize" : NULL);
    gtk_widget_queue_draw(sv->drawing_area);
}

static void on_double_click(GtkGestureClick *gesture, int n_press, double x, double y, gpointer user_data) {
    (void)gesture;
    SplitViewer *sv = (SplitViewer *)user_data;
    if (n_press == 2) {
        if (is_near_nub(sv, x, y)) {
            split_viewer_reset_nub(sv);
        } else {
            split_viewer_zoom_fit(sv);
        }
    }
}

static gboolean on_scroll(GtkEventControllerScroll *ctrl, double dx, double dy, gpointer user_data) {
    (void)ctrl;
    (void)dx;
    SplitViewer *sv = (SplitViewer *)user_data;
    if (!sv->orig_surface && !sv->opt_surface) return FALSE;

    double old_zoom = sv->zoom;
    double factor = (dy < 0) ? 1.15 : (1.0 / 1.15);
    double new_zoom = old_zoom * factor;
    if (new_zoom < 0.05) new_zoom = 0.05;
    if (new_zoom > 16.0) new_zoom = 16.0;

    int w = gtk_widget_get_width(sv->drawing_area);
    int h = gtk_widget_get_height(sv->drawing_area);
    double cx = (double)w * 0.5;
    double cy = (double)h * 0.5;

    double mx = sv->last_mouse_x - cx - (sv->fit_mode ? 0.0 : sv->pan_x);
    double my = sv->last_mouse_y - cy - (sv->fit_mode ? 0.0 : sv->pan_y);
    double ratio = new_zoom / old_zoom;

    sv->fit_mode = false;
    sv->zoom = new_zoom;
    sv->pan_x = (sv->last_mouse_x - cx) - mx * ratio;
    sv->pan_y = (sv->last_mouse_y - cy) - my * ratio;

    update_zoom_label(sv);
    gtk_widget_queue_draw(sv->drawing_area);
    return TRUE;
}

static void on_zoom_out_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    split_viewer_zoom_out((SplitViewer *)data);
}
static void on_zoom_in_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    split_viewer_zoom_in((SplitViewer *)data);
}
static void on_zoom_fit_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    split_viewer_zoom_fit((SplitViewer *)data);
}
static void on_zoom_100_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    split_viewer_zoom_100((SplitViewer *)data);
}
static void on_bg_cycle_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    SplitViewer *sv = (SplitViewer *)data;
    sv->bg_mode = (CanvasBgMode)((sv->bg_mode + 1) % 3);
    gtk_widget_queue_draw(sv->drawing_area);
}

static void update_badge_visibility(SplitViewer *sv) {
    bool has_img = (sv->orig_surface != NULL || sv->opt_surface != NULL);
    gtk_widget_set_visible(sv->empty_box, !has_img);
    gtk_widget_set_visible(sv->orig_badge, has_img && sv->mode != VIEW_MODE_OPTIMIZED);
    gtk_widget_set_visible(sv->opt_badge, has_img && sv->mode != VIEW_MODE_ORIGINAL);
}

static void on_area_resize(GtkDrawingArea *area, int width, int height, gpointer user_data) {
    (void)area;
    SplitViewer *sv = (SplitViewer *)user_data;
    if (sv->fit_mode && (sv->orig_surface || sv->opt_surface)) {
        double scale = 1.0, x = 0, y = 0, w = 0, h = 0;
        compute_image_geometry(sv, width, height, &scale, &x, &y, &w, &h);
        update_zoom_label(sv);
    }
}

SplitViewer *split_viewer_new(void) {
    SplitViewer *sv = g_new0(SplitViewer, 1);
    sv->mode = VIEW_MODE_SPLIT;
    sv->bg_mode = CANVAS_BG_CHECKER;
    sv->split_pos = 0.5;
    sv->fit_mode = true;
    sv->zoom = 1.0;
    sv->checker_pattern = create_checker_pattern();

    sv->overlay = gtk_overlay_new();
    gtk_widget_add_css_class(sv->overlay, "viewer-frame");
    gtk_widget_set_hexpand(sv->overlay, TRUE);
    gtk_widget_set_vexpand(sv->overlay, TRUE);

    sv->drawing_area = gtk_drawing_area_new();
    gtk_widget_set_hexpand(sv->drawing_area, TRUE);
    gtk_widget_set_vexpand(sv->drawing_area, TRUE);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(sv->drawing_area), on_draw, sv, NULL);
    g_signal_connect(sv->drawing_area, "resize", G_CALLBACK(on_area_resize), sv);
    gtk_overlay_set_child(GTK_OVERLAY(sv->overlay), sv->drawing_area);

    /* Motion + Hover */
    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "motion", G_CALLBACK(on_motion), sv);
    g_signal_connect(motion, "leave", G_CALLBACK(on_leave), sv);
    gtk_widget_add_controller(sv->drawing_area, motion);

    /* Drag (nub + pan) */
    GtkGesture *drag = gtk_gesture_drag_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(drag), 0);
    g_signal_connect(drag, "drag-begin", G_CALLBACK(on_drag_begin), sv);
    g_signal_connect(drag, "drag-update", G_CALLBACK(on_drag_update), sv);
    g_signal_connect(drag, "drag-end", G_CALLBACK(on_drag_end), sv);
    gtk_widget_add_controller(sv->drawing_area, GTK_EVENT_CONTROLLER(drag));

    /* Double click */
    GtkGesture *dbl = gtk_gesture_click_new();
    g_signal_connect(dbl, "pressed", G_CALLBACK(on_double_click), sv);
    gtk_widget_add_controller(sv->drawing_area, GTK_EVENT_CONTROLLER(dbl));

    /* Scroll zoom */
    GtkEventController *scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    g_signal_connect(scroll, "scroll", G_CALLBACK(on_scroll), sv);
    gtk_widget_add_controller(sv->drawing_area, scroll);

    /* Empty state overlay */
    sv->empty_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_halign(sv->empty_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(sv->empty_box, GTK_ALIGN_CENTER);
    gtk_widget_set_can_target(sv->empty_box, FALSE);

    GtkWidget *empty_icon = gtk_image_new_from_icon_name("image-x-generic-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(empty_icon), 56);
    gtk_widget_add_css_class(empty_icon, "dim-label");
    GtkWidget *empty_title = gtk_label_new("Drop Images to Optimize");
    gtk_widget_add_css_class(empty_title, "title-2");
    GtkWidget *empty_sub = gtk_label_new("Supports PNG, JPEG, WebP, GIF, BMP & TIFF • Single or Batch");
    gtk_widget_add_css_class(empty_sub, "dim-label");
    gtk_box_append(GTK_BOX(sv->empty_box), empty_icon);
    gtk_box_append(GTK_BOX(sv->empty_box), empty_title);
    gtk_box_append(GTK_BOX(sv->empty_box), empty_sub);
    gtk_overlay_add_overlay(GTK_OVERLAY(sv->overlay), sv->empty_box);

    /* Top-left Original HUD badge */
    sv->orig_badge = gtk_label_new("ORIGINAL");
    gtk_widget_set_halign(sv->orig_badge, GTK_ALIGN_START);
    gtk_widget_set_valign(sv->orig_badge, GTK_ALIGN_START);
    gtk_widget_set_margin_start(sv->orig_badge, 12);
    gtk_widget_set_margin_top(sv->orig_badge, 12);
    gtk_widget_set_can_target(sv->orig_badge, FALSE);
    gtk_widget_add_css_class(sv->orig_badge, "hud-pill");
    gtk_overlay_add_overlay(GTK_OVERLAY(sv->overlay), sv->orig_badge);

    /* Top-right Optimized HUD badge */
    sv->opt_badge = gtk_label_new("OPTIMIZED");
    gtk_widget_set_halign(sv->opt_badge, GTK_ALIGN_END);
    gtk_widget_set_valign(sv->opt_badge, GTK_ALIGN_START);
    gtk_widget_set_margin_end(sv->opt_badge, 12);
    gtk_widget_set_margin_top(sv->opt_badge, 12);
    gtk_widget_set_can_target(sv->opt_badge, FALSE);
    gtk_widget_add_css_class(sv->opt_badge, "hud-pill");
    gtk_widget_add_css_class(sv->opt_badge, "hud-pill-accent");
    gtk_overlay_add_overlay(GTK_OVERLAY(sv->overlay), sv->opt_badge);

    /* Loading indicator pill */
    sv->loading_pill = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_halign(sv->loading_pill, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(sv->loading_pill, GTK_ALIGN_START);
    gtk_widget_set_margin_top(sv->loading_pill, 12);
    gtk_widget_add_css_class(sv->loading_pill, "hud-pill");
    GtkWidget *spin = gtk_spinner_new();
    gtk_spinner_start(GTK_SPINNER(spin));
    GtkWidget *lbl = gtk_label_new("Quantizing…");
    gtk_box_append(GTK_BOX(sv->loading_pill), spin);
    gtk_box_append(GTK_BOX(sv->loading_pill), lbl);
    gtk_widget_set_visible(sv->loading_pill, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(sv->overlay), sv->loading_pill);

    /* Bottom-right Zoom & Backdrop bar */
    GtkWidget *zoom_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_set_halign(zoom_bar, GTK_ALIGN_END);
    gtk_widget_set_valign(zoom_bar, GTK_ALIGN_END);
    gtk_widget_set_margin_end(zoom_bar, 12);
    gtk_widget_set_margin_bottom(zoom_bar, 12);
    gtk_widget_add_css_class(zoom_bar, "hud-toolbar");

    GtkWidget *bg_btn = gtk_button_new_from_icon_name("preferences-desktop-wallpaper-symbolic");
    gtk_widget_set_tooltip_text(bg_btn, "Cycle backdrop (Checkerboard / Dark / Light)");
    gtk_widget_add_css_class(bg_btn, "flat");
    g_signal_connect(bg_btn, "clicked", G_CALLBACK(on_bg_cycle_clicked), sv);

    GtkWidget *fit_btn = gtk_button_new_with_label("Fit");
    gtk_widget_set_tooltip_text(fit_btn, "Fit image to viewer");
    gtk_widget_add_css_class(fit_btn, "flat");
    g_signal_connect(fit_btn, "clicked", G_CALLBACK(on_zoom_fit_clicked), sv);

    GtkWidget *one_btn = gtk_button_new_with_label("1:1");
    gtk_widget_set_tooltip_text(one_btn, "Actual pixels (100%)");
    gtk_widget_add_css_class(one_btn, "flat");
    g_signal_connect(one_btn, "clicked", G_CALLBACK(on_zoom_100_clicked), sv);

    GtkWidget *zout_btn = gtk_button_new_from_icon_name("zoom-out-symbolic");
    gtk_widget_add_css_class(zout_btn, "flat");
    g_signal_connect(zout_btn, "clicked", G_CALLBACK(on_zoom_out_clicked), sv);

    sv->zoom_label = gtk_label_new("100%");
    gtk_widget_add_css_class(sv->zoom_label, "monospace");
    gtk_widget_set_margin_start(sv->zoom_label, 4);
    gtk_widget_set_margin_end(sv->zoom_label, 4);

    GtkWidget *zin_btn = gtk_button_new_from_icon_name("zoom-in-symbolic");
    gtk_widget_add_css_class(zin_btn, "flat");
    g_signal_connect(zin_btn, "clicked", G_CALLBACK(on_zoom_in_clicked), sv);

    gtk_box_append(GTK_BOX(zoom_bar), bg_btn);
    gtk_box_append(GTK_BOX(zoom_bar), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
    gtk_box_append(GTK_BOX(zoom_bar), fit_btn);
    gtk_box_append(GTK_BOX(zoom_bar), one_btn);
    gtk_box_append(GTK_BOX(zoom_bar), zout_btn);
    gtk_box_append(GTK_BOX(zoom_bar), sv->zoom_label);
    gtk_box_append(GTK_BOX(zoom_bar), zin_btn);
    gtk_overlay_add_overlay(GTK_OVERLAY(sv->overlay), zoom_bar);

    update_badge_visibility(sv);
    return sv;
}

GtkWidget *split_viewer_widget(SplitViewer *sv) {
    return sv ? sv->overlay : NULL;
}

void split_viewer_set_images(
    SplitViewer *sv,
    const uint8_t *orig_rgba, int orig_w, int orig_h,
    const uint8_t *opt_rgba, int opt_w, int opt_h
) {
    if (!sv) return;
    if (sv->orig_surface) cairo_surface_destroy(sv->orig_surface);
    if (sv->opt_surface) cairo_surface_destroy(sv->opt_surface);
    sv->orig_surface = rgba_to_cairo_surface(orig_rgba, orig_w, orig_h);
    sv->orig_w = orig_w;
    sv->orig_h = orig_h;
    sv->opt_surface = rgba_to_cairo_surface(opt_rgba, opt_w, opt_h);
    sv->opt_w = opt_w;
    sv->opt_h = opt_h;
    sv->fit_mode = true;
    sv->pan_x = 0.0;
    sv->pan_y = 0.0;
    {
        int ww = gtk_widget_get_width(sv->drawing_area);
        int wh = gtk_widget_get_height(sv->drawing_area);
        if (ww > 0 && wh > 0) {
            double sc = 1.0, ix = 0, iy = 0, iw = 0, ih = 0;
            compute_image_geometry(sv, ww, wh, &sc, &ix, &iy, &iw, &ih);
            update_zoom_label(sv);
        }
    }
    update_badge_visibility(sv);
    gtk_widget_queue_draw(sv->drawing_area);
}

void split_viewer_update_optimized(
    SplitViewer *sv,
    const uint8_t *opt_rgba, int opt_w, int opt_h
) {
    if (!sv) return;
    if (sv->opt_surface) cairo_surface_destroy(sv->opt_surface);
    sv->opt_surface = rgba_to_cairo_surface(opt_rgba, opt_w, opt_h);
    sv->opt_w = opt_w;
    sv->opt_h = opt_h;
    update_badge_visibility(sv);
    gtk_widget_queue_draw(sv->drawing_area);
}

void split_viewer_clear(SplitViewer *sv) {
    if (!sv) return;
    if (sv->orig_surface) cairo_surface_destroy(sv->orig_surface);
    if (sv->opt_surface) cairo_surface_destroy(sv->opt_surface);
    sv->orig_surface = NULL;
    sv->opt_surface = NULL;
    sv->orig_w = sv->orig_h = sv->opt_w = sv->opt_h = 0;
    update_badge_visibility(sv);
    gtk_widget_queue_draw(sv->drawing_area);
}

void split_viewer_set_mode(SplitViewer *sv, SplitViewMode mode) {
    if (!sv) return;
    sv->mode = mode;
    update_badge_visibility(sv);
    gtk_widget_queue_draw(sv->drawing_area);
}

SplitViewMode split_viewer_get_mode(const SplitViewer *sv) {
    return sv ? sv->mode : VIEW_MODE_SPLIT;
}

void split_viewer_set_split_pos(SplitViewer *sv, double pos) {
    if (!sv) return;
    if (pos < 0.0) pos = 0.0;
    if (pos > 1.0) pos = 1.0;
    sv->split_pos = pos;
    gtk_widget_queue_draw(sv->drawing_area);
}

double split_viewer_get_split_pos(const SplitViewer *sv) {
    return sv ? sv->split_pos : 0.5;
}

void split_viewer_reset_nub(SplitViewer *sv) {
    if (!sv) return;
    sv->split_pos = 0.5;
    gtk_widget_queue_draw(sv->drawing_area);
}

void split_viewer_set_bg_mode(SplitViewer *sv, CanvasBgMode bg) {
    if (!sv) return;
    sv->bg_mode = bg;
    gtk_widget_queue_draw(sv->drawing_area);
}

CanvasBgMode split_viewer_get_bg_mode(const SplitViewer *sv) {
    return sv ? sv->bg_mode : CANVAS_BG_CHECKER;
}

void split_viewer_zoom_fit(SplitViewer *sv) {
    if (!sv) return;
    sv->fit_mode = true;
    sv->pan_x = 0.0;
    sv->pan_y = 0.0;
    int ww = gtk_widget_get_width(sv->drawing_area);
    int wh = gtk_widget_get_height(sv->drawing_area);
    if (ww > 0 && wh > 0) {
        double sc = 1.0, ix = 0, iy = 0, iw = 0, ih = 0;
        compute_image_geometry(sv, ww, wh, &sc, &ix, &iy, &iw, &ih);
        update_zoom_label(sv);
    }
    gtk_widget_queue_draw(sv->drawing_area);
}

void split_viewer_zoom_100(SplitViewer *sv) {
    if (!sv) return;
    sv->fit_mode = false;
    sv->zoom = 1.0;
    sv->pan_x = 0.0;
    sv->pan_y = 0.0;
    update_zoom_label(sv);
    gtk_widget_queue_draw(sv->drawing_area);
}

void split_viewer_zoom_in(SplitViewer *sv) {
    if (!sv) return;
    sv->fit_mode = false;
    sv->zoom = fmin(16.0, sv->zoom * 1.25);
    update_zoom_label(sv);
    gtk_widget_queue_draw(sv->drawing_area);
}

void split_viewer_zoom_out(SplitViewer *sv) {
    if (!sv) return;
    sv->fit_mode = false;
    sv->zoom = fmax(0.05, sv->zoom / 1.25);
    update_zoom_label(sv);
    gtk_widget_queue_draw(sv->drawing_area);
}

void split_viewer_set_loading(SplitViewer *sv, bool loading) {
    if (!sv) return;
    gtk_widget_set_visible(sv->loading_pill, loading);
}

void split_viewer_set_badges(
    SplitViewer *sv,
    const char *orig_text,
    const char *opt_text,
    bool is_warning
) {
    if (!sv) return;
    if (orig_text) gtk_label_set_text(GTK_LABEL(sv->orig_badge), orig_text);
    if (opt_text) gtk_label_set_text(GTK_LABEL(sv->opt_badge), opt_text);
    if (is_warning) {
        gtk_widget_remove_css_class(sv->opt_badge, "hud-pill-accent");
        gtk_widget_add_css_class(sv->opt_badge, "hud-pill-warn");
    } else {
        gtk_widget_remove_css_class(sv->opt_badge, "hud-pill-warn");
        gtk_widget_add_css_class(sv->opt_badge, "hud-pill-accent");
    }
}
