#include "quant_engine.h"
#include "libimagequant.h"

#include <errno.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <limits.h>
#include <math.h>
#include <png.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef Z_BEST_COMPRESSION
#define Z_BEST_COMPRESSION 9
#endif
#ifndef Z_BEST_SPEED
#define Z_BEST_SPEED 1
#endif

static void free_chunks(QuantPngChunk *c) {
    while (c) {
        QuantPngChunk *next = c->next;
        free(c->data);
        free(c);
        c = next;
    }
}

void quant_decoded_image_free(QuantDecodedImage *img) {
    if (!img) return;
    free(img->rgba);
    free_chunks(img->chunks);
    memset(img, 0, sizeof(*img));
}

void quant_output_result_free(QuantOutputResult *res) {
    if (!res) return;
    free(res->png_bytes);
    free(res->rgba_preview);
    memset(res, 0, sizeof(*res));
}

bool quant_is_supported_extension(const char *path) {
    if (!path) return false;
    const char *dot = strrchr(path, '.');
    if (!dot) return false;
    static const char *const exts[] = {
        ".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp", ".tif", ".tiff", ".ico", ".avif", ".jxl", NULL
    };
    for (int i = 0; exts[i]; i++) {
        if (g_ascii_strcasecmp(dot, exts[i]) == 0) return true;
    }
    return false;
}

typedef struct {
    FILE *fp;
    size_t bytes_read;
} PngReadCtx;

static void png_read_cb(png_structp png_ptr, png_bytep data, png_size_t length) {
    PngReadCtx *ctx = (PngReadCtx *)png_get_io_ptr(png_ptr);
    size_t r = fread(data, 1, length, ctx->fp);
    if (r != length) {
        png_error(png_ptr, "Read error");
    }
    ctx->bytes_read += r;
}

static int png_chunk_cb(png_structp png_ptr, png_unknown_chunkp in_chunk) {
    if (memcmp("iCCP", in_chunk->name, 5) == 0 ||
        memcmp("cHRM", in_chunk->name, 5) == 0 ||
        memcmp("gAMA", in_chunk->name, 5) == 0) {
        return 0;
    }
    if (in_chunk->location == 0) return 1;

    QuantPngChunk **head = (QuantPngChunk **)png_get_user_chunk_ptr(png_ptr);
    QuantPngChunk *chunk = malloc(sizeof(QuantPngChunk));
    if (!chunk) return 1;
    memcpy(chunk->name, in_chunk->name, 5);
    chunk->size = in_chunk->size;
    chunk->location = in_chunk->location;
    chunk->data = in_chunk->size ? malloc(in_chunk->size) : NULL;
    if (in_chunk->size && chunk->data) {
        memcpy(chunk->data, in_chunk->data, in_chunk->size);
    }
    chunk->next = *head;
    *head = chunk;
    return 1;
}

static void png_silent_warn(png_structp png_ptr, png_const_charp msg) {
    (void)png_ptr;
    (void)msg;
}

typedef struct {
    jmp_buf jmp;
} PngErrCtx;

static void png_err_cb(png_structp png_ptr, png_const_charp msg) {
    (void)msg;
    PngErrCtx *ctx = (PngErrCtx *)png_get_error_ptr(png_ptr);
    longjmp(ctx->jmp, 1);
}

