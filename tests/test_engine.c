#include "../src/config.h"
#include "../src/quant_engine.h"

#include <assert.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <math.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool write_test_rgba_png(const char *path, int w, int h, bool rich_texture) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;

    png_structp png_ptr = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info_ptr = png_create_info_struct(png_ptr);
    if (!png_ptr || !info_ptr) {
        fclose(fp);
        return false;
    }
    if (setjmp(png_jmpbuf(png_ptr))) {
        png_destroy_write_struct(&png_ptr, &info_ptr);
        fclose(fp);
        return false;
    }

    png_init_io(png_ptr, fp);
    png_set_IHDR(png_ptr, info_ptr, (png_uint_32)w, (png_uint_32)h, 8,
                 PNG_COLOR_TYPE_RGB_ALPHA, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png_ptr, info_ptr);

    uint8_t *row = malloc((size_t)w * 4);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (rich_texture) {
                /* Realistic illustration / UI screenshot: regional palettes, smooth sky/card gradients, crisp icons */
                if (y < h / 2) {
                    /* Warm sunset sky gradient with subtle dithering-friendly band */
                    double t = (double)y / (double)(h / 2);
                    row[x * 4 + 0] = (uint8_t)(235 - t * 65);
                    row[x * 4 + 1] = (uint8_t)(120 + t * 70 + 12.0 * sin(x * 0.03));
                    row[x * 4 + 2] = (uint8_t)(85 + t * 90);
                    row[x * 4 + 3] = 255;
                } else {
                    /* Slate card with rounded badge & subtle texture */
                    double cx = w * 0.5, cy = h * 0.72;
                    double d = hypot(x - cx, y - cy);
                    if (d < 44.0) {
                        row[x * 4 + 0] = (uint8_t)(60 + (x % 32));
                        row[x * 4 + 1] = (uint8_t)(165 + (y % 24));
                        row[x * 4 + 2] = 240;
                        row[x * 4 + 3] = 255;
                    } else if (d < 54.0) {
                        row[x * 4 + 0] = 20;
                        row[x * 4 + 1] = 25;
                        row[x * 4 + 2] = 35;
                        row[x * 4 + 3] = (uint8_t)((54.0 - d) * 20.0);
                    } else {
                        int tex = ((x * 7 + y * 13) & 7) - 3;
                        row[x * 4 + 0] = (uint8_t)(34 + tex + (x * 16) / w);
                        row[x * 4 + 1] = (uint8_t)(40 + tex + (y * 16) / h);
                        row[x * 4 + 2] = (uint8_t)(52 + tex);
                        row[x * 4 + 3] = (uint8_t)(x < w / 8 ? 200 : 255);
                    }
                }
            } else {
                /* Flat/linear image that already compresses smaller with 32-bit Paeth filter */
                row[x * 4 + 0] = (uint8_t)((x * 255) / (w > 1 ? w - 1 : 1));
                row[x * 4 + 1] = (uint8_t)((y * 255) / (h > 1 ? h - 1 : 1));
                row[x * 4 + 2] = 180;
                row[x * 4 + 3] = 255;
            }
        }
        png_write_row(png_ptr, row);
    }
    free(row);

    png_write_end(png_ptr, NULL);
    png_destroy_write_struct(&png_ptr, &info_ptr);
    fclose(fp);
    return true;
}

