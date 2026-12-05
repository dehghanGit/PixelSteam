#pragma once

#include "config.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct QuantPngChunk {
    struct QuantPngChunk *next;
    uint8_t *data;
    size_t size;
    uint8_t name[5];
    uint8_t location;
} QuantPngChunk;

typedef struct {
    uint8_t *rgba;          /* width * height * 4 straight RGBA8 */
    int width;
    int height;
    size_t file_size;
    double gamma;
    bool is_srgb;
    bool has_alpha;
    char format_label[32];  /* e.g. "PNG", "JPEG", "WebP" */
    QuantPngChunk *chunks;
} QuantDecodedImage;

typedef struct {
    bool ok;
    bool aborted;
    bool quality_too_low;
    bool skipped_larger;

    uint8_t *png_bytes;     /* encoded PNG8 file bytes in memory */
    size_t png_size;

    uint8_t *rgba_preview;  /* width * height * 4 straight RGBA8 of quantized result */
    int width;
    int height;

    int palette_colors;
    int bit_depth;
    int quality_score;      /* 0..100 from libimagequant */
    double mse;

    char error_msg[256];
} QuantOutputResult;

typedef bool (*QuantCancelFn)(void *user_data);

void quant_decoded_image_free(QuantDecodedImage *img);
void quant_output_result_free(QuantOutputResult *res);

bool quant_is_supported_extension(const char *path);
bool quant_decode_file(const char *path, QuantDecodedImage *out, char **err_msg);

/* Quantize and encode to PNG8 in memory.
 * If allow_quality_fallback is true and LIQ_QUALITY_TOO_LOW occurs,
 * sets quality_too_low=true and retries with min_quality=0 so preview stays visible.
 */
void quant_compress_image(
    const QuantDecodedImage *src,
    const QuantConfig *cfg,
    bool allow_quality_fallback,
    QuantCancelFn cancel_fn,
    void *cancel_data,
    QuantOutputResult *out
);

/* Compute output path according to cfg->output_mode */
char *quant_build_output_path(const char *input_path, const QuantConfig *cfg);

/* Atomic write to destination path */
bool quant_write_file_atomic(
    const char *dest_path,
    const uint8_t *data,
    size_t len,
    bool overwrite,
    char **err_msg
);

/* Utility: format byte count nicely (e.g. "124.5 KB") */
void quant_format_bytes(size_t bytes, char *buf, size_t buf_sz);