static bool decode_png_libpng(const char *path, QuantDecodedImage *out, char **err_msg) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        if (err_msg) *err_msg = g_strdup_printf("Cannot open file: %s", g_strerror(errno));
        return false;
    }

    uint8_t sig[8] = {0};
    if (fread(sig, 1, 8, fp) != 8 || png_sig_cmp(sig, 0, 8) != 0) {
        fclose(fp);
        return false; /* Not a PNG; caller can try gdk-pixbuf */
    }
    rewind(fp);

    struct stat st;
    size_t file_size = 0;
    if (fstat(fileno(fp), &st) == 0 && st.st_size >= 0) {
        file_size = (size_t)st.st_size;
    }

    PngErrCtx err_ctx;
    png_structp png_ptr = png_create_read_struct(PNG_LIBPNG_VER_STRING, &err_ctx, png_err_cb, png_silent_warn);
    if (!png_ptr) {
        fclose(fp);
        if (err_msg) *err_msg = g_strdup("Failed to create PNG read struct");
        return false;
    }

    png_infop info_ptr = png_create_info_struct(png_ptr);
    if (!info_ptr) {
        png_destroy_read_struct(&png_ptr, NULL, NULL);
        fclose(fp);
        if (err_msg) *err_msg = g_strdup("Failed to create PNG info struct");
        return false;
    }

    uint8_t *rgba = NULL;
    png_bytepp row_ptrs = NULL;
    QuantPngChunk *chunks = NULL;

    if (setjmp(err_ctx.jmp)) {
        free(row_ptrs);
        free(rgba);
        free_chunks(chunks);
        png_destroy_read_struct(&png_ptr, &info_ptr, NULL);
        fclose(fp);
        if (err_msg) *err_msg = g_strdup("Corrupted or unsupported PNG stream");
        return false;
    }

#if defined(PNG_SKIP_sRGB_CHECK_PROFILE) && defined(PNG_SET_OPTION_SUPPORTED)
    png_set_option(png_ptr, PNG_SKIP_sRGB_CHECK_PROFILE, PNG_OPTION_ON);
#endif

    png_set_keep_unknown_chunks(png_ptr, PNG_HANDLE_CHUNK_IF_SAFE, (png_const_bytep)"pHYs\0iTXt\0tEXt\0zTXt", 4);
    png_set_read_user_chunk_fn(png_ptr, &chunks, png_chunk_cb);

    PngReadCtx read_ctx = { .fp = fp, .bytes_read = 0 };
    png_set_read_fn(png_ptr, &read_ctx, png_read_cb);
    png_read_info(png_ptr, info_ptr);

    png_uint_32 width = 0, height = 0;
    int bit_depth = 0, color_type = 0;
    png_get_IHDR(png_ptr, info_ptr, &width, &height, &bit_depth, &color_type, NULL, NULL, NULL);

    if (width == 0 || height == 0 || width > 32768 || height > 32768) {
        longjmp(err_ctx.jmp, 1);
    }

    if (color_type == PNG_COLOR_TYPE_PALETTE) {
        png_set_palette_to_rgb(png_ptr);
    }
    if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8) {
        png_set_expand_gray_1_2_4_to_8(png_ptr);
    }
    if (png_get_valid(png_ptr, info_ptr, PNG_INFO_tRNS)) {
        png_set_tRNS_to_alpha(png_ptr);
    }
    if (bit_depth == 16) {
        png_set_strip_16(png_ptr);
    }
    if (!(color_type & PNG_COLOR_MASK_COLOR)) {
        png_set_gray_to_rgb(png_ptr);
    }
    if (!(color_type & PNG_COLOR_MASK_ALPHA) && !png_get_valid(png_ptr, info_ptr, PNG_INFO_tRNS)) {
        png_set_filler(png_ptr, 0xFF, PNG_FILLER_AFTER);
    }

    double gamma = 0.45455;
    bool is_srgb = false;
    if (png_get_valid(png_ptr, info_ptr, PNG_INFO_sRGB)) {
        is_srgb = true;
    } else if (png_get_gAMA(png_ptr, info_ptr, &gamma)) {
        if (gamma <= 0.0 || gamma > 1.0) gamma = 0.45455;
    }

    png_set_interlace_handling(png_ptr);
    png_read_update_info(png_ptr, info_ptr);

    png_size_t rowbytes = png_get_rowbytes(png_ptr, info_ptr);
    if (rowbytes != (png_size_t)width * 4 || (size_t)height > SIZE_MAX / rowbytes) {
        longjmp(err_ctx.jmp, 1);
    }

    rgba = malloc((size_t)height * rowbytes);
    row_ptrs = malloc((size_t)height * sizeof(png_bytep));
    if (!rgba || !row_ptrs) {
        longjmp(err_ctx.jmp, 1);
    }
    for (png_uint_32 y = 0; y < height; y++) {
        row_ptrs[y] = rgba + (size_t)y * rowbytes;
    }

    png_read_image(png_ptr, row_ptrs);
    png_read_end(png_ptr, NULL);

    free(row_ptrs);
    png_destroy_read_struct(&png_ptr, &info_ptr, NULL);
    fclose(fp);

    memset(out, 0, sizeof(*out));
    out->rgba = rgba;
    out->width = (int)width;
    out->height = (int)height;
    out->file_size = file_size > 0 ? file_size : read_ctx.bytes_read;
    out->gamma = gamma;
    out->is_srgb = is_srgb;
    out->chunks = chunks;
    snprintf(out->format_label, sizeof(out->format_label), "PNG");

    bool has_alpha = false;
    size_t total = (size_t)width * (size_t)height;
    for (size_t i = 0; i < total; i++) {
        if (rgba[i * 4 + 3] < 255) {
            has_alpha = true;
            break;
        }
    }
    out->has_alpha = has_alpha;
    return true;
}

