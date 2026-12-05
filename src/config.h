#pragma once

#include <glib.h>
#include <stdbool.h>
#include <stddef.h>

#define QUANT_MAX_RECENT_PATHS 10

typedef enum {
    OUTPUT_MODE_SUFFIX = 0,
    OUTPUT_MODE_FOLDER = 1,
    OUTPUT_MODE_OVERWRITE = 2,
} QuantOutputMode;

typedef struct {
    int quality_min;           /* 0..100 */
    int quality_max;           /* 0..100 */
    int max_colors;            /* 2..256 */
    int speed;                 /* 1..11 (1=slowest/best, 11=fastest) */
    double dithering;          /* 0.0..1.0 (Floyd-Steinberg) */
    int posterize;             /* 0..4 bits */
    bool strip_metadata;       /* remove optional PNG chunks */
    bool fast_zlib;            /* false=level 9 (best), true=level 1 (fast) */
    bool skip_if_larger;       /* skip writing if output >= input */
    bool ie_bug;               /* --iebug: round alpha > 238 to 255 */
    bool last_index_transparent; /* --transbug */

    bool resize_enabled;
    int resize_max_width;      /* 16..16384 */
    int resize_max_height;     /* 16..16384 */

    QuantOutputMode output_mode;
    char output_suffix[64];
    char output_folder[1024];
    bool overwrite_existing;
} QuantConfig;

typedef struct {
    const char *id;
    const char *name;
    const char *description;
    int quality_min;
    int quality_max;
    int max_colors;
    int speed;
    double dithering;
    int posterize;
    bool strip_metadata;
    bool fast_zlib;
} QuantPreset;

void quant_config_init_factory(QuantConfig *cfg);
void quant_config_sanitize(QuantConfig *cfg);
bool quant_config_equal(const QuantConfig *a, const QuantConfig *b);

const QuantPreset *quant_presets_get(size_t *count);
void quant_config_apply_preset(QuantConfig *cfg, const QuantPreset *preset);
int quant_config_matching_preset(const QuantConfig *cfg);

/* Persistence in ~/.config/pixelsteam-studio/defaults.ini (or custom path) */
char *quant_config_default_path(void);
bool quant_config_load_from_file(QuantConfig *cfg, const char *path);
bool quant_config_save_to_file(const QuantConfig *cfg, const char *path);
void quant_config_load_default(QuantConfig *cfg);
bool quant_config_save_as_default(const QuantConfig *cfg);
bool quant_config_has_user_default(void);
bool quant_config_reset_factory_default(void);

/* Path formatting & recent export folders (max QUANT_MAX_RECENT_PATHS) */
char *quant_path_expand(const char *path);
char *quant_path_display(const char *path);

char *quant_recent_paths_file_path(void);
GPtrArray *quant_recent_paths_load_from_file(const char *file_path);
bool quant_recent_paths_save_to_file(const GPtrArray *paths, const char *file_path);
bool quant_recent_paths_add_to_file(const char *dir_path, const char *file_path);
GPtrArray *quant_recent_paths_load(void);
bool quant_recent_paths_add(const char *dir_path);
