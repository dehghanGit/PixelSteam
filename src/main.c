#include "window.h"
#include <adwaita.h>

static void load_app_css(void) {
    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_resource(provider, "/io/github/pixelsteam_studio/style.css");
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(),
        GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION
    );
    g_object_unref(provider);
}

static void on_startup(GApplication *app, gpointer user_data) {
    (void)app;
    (void)user_data;
    adw_style_manager_set_color_scheme(adw_style_manager_get_default(), ADW_COLOR_SCHEME_PREFER_DARK);
    load_app_css();
}

static void on_activate(GtkApplication *app, gpointer user_data) {
    (void)user_data;

    GtkWindow *win = gtk_application_get_active_window(app);
    if (!win) {
        win = GTK_WINDOW(app_window_new(ADW_APPLICATION(app)));
    }
    gtk_window_present(win);
}

static void on_open(GtkApplication *app, GFile **files, gint n_files, const gchar *hint, gpointer user_data) {
    (void)hint;
    (void)user_data;

    GtkWindow *win = gtk_application_get_active_window(app);
    if (!win) {
        win = GTK_WINDOW(app_window_new(ADW_APPLICATION(app)));
    }
    for (gint i = 0; i < n_files; i++) {
        char *path = g_file_get_path(files[i]);
        if (path) {
            app_window_open_path(GTK_WIDGET(win), path);
            g_free(path);
        }
    }
    gtk_window_present(win);
}

int main(int argc, char *argv[]) {
    AdwApplication *app = adw_application_new(
        "io.github.pixelsteam_studio",
        G_APPLICATION_HANDLES_OPEN
    );
    g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(app, "open", G_CALLBACK(on_open), NULL);

    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