static bool decode_gdk_pixbuf(const char *path, QuantDecodedImage *out, char **err_msg) {
    GError *gerr = NULL;
    GdkPixbuf *raw = gdk_pixbuf_new_from_file(path, &gerr);
    if (!raw) {
        if (err_msg) *err_msg = g_strdup(gerr ? gerr->message : "Failed to decode image");
        g_clear_error(&gerr);
        return false;
    }

    GdkPixbuf *pb = gdk_pixbuf_apply_embedded_orientation(raw);
    g_object_unref(raw);

    int w = gdk_pixbuf_get_width(pb);
    int h = gdk_pixbuf_get_height(pb);
    int n_ch = gdk_pixbuf_get_n_channels(pb);
    int rowstride = gdk_pixbuf_get_rowstride(pb);
    const guchar *pixels = gdk_pixbuf_get_pixels(pb);

    if (w <= 0 || h <= 0 || (n_ch != 3 && n_ch != 4)) {
        g_object_unref(pb);
        if (err_msg) *err_msg = g_strdup("Unsupported pixel format");
        return false;
    }

    uint8_t *rgba = malloc((size_t)w * (size_t)h * 4);
    if (!rgba) {
        g_object_unref(pb);
        if (err_msg) *err_msg = g_strdup("Out of memory decoding image");
        return false;
    }

    bool has_alpha = false;
    for (int y = 0; y < h; y++) {
        const guchar *src_row = pixels + (size_t)y * (size_t)rowstride;
        uint8_t *dst_row = rgba + (size_t)y * (size_t)w * 4;
        if (n_ch == 4) {
            memcpy(dst_row, src_row, (size_t)w * 4);
            if (!has_alpha) {
                for (int x = 0; x < w; x++) {
                    if (src_row[x * 4 + 3] < 255) {
                        has_alpha = true;
                        break;
                    }
                }
            }
        } else {
            for (int x = 0; x < w; x++) {
                dst_row[x * 4 + 0] = src_row[x * 3 + 0];
                dst_row[x * 4 + 1] = src_row[x * 3 + 1];
                dst_row[x * 4 + 2] = src_row[x * 3 + 2];
                dst_row[x * 4 + 3] = 255;
            }
        }
    }
    g_object_unref(pb);

    struct stat st;
    size_t file_size = 0;
    if (g_stat(path, &st) == 0 && st.st_size >= 0) {
        file_size = (size_t)st.st_size;
    }

    memset(out, 0, sizeof(*out));
    out->rgba = rgba;
    out->width = w;
    out->height = h;
    out->file_size = file_size;
    out->gamma = 0.45455;
    out->is_srgb = true;
    out->has_alpha = has_alpha;
    out->chunks = NULL;

    GdkPixbufFormat *fmt = gdk_pixbuf_get_file_info(path, NULL, NULL);
    if (fmt) {
        char *fname = gdk_pixbuf_format_get_name(fmt);
        if (fname) {
            char *up = g_ascii_strup(fname, -1);
            snprintf(out->format_label, sizeof(out->format_label), "%s", up);
            g_free(up);
            g_free(fname);
        }
    }
    if (out->format_label[0] == '\0') {
        snprintf(out->format_label, sizeof(out->format_label), "IMAGE");
    }

    return true;
}

