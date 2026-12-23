/* Native C unit test for thin kova-ui DisplayList canvas backend & PNG output. */
#include "kova/pal/kova_desktop_host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

int main(void) {
    const uint32_t w = 480;
    const uint32_t h = 260;
    kova_desktop_canvas_t* canvas = kova_desktop_canvas_create(w, h, 2.0f);
    CHECK(canvas != NULL);
    CHECK(kova_desktop_canvas_width(canvas) == w);
    CHECK(kova_desktop_canvas_height(canvas) == h);

    kova_desktop_canvas_begin_frame(canvas, 0x0d1017ffu);
    kova_desktop_canvas_push_clip_rounded(canvas, 0.0f, 0.0f, 240.0f, 130.0f, 6.0f);
    kova_desktop_canvas_push_transform(canvas, 4.0f, 4.0f, 1.0f, 1.0f);
    kova_desktop_canvas_fill_rounded_rect(canvas, 8.0f, 8.0f, 180.0f, 64.0f, 8.0f, 0x161b26ffu);
    kova_desktop_canvas_stroke_rounded_rect(canvas, 8.0f, 8.0f, 180.0f, 64.0f, 8.0f, 1.5f, 0x38bdf8ffu);
    kova_desktop_canvas_push_opacity(canvas, 0.9f);
    const char* sample = "Kova UI DisplayList";
    float tw = kova_desktop_canvas_measure_text(canvas, 13.0f, (const uint8_t*)sample, strlen(sample));
    CHECK(tw > 40.0f && tw < 300.0f);
    kova_desktop_canvas_draw_text(canvas, 18.0f, 38.0f, 13.0f, 0x34d399ffu,
                                  (const uint8_t*)sample, strlen(sample));
    kova_desktop_canvas_pop_opacity(canvas);
    kova_desktop_canvas_pop_transform(canvas);
    kova_desktop_canvas_pop_clip(canvas);

    const uint8_t* rgba = kova_desktop_canvas_rgba_ptr(canvas);
    CHECK(rgba != NULL);

    size_t non_bg_pixels = 0;
    size_t colored_pixels = 0;
    for (size_t i = 0; i < (size_t)w * (size_t)h; ++i) {
        uint8_t r = rgba[i * 4 + 0];
        uint8_t g = rgba[i * 4 + 1];
        uint8_t b = rgba[i * 4 + 2];
        if (r != 0x0d || g != 0x10 || b != 0x17) non_bg_pixels++;
        if (g > 150 && b > 100) colored_pixels++;
    }
    CHECK(non_bg_pixels > 4000);
    CHECK(colored_pixels > 100);

    uint8_t cwd_buf[512];
    size_t cwd_len = kova_desktop_get_cwd(cwd_buf, sizeof(cwd_buf));
    CHECK(cwd_len > 0);

    const char* out_path = "desktop_pal_unit_test.png";
    bool saved = kova_desktop_canvas_save_png(canvas, (const uint8_t*)out_path, strlen(out_path));
    CHECK(saved);

    FILE* fp = fopen(out_path, "rb");
    CHECK(fp != NULL);
    uint8_t sig[8] = {0};
    CHECK(fread(sig, 1, 8, fp) == 8);
    CHECK(sig[0] == 137 && sig[1] == 80 && sig[2] == 78 && sig[3] == 71);
    CHECK(fseek(fp, 0, SEEK_END) == 0);
    long sz = ftell(fp);
    CHECK(sz > 300);
    fclose(fp);
    remove(out_path);

#if defined(__APPLE__)
    CHECK(kova_desktop_window_supported());
#endif

    kova_desktop_canvas_destroy(canvas);
    printf("desktop_host_pal_test PASS (non_bg=%zu colored=%zu tw=%.1f png_bytes=%ld)\n",
           non_bg_pixels, colored_pixels, tw, sz);
    return 0;
}
