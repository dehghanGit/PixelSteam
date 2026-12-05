#include "config.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const QuantPreset BUILTIN_PRESETS[] = {
    {
        .id = "balanced",
        .name = "Balanced (Default)",
        .description = "Great visual fidelity with strong file-size reduction",
        .quality_min = 50,
        .quality_max = 85,
        .max_colors = 256,
        .speed = 3,
        .dithering = 1.0,
        .posterize = 0,
        .strip_metadata = true,
        .fast_zlib = false,
    },
    {
        .id = "high_quality",
        .name = "High Fidelity",
        .description = "Near-lossless quality for photography and hero assets",
        .quality_min = 85,
        .quality_max = 100,
        .max_colors = 256,
        .speed = 1,
        .dithering = 1.0,
        .posterize = 0,
        .strip_metadata = false,
        .fast_zlib = false,
    },
    {
        .id = "web_compact",
        .name = "Web Compact",
        .description = "Aggressive savings for web pages and UI screenshots",
        .quality_min = 50,
        .quality_max = 75,
        .max_colors = 128,
        .speed = 3,
        .dithering = 0.85,
        .posterize = 0,
        .strip_metadata = true,
        .fast_zlib = false,
    },
    {
        .id = "tiny_icons",
        .name = "Ultra Small / Icons",
        .description = "Minimal palette size for flat illustrations and sprites",
        .quality_min = 30,
        .quality_max = 65,
        .max_colors = 64,
        .speed = 2,
        .dithering = 0.70,
        .posterize = 0,
        .strip_metadata = true,
        .fast_zlib = false,
    },
    {
        .id = "ordered_clean",
        .name = "Clean Flat (No Dither)",
        .description = "Smooth flat gradients without Floyd-Steinberg grain",
        .quality_min = 75,
        .quality_max = 95,
        .max_colors = 256,
        .speed = 2,
        .dithering = 0.0,
        .posterize = 0,
        .strip_metadata = true,
        .fast_zlib = false,
    },
};

void quant_config_init_factory(QuantConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->quality_min = 50;
    cfg->quality_max = 85;
    cfg->max_colors = 256;
    cfg->speed = 3;
    cfg->dithering = 1.0;
    cfg->posterize = 0;
    cfg->strip_metadata = true;
    cfg->fast_zlib = false;
    cfg->skip_if_larger = true;
    cfg->ie_bug = false;
    cfg->last_index_transparent = false;

    cfg->resize_enabled = false;
    cfg->resize_max_width = 1920;
    cfg->resize_max_height = 1080;

    cfg->output_mode = OUTPUT_MODE_SUFFIX;
    snprintf(cfg->output_suffix, sizeof(cfg->output_suffix), "-fs8.png");
    cfg->output_folder[0] = '\0';
    cfg->overwrite_existing = false;
}

static int clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

void quant_config_sanitize(QuantConfig *cfg) {
    if (!cfg) return;
    cfg->quality_min = clamp_int(cfg->quality_min, 0, 100);
    cfg->quality_max = clamp_int(cfg->quality_max, 0, 100);
    if (cfg->quality_min > cfg->quality_max) {
        cfg->quality_max = cfg->quality_min;
    }
    cfg->max_colors = clamp_int(cfg->max_colors, 2, 256);
    cfg->speed = clamp_int(cfg->speed, 1, 11);
    if (cfg->dithering < 0.0) cfg->dithering = 0.0;
    if (cfg->dithering > 1.0) cfg->dithering = 1.0;
    cfg->posterize = clamp_int(cfg->posterize, 0, 4);
    cfg->resize_max_width = clamp_int(cfg->resize_max_width, 16, 16384);
    cfg->resize_max_height = clamp_int(cfg->resize_max_height, 16, 16384);
    if (cfg->output_mode < OUTPUT_MODE_SUFFIX || cfg->output_mode > OUTPUT_MODE_OVERWRITE) {
        cfg->output_mode = OUTPUT_MODE_SUFFIX;
    }
    if (cfg->output_suffix[0] == '\0') {
        snprintf(cfg->output_suffix, sizeof(cfg->output_suffix), "-fs8.png");
    }
    if (cfg->output_folder[0] != '\0') {
        char *expanded = quant_path_expand(cfg->output_folder);
        snprintf(cfg->output_folder, sizeof(cfg->output_folder), "%s", expanded);
        g_free(expanded);
    }
}