bool quant_decode_file(const char *path, QuantDecodedImage *out, char **err_msg) {
    if (!path || !out) return false;
    memset(out, 0, sizeof(*out));

    /* Check if PNG signature first so we get full chunk/gamma fidelity */
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        if (err_msg) *err_msg = g_strdup_printf("Cannot open file: %s", g_strerror(errno));
        return false;
    }
    uint8_t sig[8] = {0};
    bool is_png = (fread(sig, 1, 8, fp) == 8 && png_sig_cmp(sig, 0, 8) == 0);
    fclose(fp);

    if (is_png) {
        return decode_png_libpng(path, out, err_msg);
    }
    return decode_gdk_pixbuf(path, out, err_msg);
}

/* Premultiplied bilinear/box downscale for clean transparent edges */
static uint8_t *resize_rgba_premul(const uint8_t *src, int sw, int sh, int dw, int dh) {
    uint8_t *dst = malloc((size_t)dw * (size_t)dh * 4);
    if (!dst) return NULL;

    double sx_ratio = (double)sw / (double)dw;
    double sy_ratio = (double)sh / (double)dh;

    for (int dy = 0; dy < dh; dy++) {
        double sy0 = dy * sy_ratio;
        double sy1 = (dy + 1) * sy_ratio;
        int iy0 = (int)floor(sy0);
        int iy1 = (int)ceil(sy1);
        if (iy1 > sh) iy1 = sh;
        if (iy1 <= iy0) iy1 = iy0 + 1;

        for (int dx = 0; dx < dw; dx++) {
            double sx0 = dx * sx_ratio;
            double sx1 = (dx + 1) * sx_ratio;
            int ix0 = (int)floor(sx0);
            int ix1 = (int)ceil(sx1);
            if (ix1 > sw) ix1 = sw;
            if (ix1 <= ix0) ix1 = ix0 + 1;

            double acc_r = 0, acc_g = 0, acc_b = 0, acc_a = 0, acc_w = 0;

            for (int sy = iy0; sy < iy1; sy++) {
                double wy = fmin((double)(sy + 1), sy1) - fmax((double)sy, sy0);
                if (wy <= 0) wy = 1.0;
                const uint8_t *row = src + ((size_t)sy * (size_t)sw * 4);
                for (int sx = ix0; sx < ix1; sx++) {
                    double wx = fmin((double)(sx + 1), sx1) - fmax((double)sx, sx0);
                    if (wx <= 0) wx = 1.0;
                    double w = wx * wy;
                    const uint8_t *p = row + (size_t)sx * 4;
                    double a = p[3] / 255.0;
                    acc_r += (p[0] * a) * w;
                    acc_g += (p[1] * a) * w;
                    acc_b += (p[2] * a) * w;
                    acc_a += p[3] * w;
                    acc_w += w;
                }
            }

            uint8_t *out_p = dst + ((size_t)dy * (size_t)dw + (size_t)dx) * 4;
            if (acc_w > 0.0) {
                double a_avg = acc_a / acc_w;
                uint8_t a_u8 = (uint8_t)lround(fmin(255.0, fmax(0.0, a_avg)));
                out_p[3] = a_u8;
                if (a_avg > 0.5) {
                    double a_norm = a_avg / 255.0;
                    out_p[0] = (uint8_t)lround(fmin(255.0, fmax(0.0, (acc_r / acc_w) / a_norm)));
                    out_p[1] = (uint8_t)lround(fmin(255.0, fmax(0.0, (acc_g / acc_w) / a_norm)));
                    out_p[2] = (uint8_t)lround(fmin(255.0, fmax(0.0, (acc_b / acc_w) / a_norm)));
                } else {
                    out_p[0] = out_p[1] = out_p[2] = 0;
                }
            } else {
                out_p[0] = out_p[1] = out_p[2] = out_p[3] = 0;
            }
        }
    }
    return dst;
}

typedef struct {
    uint8_t *data;
    size_t size;
    size_t capacity;
    bool oom;
} MemBuf;