static void test_config_defaults_and_persistence(const char *tmp_dir) {
    QuantConfig cfg;
    quant_config_init_factory(&cfg);
    assert(cfg.quality_min == 50);
    assert(cfg.quality_max == 85);
    assert(cfg.max_colors == 256);
    assert(cfg.speed == 3);
    assert(cfg.dithering == 1.0);
    assert(quant_config_matching_preset(&cfg) == 0);

    cfg.quality_min = 95;
    cfg.quality_max = 70; /* should clamp max up to 95 */
    cfg.max_colors = 999; /* should clamp to 256 */
    cfg.speed = 0;        /* should clamp to 1 */
    quant_config_sanitize(&cfg);
    assert(cfg.quality_min == 95 && cfg.quality_max == 95);
    assert(cfg.max_colors == 256);
    assert(cfg.speed == 1);

    char *ini_path = g_build_filename(tmp_dir, "test_defaults.ini", NULL);
    cfg.quality_min = 55;
    cfg.quality_max = 80;
    cfg.max_colors = 128;
    cfg.dithering = 0.75;
    cfg.resize_enabled = true;
    cfg.resize_max_width = 800;
    cfg.resize_max_height = 600;
    assert(quant_config_save_to_file(&cfg, ini_path));

    QuantConfig loaded;
    assert(quant_config_load_from_file(&loaded, ini_path));
    assert(quant_config_equal(&cfg, &loaded));
    g_free(ini_path);
}

static void test_recent_paths_and_formatting(const char *tmp_dir) {
    const char *home = g_get_home_dir();
    char *tilde_in = g_strdup("~/images/compress/");
    char *expanded = quant_path_expand(tilde_in);
    char *expected = g_build_filename(home, "images", "compress", NULL);
    assert(strcmp(expanded, expected) == 0);

    char *disp = quant_path_display(expanded);
    assert(strcmp(disp, "~/images/compress") == 0);
    g_free(tilde_in);
    g_free(expanded);
    g_free(expected);
    g_free(disp);

    char *recent_ini = g_build_filename(tmp_dir, "recent_paths.ini", NULL);
    for (int i = 0; i < 12; i++) {
        char *p = g_strdup_printf("/tmp/export_dir_%02d/", i);
        assert(quant_recent_paths_add_to_file(p, recent_ini));
        g_free(p);
    }

    GPtrArray *recents = quant_recent_paths_load_from_file(recent_ini);
    assert(recents->len == QUANT_MAX_RECENT_PATHS);
    assert(strcmp((const char *)g_ptr_array_index(recents, 0), "/tmp/export_dir_11") == 0);
    assert(strcmp((const char *)g_ptr_array_index(recents, 9), "/tmp/export_dir_02") == 0);
    g_ptr_array_unref(recents);

    /* Re-adding an existing path moves it to index 0 without duplicating */
    assert(quant_recent_paths_add_to_file("/tmp/export_dir_05", recent_ini));
    recents = quant_recent_paths_load_from_file(recent_ini);
    assert(recents->len == QUANT_MAX_RECENT_PATHS);
    assert(strcmp((const char *)g_ptr_array_index(recents, 0), "/tmp/export_dir_05") == 0);
    assert(strcmp((const char *)g_ptr_array_index(recents, 1), "/tmp/export_dir_11") == 0);
    g_ptr_array_unref(recents);
    g_free(recent_ini);
}