bool quant_config_equal(const QuantConfig *a, const QuantConfig *b) {
    if (!a || !b) return false;
    return a->quality_min == b->quality_min &&
           a->quality_max == b->quality_max &&
           a->max_colors == b->max_colors &&
           a->speed == b->speed &&
           fabs(a->dithering - b->dithering) < 1e-4 &&
           a->posterize == b->posterize &&
           a->strip_metadata == b->strip_metadata &&
           a->fast_zlib == b->fast_zlib &&
           a->skip_if_larger == b->skip_if_larger &&
           a->ie_bug == b->ie_bug &&
           a->last_index_transparent == b->last_index_transparent &&
           a->resize_enabled == b->resize_enabled &&
           a->resize_max_width == b->resize_max_width &&
           a->resize_max_height == b->resize_max_height &&
           a->output_mode == b->output_mode &&
           strcmp(a->output_suffix, b->output_suffix) == 0 &&
           strcmp(a->output_folder, b->output_folder) == 0 &&
           a->overwrite_existing == b->overwrite_existing;
}

const QuantPreset *quant_presets_get(size_t *count) {
    if (count) *count = sizeof(BUILTIN_PRESETS) / sizeof(BUILTIN_PRESETS[0]);
    return BUILTIN_PRESETS;
}

void quant_config_apply_preset(QuantConfig *cfg, const QuantPreset *preset) {
    if (!cfg || !preset) return;
    cfg->quality_min = preset->quality_min;
    cfg->quality_max = preset->quality_max;
    cfg->max_colors = preset->max_colors;
    cfg->speed = preset->speed;
    cfg->dithering = preset->dithering;
    cfg->posterize = preset->posterize;
    cfg->strip_metadata = preset->strip_metadata;
    cfg->fast_zlib = preset->fast_zlib;
    quant_config_sanitize(cfg);
}

int quant_config_matching_preset(const QuantConfig *cfg) {
    if (!cfg) return -1;
    size_t count = 0;
    const QuantPreset *presets = quant_presets_get(&count);
    for (size_t i = 0; i < count; i++) {
        const QuantPreset *p = &presets[i];
        if (cfg->quality_min == p->quality_min &&
            cfg->quality_max == p->quality_max &&
            cfg->max_colors == p->max_colors &&
            cfg->speed == p->speed &&
            fabs(cfg->dithering - p->dithering) < 0.01 &&
            cfg->posterize == p->posterize &&
            cfg->strip_metadata == p->strip_metadata &&
            cfg->fast_zlib == p->fast_zlib) {
            return (int)i;
        }
    }
    return -1;
}

char *quant_config_default_path(void) {
    return g_build_filename(g_get_user_config_dir(), "pixelsteam-studio", "defaults.ini", NULL);
}