static void png_mem_write_cb(png_structp png_ptr, png_bytep data, png_size_t length) {
    MemBuf *mb = (MemBuf *)png_get_io_ptr(png_ptr);
    if (mb->oom) return;
    if (mb->size + length > mb->capacity) {
        size_t new_cap = mb->capacity ? mb->capacity * 2 : 16384;
        while (new_cap < mb->size + length) new_cap *= 2;
        uint8_t *new_data = realloc(mb->data, new_cap);
        if (!new_data) {
            mb->oom = true;
            png_error(png_ptr, "Out of memory");
            return;
        }
        mb->data = new_data;
        mb->capacity = new_cap;
    }
    memcpy(mb->data + mb->size, data, length);
    mb->size += length;
}

static void png_mem_flush_cb(png_structp png_ptr) {
    (void)png_ptr;
}

typedef struct {
    QuantCancelFn cancel_fn;
    void *cancel_data;
} LiqProgressCtx;

static int liq_progress_cb(float progress_percent, void *user_info) {
    (void)progress_percent;
    LiqProgressCtx *ctx = (LiqProgressCtx *)user_info;
    if (ctx && ctx->cancel_fn && ctx->cancel_fn(ctx->cancel_data)) {
        return 0; /* abort */
    }
    return 1;
}

static bool encode_png8_to_memory(
    int width,
    int height,
    const uint8_t *indexed,
    const liq_palette *pal,
    double gamma,
    bool is_srgb,
    const QuantPngChunk *chunks,
    bool strip_metadata,
    bool fast_zlib,
    uint8_t **out_bytes,
    size_t *out_size,
    int *out_bit_depth
) {
    PngErrCtx err_ctx;
    png_structp png_ptr = png_create_write_struct(PNG_LIBPNG_VER_STRING, &err_ctx, png_err_cb, png_silent_warn);
    if (!png_ptr) return false;

    png_infop info_ptr = png_create_info_struct(png_ptr);
    if (!info_ptr) {
        png_destroy_write_struct(&png_ptr, NULL);
        return false;
    }

    MemBuf mb = {0};
    png_bytepp row_ptrs = NULL;

    if (setjmp(err_ctx.jmp)) {
        free(row_ptrs);
        free(mb.data);
        png_destroy_write_struct(&png_ptr, &info_ptr);
        return false;
    }

    png_set_write_fn(png_ptr, &mb, png_mem_write_cb, png_mem_flush_cb);
    png_set_compression_level(png_ptr, fast_zlib ? Z_BEST_SPEED : Z_BEST_COMPRESSION);
    png_set_compression_mem_level(png_ptr, fast_zlib ? 9 : 5);
    png_set_filter(png_ptr, PNG_FILTER_TYPE_BASE, PNG_FILTER_VALUE_NONE);

    if (!strip_metadata) {
        png_set_gAMA(png_ptr, info_ptr, gamma > 0 ? gamma : 0.45455);
        if (is_srgb) {
            png_set_sRGB(png_ptr, info_ptr, 0);
        }
        const QuantPngChunk *c = chunks;
        while (c) {
            png_unknown_chunk pc = {
                .size = c->size,
                .data = c->data,
                .location = c->location,
            };
            memcpy(pc.name, c->name, 5);
            png_set_unknown_chunks(png_ptr, info_ptr, &pc, 1);
            c = c->next;
        }
    } else {
        /* Still preserve minimal sRGB/gAMA tags? pngquant --strip removes optional metadata chunks */
        if (is_srgb) {
            png_set_sRGB(png_ptr, info_ptr, 0);
        }
    }

    int sample_depth = 8;
    if (pal->count <= 2) sample_depth = 1;
    else if (pal->count <= 4) sample_depth = 2;
    else if (pal->count <= 16) sample_depth = 4;

    png_set_IHDR(
        png_ptr, info_ptr,
        (png_uint_32)width, (png_uint_32)height,
        sample_depth, PNG_COLOR_TYPE_PALETTE,
        PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_BASE
    );

    png_color png_pal[256];
    png_byte trans[256];
    unsigned int num_trans = 0;
    for (unsigned int i = 0; i < pal->count; i++) {
        png_pal[i].red = pal->entries[i].r;
        png_pal[i].green = pal->entries[i].g;
        png_pal[i].blue = pal->entries[i].b;
        trans[i] = pal->entries[i].a;
        if (pal->entries[i].a < 255) {
            num_trans = i + 1;
        }
    }
    png_set_PLTE(png_ptr, info_ptr, png_pal, (int)pal->count);
    if (num_trans > 0) {
        png_set_tRNS(png_ptr, info_ptr, trans, (int)num_trans, NULL);
    }

    row_ptrs = malloc((size_t)height * sizeof(png_bytep));
    if (!row_ptrs) longjmp(err_ctx.jmp, 1);
    for (int y = 0; y < height; y++) {
        row_ptrs[y] = (png_bytep)(indexed + (size_t)y * (size_t)width);
    }

    png_write_info(png_ptr, info_ptr);
    png_set_packing(png_ptr);
    png_write_image(png_ptr, row_ptrs);
    png_write_end(png_ptr, NULL);

    free(row_ptrs);
    png_destroy_write_struct(&png_ptr, &info_ptr);

    if (mb.oom) {
        free(mb.data);
        return false;
    }

    *out_bytes = mb.data;
    *out_size = mb.size;
    if (out_bit_depth) *out_bit_depth = sample_depth;
    return true;
}

