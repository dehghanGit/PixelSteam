#pragma once

#include <adwaita.h>

GtkWidget *app_window_new(AdwApplication *app);
void app_window_open_path(GtkWidget *win, const char *path);