bool quant_config_load_from_file(QuantConfig *cfg, const char *path) {
    if (!cfg || !path) return false;
    GKeyFile *kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        g_key_file_free(kf);
        return false;
    }

    quant_config_init_factory(cfg);

    const char *grp = "Compression";
    if (g_key_file_has_key(kf, grp, "quality_min", NULL))
        cfg->quality_min = g_key_file_get_integer(kf, grp, "quality_min", NULL);
    if (g_key_file_has_key(kf, grp, "quality_max", NULL))
        cfg->quality_max = g_key_file_get_integer(kf, grp, "quality_max", NULL);
    if (g_key_file_has_key(kf, grp, "max_colors", NULL))
        cfg->max_colors = g_key_file_get_integer(kf, grp, "max_colors", NULL);
    if (g_key_file_has_key(kf, grp, "speed", NULL))
        cfg->speed = g_key_file_get_integer(kf, grp, "speed", NULL);
    if (g_key_file_has_key(kf, grp, "dithering", NULL))
        cfg->dithering = g_key_file_get_double(kf, grp, "dithering", NULL);
    if (g_key_file_has_key(kf, grp, "posterize", NULL))
        cfg->posterize = g_key_file_get_integer(kf, grp, "posterize", NULL);
    if (g_key_file_has_key(kf, grp, "strip_metadata", NULL))
        cfg->strip_metadata = g_key_file_get_boolean(kf, grp, "strip_metadata", NULL);
    if (g_key_file_has_key(kf, grp, "fast_zlib", NULL))
        cfg->fast_zlib = g_key_file_get_boolean(kf, grp, "fast_zlib", NULL);
    if (g_key_file_has_key(kf, grp, "skip_if_larger", NULL))
        cfg->skip_if_larger = g_key_file_get_boolean(kf, grp, "skip_if_larger", NULL);
    if (g_key_file_has_key(kf, grp, "ie_bug", NULL))
        cfg->ie_bug = g_key_file_get_boolean(kf, grp, "ie_bug", NULL);
    if (g_key_file_has_key(kf, grp, "last_index_transparent", NULL))
        cfg->last_index_transparent = g_key_file_get_boolean(kf, grp, "last_index_transparent", NULL);

    const char *rgrp = "Resize";
    if (g_key_file_has_key(kf, rgrp, "enabled", NULL))
        cfg->resize_enabled = g_key_file_get_boolean(kf, rgrp, "enabled", NULL);
    if (g_key_file_has_key(kf, rgrp, "max_width", NULL))
        cfg->resize_max_width = g_key_file_get_integer(kf, rgrp, "max_width", NULL);
    if (g_key_file_has_key(kf, rgrp, "max_height", NULL))
        cfg->resize_max_height = g_key_file_get_integer(kf, rgrp, "max_height", NULL);

    const char *ogrp = "Output";
    if (g_key_file_has_key(kf, ogrp, "mode", NULL))
        cfg->output_mode = (QuantOutputMode)g_key_file_get_integer(kf, ogrp, "mode", NULL);
    if (g_key_file_has_key(kf, ogrp, "suffix", NULL)) {
        char *s = g_key_file_get_string(kf, ogrp, "suffix", NULL);
        if (s) {
            snprintf(cfg->output_suffix, sizeof(cfg->output_suffix), "%s", s);
            g_free(s);
        }
    }
    if (g_key_file_has_key(kf, ogrp, "folder", NULL)) {
        char *f = g_key_file_get_string(kf, ogrp, "folder", NULL);
        if (f) {
            snprintf(cfg->output_folder, sizeof(cfg->output_folder), "%s", f);
            g_free(f);
        }
    }
    if (g_key_file_has_key(kf, ogrp, "overwrite_existing", NULL))
        cfg->overwrite_existing = g_key_file_get_boolean(kf, ogrp, "overwrite_existing", NULL);

    quant_config_sanitize(cfg);
    g_key_file_free(kf);
    return true;
}