void quant_compress_image(
    const QuantDecodedImage *src,
    const QuantConfig *cfg,
    bool allow_quality_fallback,
    QuantCancelFn cancel_fn,
    void *cancel_data,
    QuantOutputResult *out
) {
    if (!src || !src->rgba || !cfg || !out) return;
    memset(out, 0, sizeof(*out));

    QuantConfig clean = *cfg;
    quant_config_sanitize(&clean);

    int work_w = src->width;
    int work_h = src->height;
    uint8_t *resized_rgba = NULL;
    const uint8_t *work_rgba = src->rgba;

    if (clean.resize_enabled && (work_w > clean.resize_max_width || work_h > clean.resize_max_height)) {
        double scale_w = (double)clean.resize_max_width / (double)work_w;
        double scale_h = (double)clean.resize_max_height / (double)work_h;
        double scale = scale_w < scale_h ? scale_w : scale_h;
        int dw = (int)lround(work_w * scale);
        int dh = (int)lround(work_h * scale);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        resized_rgba = resize_rgba_premul(src->rgba, work_w, work_h, dw, dh);
        if (!resized_rgba) {
            snprintf(out->error_msg, sizeof(out->error_msg), "Out of memory during resize");
            return;
        }
        work_rgba = resized_rgba;
        work_w = dw;
        work_h = dh;
    }

    liq_attr *attr = liq_attr_create();
    if (!attr) {
        free(resized_rgba);
        snprintf(out->error_msg, sizeof(out->error_msg), "Failed to initialize libimagequant");
        return;
    }

    LiqProgressCtx prog_ctx = { .cancel_fn = cancel_fn, .cancel_data = cancel_data };
    if (cancel_fn) {
        liq_attr_set_progress_callback(attr, liq_progress_cb, &prog_ctx);
    }

    int effective_speed = clean.speed;
    float effective_dither = (float)clean.dithering;
    bool effective_fast_zlib = clean.fast_zlib;
    if (effective_speed >= 10) {
        if (effective_speed == 11) {
            effective_speed = 10;
            effective_dither = 0.0f;
        }
    }

    liq_set_speed(attr, effective_speed);
    liq_set_max_colors(attr, clean.max_colors);
    liq_set_quality(attr, clean.quality_min, clean.quality_max);
    if (clean.posterize > 0) {
        liq_set_min_posterization(attr, clean.posterize);
    }
    if (clean.ie_bug) {
        liq_set_min_opacity(attr, 238);
    }
    if (clean.last_index_transparent) {
        liq_set_last_index_transparent(attr, 1);
    }

    double gamma = src->gamma > 0 ? src->gamma : 0.45455;
    liq_image *liq_img = liq_image_create_rgba(attr, work_rgba, work_w, work_h, gamma);
    if (!liq_img) {
        liq_attr_destroy(attr);
        free(resized_rgba);
        snprintf(out->error_msg, sizeof(out->error_msg), "Failed to create quantization image");
        return;
    }

    liq_result *res = NULL;
    liq_error err = liq_image_quantize(liq_img, attr, &res);

    if (err == LIQ_QUALITY_TOO_LOW) {
        out->quality_too_low = true;
        if (allow_quality_fallback) {
            liq_set_quality(attr, 0, clean.quality_max);
            err = liq_image_quantize(liq_img, attr, &res);
        } else {
            liq_image_destroy(liq_img);
            liq_attr_destroy(attr);
            free(resized_rgba);
            snprintf(out->error_msg, sizeof(out->error_msg),
                     "Achieved quality was below minimum (%d%%)", clean.quality_min);
            return;
        }
    }

    if (err == LIQ_ABORTED) {
        out->aborted = true;
        if (res) liq_result_destroy(res);
        liq_image_destroy(liq_img);
        liq_attr_destroy(attr);
        free(resized_rgba);
        return;
    }

    if (err != LIQ_OK || !res) {
        if (res) liq_result_destroy(res);
        liq_image_destroy(liq_img);
        liq_attr_destroy(attr);
        free(resized_rgba);
        snprintf(out->error_msg, sizeof(out->error_msg), "Quantization failed (error %d)", (int)err);
        return;
    }

    if (cancel_fn) {
        liq_result_set_progress_callback(res, liq_progress_cb, &prog_ctx);
    }

    liq_set_output_gamma(res, 0.45455);
    liq_set_dithering_level(res, effective_dither);

    size_t pixel_count = (size_t)work_w * (size_t)work_h;
    uint8_t *indexed = malloc(pixel_count);
    if (!indexed) {
        liq_result_destroy(res);
        liq_image_destroy(liq_img);
        liq_attr_destroy(attr);
        free(resized_rgba);
        snprintf(out->error_msg, sizeof(out->error_msg), "Out of memory allocating indexed buffer");
        return;
    }

    err = liq_write_remapped_image(res, liq_img, indexed, pixel_count);
    if (err == LIQ_ABORTED) {
        out->aborted = true;
        free(indexed);
        liq_result_destroy(res);
        liq_image_destroy(liq_img);
        liq_attr_destroy(attr);
        free(resized_rgba);
        return;
    }
    if (err != LIQ_OK) {
        free(indexed);
        liq_result_destroy(res);
        liq_image_destroy(liq_img);
        liq_attr_destroy(attr);
        free(resized_rgba);
        snprintf(out->error_msg, sizeof(out->error_msg), "Remapping failed (error %d)", (int)err);
        return;
    }

    const liq_palette *pal = liq_get_palette(res);
    int q_score = liq_get_quantization_quality(res);
    double mse = liq_get_quantization_error(res);

    /* Reconstruct preview RGBA directly from palette + indexed buffer */
    uint8_t *rgba_preview = malloc(pixel_count * 4);
    if (rgba_preview) {
        for (size_t i = 0; i < pixel_count; i++) {
            uint8_t idx = indexed[i];
            if (idx >= pal->count) idx = 0;
            liq_color c = pal->entries[idx];
            rgba_preview[i * 4 + 0] = c.r;
            rgba_preview[i * 4 + 1] = c.g;
            rgba_preview[i * 4 + 2] = c.b;
            rgba_preview[i * 4 + 3] = c.a;
        }
    }

    uint8_t *png_bytes = NULL;
    size_t png_size = 0;
    int bit_depth = 8;
    bool enc_ok = encode_png8_to_memory(
        work_w, work_h, indexed, pal,
        0.45455, src->is_srgb, src->chunks,
        clean.strip_metadata, effective_fast_zlib,
        &png_bytes, &png_size, &bit_depth
    );

    out->palette_colors = (int)pal->count;
    out->quality_score = q_score;
    out->mse = mse;
    out->width = work_w;
    out->height = work_h;
    out->bit_depth = bit_depth;
    out->rgba_preview = rgba_preview;

    free(indexed);
    liq_result_destroy(res);
    liq_image_destroy(liq_img);
    liq_attr_destroy(attr);
    free(resized_rgba);

    if (!enc_ok) {
        free(out->rgba_preview);
        out->rgba_preview = NULL;
        snprintf(out->error_msg, sizeof(out->error_msg), "PNG8 encoding failed");
        return;
    }

    out->png_bytes = png_bytes;
    out->png_size = png_size;
    if (clean.skip_if_larger && src->file_size > 0 && png_size >= src->file_size) {
        out->skipped_larger = true;
    }
    out->ok = true;
}

