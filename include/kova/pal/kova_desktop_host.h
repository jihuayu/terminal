#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct kova_desktop_canvas kova_desktop_canvas_t;
typedef struct kova_desktop_window kova_desktop_window_t;

typedef enum {
    KOVA_DESKTOP_EV_NONE = 0,
    KOVA_DESKTOP_EV_KEYDOWN = 1,
    KOVA_DESKTOP_EV_TEXT = 2,
    KOVA_DESKTOP_EV_WHEEL = 3,
    KOVA_DESKTOP_EV_RESIZE = 4,
    KOVA_DESKTOP_EV_CLOSE = 5,
    KOVA_DESKTOP_EV_FOCUS = 6,
} kova_desktop_event_kind_t;

enum {
    KOVA_DESKTOP_MOD_SHIFT = 1u << 0,
    KOVA_DESKTOP_MOD_CTRL  = 1u << 1,
    KOVA_DESKTOP_MOD_ALT   = 1u << 2,
    KOVA_DESKTOP_MOD_SUPER = 1u << 3,
};

typedef struct {
    uint32_t kind;
    uint32_t key_code;
    uint32_t mods;
    int32_t  delta_x;
    int32_t  delta_y;
    uint32_t width_px;
    uint32_t height_px;
    float    scale;
    uint32_t utf8_len;
    uint8_t  utf8_bytes[64];
} kova_desktop_event_t;

/* --------------------------------------------------------------------------
 * Native 2D DisplayList Canvas Rasterizer (CoreGraphics/CoreText on macOS,
 * deterministic software RGBA8 rasterizer on non-Apple).
 * -------------------------------------------------------------------------- */
kova_desktop_canvas_t* kova_desktop_canvas_create(uint32_t width_px, uint32_t height_px, float scale);
void kova_desktop_canvas_destroy(kova_desktop_canvas_t* canvas);
bool kova_desktop_canvas_resize(kova_desktop_canvas_t* canvas, uint32_t width_px, uint32_t height_px, float scale);
void kova_desktop_canvas_begin_frame(kova_desktop_canvas_t* canvas, uint32_t bg_rgba);
void kova_desktop_canvas_push_clip(kova_desktop_canvas_t* canvas, float x, float y, float w, float h);
void kova_desktop_canvas_pop_clip(kova_desktop_canvas_t* canvas);
void kova_desktop_canvas_fill_rect(kova_desktop_canvas_t* canvas, float x, float y, float w, float h, uint32_t rgba);
void kova_desktop_canvas_stroke_rect(kova_desktop_canvas_t* canvas, float x, float y, float w, float h, float stroke_w, uint32_t rgba);
void kova_desktop_canvas_draw_text(kova_desktop_canvas_t* canvas, float x, float y, float font_size, uint32_t rgba, const uint8_t* utf8, size_t len);
const uint8_t* kova_desktop_canvas_rgba_ptr(const kova_desktop_canvas_t* canvas);
uint32_t kova_desktop_canvas_width(const kova_desktop_canvas_t* canvas);
uint32_t kova_desktop_canvas_height(const kova_desktop_canvas_t* canvas);
bool kova_desktop_canvas_save_png(const kova_desktop_canvas_t* canvas, const uint8_t* path_utf8, size_t path_len);

/* --------------------------------------------------------------------------
 * Native macOS Cocoa Desktop Window Host (returns NULL/false on headless OS).
 * -------------------------------------------------------------------------- */
bool kova_desktop_window_supported(void);
kova_desktop_window_t* kova_desktop_window_create(const uint8_t* title_utf8, size_t title_len, uint32_t width_px, uint32_t height_px);
void kova_desktop_window_destroy(kova_desktop_window_t* win);
void kova_desktop_window_set_title(kova_desktop_window_t* win, const uint8_t* title_utf8, size_t title_len);
bool kova_desktop_window_wait_events(kova_desktop_window_t* win, uint32_t timeout_ms);
bool kova_desktop_window_poll_event(kova_desktop_window_t* win, kova_desktop_event_t* out_ev);
bool kova_desktop_window_poll_resize(kova_desktop_window_t* win, uint32_t* out_w, uint32_t* out_h, float* out_scale);
bool kova_desktop_window_present_rgba(kova_desktop_window_t* win, const uint8_t* rgba, uint32_t width_px, uint32_t height_px);
void kova_desktop_window_set_ime_caret_rect(kova_desktop_window_t* win, float x, float y, float w, float h);
bool kova_desktop_window_capture_png(kova_desktop_window_t* win, const uint8_t* path_utf8, size_t path_len);

/* --------------------------------------------------------------------------
 * Monotonic clock, sleep, and live shell PTY launcher helpers.
 * -------------------------------------------------------------------------- */
uint64_t kova_desktop_monotonic_ms(void);
void kova_desktop_sleep_ms(uint32_t ms);
void* kova_desktop_spawn_shell_pty(const uint8_t* shell_utf8, size_t shell_len,
                                   const uint8_t* cmd_utf8, size_t cmd_len,
                                   uint16_t cols, uint16_t rows);

#ifdef __cplusplus
}
#endif