static void test_decode_quantize_resize_and_write(const char *tmp_dir) {
    char *in_png = g_build_filename(tmp_dir, "rich.png", NULL);
    assert(write_test_rgba_png(in_png, 320, 240, true));

    QuantDecodedImage dec = {0};
    char *err = NULL;
    assert(quant_decode_file(in_png, &dec, &err));
    assert(err == NULL);
    assert(dec.width == 320 && dec.height == 240);
    assert(dec.has_alpha == true);
    assert(dec.file_size > 0);

    QuantConfig cfg;
    quant_config_init_factory(&cfg);

    QuantOutputResult res = {0};
    quant_compress_image(&dec, &cfg, false, NULL, NULL, &res);
    printf("Compressed %zu B -> %zu B (Q=%d, MSE=%.3f, %d colors, %d-bit, q_low=%d)\n",
           dec.file_size, res.png_size, res.quality_score, res.mse, res.palette_colors, res.bit_depth, res.quality_too_low);
    assert(res.ok == true);
    assert(res.width == 320 && res.height == 240);
    assert(res.palette_colors >= 2 && res.palette_colors <= 256);
    assert(res.png_size > 0);
    assert(res.png_size < dec.file_size);
    assert(res.skipped_larger == false);
    assert(res.rgba_preview != NULL);

    /* Write output and re-decode to verify valid PNG8 */
    char *out_png = quant_build_output_path(in_png, &cfg);
    assert(g_str_has_suffix(out_png, "-fs8.png"));
    assert(quant_write_file_atomic(out_png, res.png_bytes, res.png_size, true, &err));
    assert(err == NULL);

    QuantDecodedImage redec = {0};
    assert(quant_decode_file(out_png, &redec, &err));
    assert(redec.width == 320 && redec.height == 240);
    quant_decoded_image_free(&redec);
    g_free(out_png);
    quant_output_result_free(&res);

    /* Test quality_too_low strict vs fallback */
    cfg.quality_min = 99;
    cfg.quality_max = 100;
    cfg.max_colors = 16;
    quant_compress_image(&dec, &cfg, false, NULL, NULL, &res);
    assert(res.ok == false);
    assert(res.quality_too_low == true);
    quant_output_result_free(&res);

    quant_compress_image(&dec, &cfg, true, NULL, NULL, &res);
    assert(res.ok == true);
    assert(res.quality_too_low == true);
    assert(res.rgba_preview != NULL);
    quant_output_result_free(&res);

    /* Test resize downscaling */
    quant_config_init_factory(&cfg);
    cfg.resize_enabled = true;
    cfg.resize_max_width = 160;
    cfg.resize_max_height = 160;
    quant_compress_image(&dec, &cfg, false, NULL, NULL, &res);
    assert(res.ok == true);
    assert(res.width == 160 && res.height == 120);
    quant_output_result_free(&res);

    /* Test output path builders */
    cfg.output_mode = OUTPUT_MODE_FOLDER;
    snprintf(cfg.output_folder, sizeof(cfg.output_folder), "%s", tmp_dir);
    char *folder_out = quant_build_output_path(in_png, &cfg);
    assert(g_str_has_suffix(folder_out, "/rich.png"));
    g_free(folder_out);

    cfg.output_mode = OUTPUT_MODE_OVERWRITE;
    char *ow_out = quant_build_output_path(in_png, &cfg);
    assert(strcmp(ow_out, in_png) == 0);
    g_free(ow_out);

    /* Test skip_if_larger on a tiny linear gradient */
    char *lin_png = g_build_filename(tmp_dir, "linear.png", NULL);
    assert(write_test_rgba_png(lin_png, 320, 240, false));
    QuantDecodedImage dec_lin = {0};
    assert(quant_decode_file(lin_png, &dec_lin, &err));
    quant_config_init_factory(&cfg);
    cfg.skip_if_larger = true;
    quant_compress_image(&dec_lin, &cfg, false, NULL, NULL, &res);
    assert(res.ok == true);
    assert(res.skipped_larger == true);
    quant_output_result_free(&res);
    quant_decoded_image_free(&dec_lin);
    g_free(lin_png);

    quant_decoded_image_free(&dec);
    g_free(in_png);
}

int main(void) {
    char *tmp_dir = g_dir_make_tmp("pixelsteam_studio_test_XXXXXX", NULL);
    assert(tmp_dir != NULL);

    test_config_defaults_and_persistence(tmp_dir);
    test_recent_paths_and_formatting(tmp_dir);
    test_decode_quantize_resize_and_write(tmp_dir);

    /* Cleanup temp directory */
    GDir *d = g_dir_open(tmp_dir, 0, NULL);
    if (d) {
        const char *name;
        while ((name = g_dir_read_name(d)) != NULL) {
            char *p = g_build_filename(tmp_dir, name, NULL);
            g_unlink(p);
            g_free(p);
        }
        g_dir_close(d);
    }
    g_rmdir(tmp_dir);
    g_free(tmp_dir);

    printf("All PixelSteam Studio engine tests passed!\n");
    return 0;
}