char *quant_build_output_path(const char *input_path, const QuantConfig *cfg) {
    if (!input_path || !cfg) return NULL;

    if (cfg->output_mode == OUTPUT_MODE_OVERWRITE) {
        /* If input was e.g. photo.jpg, replace extension with .png */
        const char *slash = strrchr(input_path, '/');
        const char *dot = strrchr(input_path, '.');
        if (dot && (!slash || dot > slash)) {
            if (g_ascii_strcasecmp(dot, ".png") == 0) {
                return g_strdup(input_path);
            }
            char *stem = g_strndup(input_path, (gsize)(dot - input_path));
            char *res = g_strdup_printf("%s.png", stem);
            g_free(stem);
            return res;
        }
        return g_strdup_printf("%s.png", input_path);
    }

    if (cfg->output_mode == OUTPUT_MODE_FOLDER && cfg->output_folder[0] != '\0') {
        char *base = g_path_get_basename(input_path);
        const char *dot = strrchr(base, '.');
        char *stem = dot ? g_strndup(base, (gsize)(dot - base)) : g_strdup(base);
        char *res = g_build_filename(cfg->output_folder, stem, NULL);
        char *final_path = g_strdup_printf("%s.png", res);
        g_free(base);
        g_free(stem);
        g_free(res);
        return final_path;
    }

    /* OUTPUT_MODE_SUFFIX */
    const char *suffix = cfg->output_suffix[0] ? cfg->output_suffix : "-fs8.png";
    const char *slash = strrchr(input_path, '/');
    const char *dot = strrchr(input_path, '.');
    if (dot && (!slash || dot > slash)) {
        char *stem = g_strndup(input_path, (gsize)(dot - input_path));
        char *res = g_strdup_printf("%s%s", stem, suffix);
        g_free(stem);
        return res;
    }
    return g_strdup_printf("%s%s", input_path, suffix);
}