bool quant_config_save_to_file(const QuantConfig *cfg, const char *path) {
    if (!cfg || !path) return false;
    QuantConfig clean = *cfg;
    quant_config_sanitize(&clean);

    char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);

    GKeyFile *kf = g_key_file_new();
    const char *grp = "Compression";
    g_key_file_set_integer(kf, grp, "quality_min", clean.quality_min);
    g_key_file_set_integer(kf, grp, "quality_max", clean.quality_max);
    g_key_file_set_integer(kf, grp, "max_colors", clean.max_colors);
    g_key_file_set_integer(kf, grp, "speed", clean.speed);
    g_key_file_set_double(kf, grp, "dithering", clean.dithering);
    g_key_file_set_integer(kf, grp, "posterize", clean.posterize);
    g_key_file_set_boolean(kf, grp, "strip_metadata", clean.strip_metadata);
    g_key_file_set_boolean(kf, grp, "fast_zlib", clean.fast_zlib);
    g_key_file_set_boolean(kf, grp, "skip_if_larger", clean.skip_if_larger);
    g_key_file_set_boolean(kf, grp, "ie_bug", clean.ie_bug);
    g_key_file_set_boolean(kf, grp, "last_index_transparent", clean.last_index_transparent);

    const char *rgrp = "Resize";
    g_key_file_set_boolean(kf, rgrp, "enabled", clean.resize_enabled);
    g_key_file_set_integer(kf, rgrp, "max_width", clean.resize_max_width);
    g_key_file_set_integer(kf, rgrp, "max_height", clean.resize_max_height);

    const char *ogrp = "Output";
    g_key_file_set_integer(kf, ogrp, "mode", (int)clean.output_mode);
    g_key_file_set_string(kf, ogrp, "suffix", clean.output_suffix);
    g_key_file_set_string(kf, ogrp, "folder", clean.output_folder);
    g_key_file_set_boolean(kf, ogrp, "overwrite_existing", clean.overwrite_existing);

    gsize len = 0;
    char *data = g_key_file_to_data(kf, &len, NULL);
    bool ok = false;
    if (data) {
        ok = g_file_set_contents(path, data, (gssize)len, NULL);
        g_free(data);
    }
    g_key_file_free(kf);
    return ok;
}

void quant_config_load_default(QuantConfig *cfg) {
    char *path = quant_config_default_path();
    if (!quant_config_load_from_file(cfg, path)) {
        quant_config_init_factory(cfg);
    }
    g_free(path);
}

bool quant_config_save_as_default(const QuantConfig *cfg) {
    char *path = quant_config_default_path();
    bool ok = quant_config_save_to_file(cfg, path);
    g_free(path);
    return ok;
}

bool quant_config_has_user_default(void) {
    char *path = quant_config_default_path();
    bool exists = g_file_test(path, G_FILE_TEST_EXISTS);
    g_free(path);
    return exists;
}

bool quant_config_reset_factory_default(void) {
    char *path = quant_config_default_path();
    bool ok = true;
    if (g_file_test(path, G_FILE_TEST_EXISTS)) {
        ok = (g_unlink(path) == 0);
    }
    g_free(path);
    return ok;
}

static void strip_trailing_slashes(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 1 && s[len - 1] == '/') {
        s[--len] = '\0';
    }
}

char *quant_path_expand(const char *path) {
    if (!path) return g_strdup("");
    char *trimmed = g_strdup(path);
    g_strstrip(trimmed);
    if (trimmed[0] == '\0') {
        return trimmed;
    }

    char *expanded = NULL;
    if (strcmp(trimmed, "~") == 0) {
        expanded = g_strdup(g_get_home_dir());
    } else if (strncmp(trimmed, "~/", 2) == 0) {
        const char *rest = trimmed + 2;
        while (*rest == '/') rest++;
        if (*rest == '\0') {
            expanded = g_strdup(g_get_home_dir());
        } else {
            expanded = g_build_filename(g_get_home_dir(), rest, NULL);
        }
    } else {
        expanded = g_strdup(trimmed);
    }
    g_free(trimmed);
    strip_trailing_slashes(expanded);
    return expanded;
}

char *quant_path_display(const char *path) {
    if (!path || path[0] == '\0') return g_strdup("");
    char *norm = quant_path_expand(path);
    const char *home = g_get_home_dir();
    if (home && home[0] != '\0') {
        size_t hlen = strlen(home);
        if (strcmp(norm, home) == 0) {
            g_free(norm);
            return g_strdup("~/");
        }
        if (strncmp(norm, home, hlen) == 0 && norm[hlen] == '/') {
            char *res = g_strdup_printf("~%s", norm + hlen);
            g_free(norm);
            return res;
        }
    }
    return norm;
}

