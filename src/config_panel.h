#pragma once

#include "config.h"
#include <gtk/gtk.h>

typedef struct _ConfigPanel ConfigPanel;

typedef void (*ConfigChangedCb)(const QuantConfig *cfg, gpointer user_data);
typedef void (*ConfigActionCb)(gpointer user_data);

ConfigPanel *config_panel_new(const QuantConfig *initial_cfg, GtkWindow *parent_window);
GtkWidget *config_panel_widget(ConfigPanel *cp);

void config_panel_set_config(ConfigPanel *cp, const QuantConfig *cfg);
void config_panel_get_config(const ConfigPanel *cp, QuantConfig *out_cfg);

void config_panel_set_on_changed(ConfigPanel *cp, ConfigChangedCb cb, gpointer user_data);
void config_panel_set_on_save_default(ConfigPanel *cp, ConfigActionCb cb, gpointer user_data);