bool quant_write_file_atomic(
    const char *dest_path,
    const uint8_t *data,
    size_t len,
    bool overwrite,
    char **err_msg
) {
    if (!dest_path || !data) return false;

    if (!overwrite && g_file_test(dest_path, G_FILE_TEST_EXISTS)) {
        if (err_msg) *err_msg = g_strdup("Destination exists (enable Overwrite to replace)");
        return false;
    }

    char *dir = g_path_get_dirname(dest_path);
    if (g_mkdir_with_parents(dir, 0755) != 0) {
        if (err_msg) *err_msg = g_strdup_printf("Cannot create directory %s", dir);
        g_free(dir);
        return false;
    }
    g_free(dir);

    char *tmp_path = g_strdup_printf("%s.tmp.%d", dest_path, (int)getpid());
    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) {
        if (err_msg) *err_msg = g_strdup_printf("Cannot open %s for writing: %s", dest_path, g_strerror(errno));
        g_free(tmp_path);
        return false;
    }

    size_t written = fwrite(data, 1, len, fp);
    int close_rc = fclose(fp);
    if (written != len || close_rc != 0) {
        g_unlink(tmp_path);
        g_free(tmp_path);
        if (err_msg) *err_msg = g_strdup("Failed writing output file");
        return false;
    }

    if (g_rename(tmp_path, dest_path) != 0) {
        g_unlink(tmp_path);
        g_free(tmp_path);
        if (err_msg) *err_msg = g_strdup_printf("Failed moving file to %s: %s", dest_path, g_strerror(errno));
        return false;
    }

    g_free(tmp_path);
    return true;
}

void quant_format_bytes(size_t bytes, char *buf, size_t buf_sz) {
    if (!buf || buf_sz == 0) return;
    if (bytes < 1024) {
        snprintf(buf, buf_sz, "%zu B", bytes);
    } else if (bytes < 1024 * 1024) {
        snprintf(buf, buf_sz, "%.1f KB", (double)bytes / 1024.0);
    } else {
        snprintf(buf, buf_sz, "%.2f MB", (double)bytes / (1024.0 * 1024.0));
    }
}