char *quant_recent_paths_file_path(void) {
    return g_build_filename(g_get_user_config_dir(), "pixelsteam-studio", "recent_paths.ini", NULL);
}

GPtrArray *quant_recent_paths_load_from_file(const char *file_path) {
    GPtrArray *arr = g_ptr_array_new_with_free_func(g_free);
    if (!file_path) return arr;

    GKeyFile *kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, file_path, G_KEY_FILE_NONE, NULL)) {
        g_key_file_free(kf);
        return arr;
    }

    gsize len = 0;
    gchar **list = g_key_file_get_string_list(kf, "Recent", "paths", &len, NULL);
    if (list) {
        for (gsize i = 0; i < len && arr->len < QUANT_MAX_RECENT_PATHS; i++) {
            char *norm = quant_path_expand(list[i]);
            if (norm[0] == '\0') {
                g_free(norm);
                continue;
            }
            bool dup = false;
            for (guint j = 0; j < arr->len; j++) {
                if (strcmp((const char *)g_ptr_array_index(arr, j), norm) == 0) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                g_ptr_array_add(arr, norm);
            } else {
                g_free(norm);
            }
        }
        g_strfreev(list);
    }

    g_key_file_free(kf);
    return arr;
}

bool quant_recent_paths_save_to_file(const GPtrArray *paths, const char *file_path) {
    if (!paths || !file_path) return false;

    char *dir = g_path_get_dirname(file_path);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);

    GKeyFile *kf = g_key_file_new();
    guint count = paths->len;
    if (count > QUANT_MAX_RECENT_PATHS) {
        count = QUANT_MAX_RECENT_PATHS;
    }

    if (count > 0) {
        const gchar **strv = g_new(const gchar *, count);
        for (guint i = 0; i < count; i++) {
            strv[i] = (const gchar *)g_ptr_array_index((GPtrArray *)paths, i);
        }
        g_key_file_set_string_list(kf, "Recent", "paths", strv, count);
        g_free(strv);
    } else {
        const gchar *empty[] = {NULL};
        g_key_file_set_string_list(kf, "Recent", "paths", empty, 0);
    }

    gsize len = 0;
    char *data = g_key_file_to_data(kf, &len, NULL);
    bool ok = false;
    if (data) {
        ok = g_file_set_contents(file_path, data, (gssize)len, NULL);
        g_free(data);
    }
    g_key_file_free(kf);
    return ok;
}

bool quant_recent_paths_add_to_file(const char *dir_path, const char *file_path) {
    if (!dir_path || !file_path) return false;
    char *norm = quant_path_expand(dir_path);
    if (norm[0] == '\0') {
        g_free(norm);
        return false;
    }

    GPtrArray *arr = quant_recent_paths_load_from_file(file_path);
    for (guint i = 0; i < arr->len; i++) {
        if (strcmp((const char *)g_ptr_array_index(arr, i), norm) == 0) {
            g_ptr_array_remove_index(arr, i);
            break;
        }
    }
    g_ptr_array_insert(arr, 0, norm);
    while (arr->len > QUANT_MAX_RECENT_PATHS) {
        g_ptr_array_remove_index(arr, arr->len - 1);
    }

    bool ok = quant_recent_paths_save_to_file(arr, file_path);
    g_ptr_array_unref(arr);
    return ok;
}

GPtrArray *quant_recent_paths_load(void) {
    char *path = quant_recent_paths_file_path();
    GPtrArray *arr = quant_recent_paths_load_from_file(path);
    g_free(path);
    return arr;
}

bool quant_recent_paths_add(const char *dir_path) {
    char *path = quant_recent_paths_file_path();
    bool ok = quant_recent_paths_add_to_file(dir_path, path);
    g_free(path);
    return ok;
}
