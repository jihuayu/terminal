#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Ultra-thin Layer 4 Window & OS Event Shell (ZERO drawing / ZERO font rasterization).
 * All UI & MonoGrid rendering is delegated 100% to kova-pl/ui's `render_pal` & `text_pal`
 * (`kova_pal_draw_mono_grid_rgba_scroll`, `kova_pal_render_tape_replay_rgba`,
 *  `kova_pal_measure_canvas_text`, `kova_pal_shape_paragraph`). */

typedef struct kova_win_shell kova_win_shell_t;

enum {
    KOVA_WIN_EV_NONE = 0,
    KOVA_WIN_EV_KEYDOWN = 1,
    KOVA_WIN_EV_TEXT = 2,
    KOVA_WIN_EV_IME_PREEDIT = 3,
    KOVA_WIN_EV_WHEEL = 4,
    KOVA_WIN_EV_RESIZE = 5,
    KOVA_WIN_EV_CLOSE = 6,
    KOVA_WIN_EV_FOCUS = 7,
    KOVA_WIN_EV_MOUSE_DOWN = 8,
    KOVA_WIN_EV_MOUSE_MOVE = 9,
    KOVA_WIN_EV_MOUSE_UP = 10,
};

enum {
    KOVA_WIN_MOD_SHIFT = 1u << 0,
    KOVA_WIN_MOD_CTRL  = 1u << 1,
    KOVA_WIN_MOD_ALT   = 1u << 2,
    KOVA_WIN_MOD_SUPER = 1u << 3,
};

enum {
    KOVA_WIN_VKEY_ENTER     = 0x110000u,
    KOVA_WIN_VKEY_TAB       = 0x110001u,
    KOVA_WIN_VKEY_ESC       = 0x110002u,
    KOVA_WIN_VKEY_BACKSPACE = 0x110003u,
    KOVA_WIN_VKEY_DELETE    = 0x110004u,
    KOVA_WIN_VKEY_HOME      = 0x110006u,
    KOVA_WIN_VKEY_END       = 0x110007u,
    KOVA_WIN_VKEY_PAGE_UP   = 0x110008u,
    KOVA_WIN_VKEY_PAGE_DOWN = 0x110009u,
    KOVA_WIN_VKEY_LEFT      = 0x11000au,
    KOVA_WIN_VKEY_RIGHT     = 0x11000bu,
    KOVA_WIN_VKEY_UP        = 0x11000cu,
    KOVA_WIN_VKEY_DOWN      = 0x11000du,
};

typedef struct kova_win_event_c {
    uint32_t kind;
    uint32_t key_code;
    uint32_t mods;
    int32_t delta_x;
    int32_t delta_y;
    uint32_t width_px;
    uint32_t height_px;
    float scale;
    uint32_t utf8_len;
    uint32_t preedit_cursor;
    uint8_t utf8_bytes[96];
    float mouse_x;
    float mouse_y;
    uint32_t mouse_button;
    uint32_t click_count;
} kova_win_event_c_t;

typedef struct kova_win_chrome_state_c {
    float logical_w;
    float logical_h;
    float titlebar_h;
    float drawer_w;
    bool is_dark;
    bool drawer_open;
    bool palette_open;
    int32_t palette_idx;
    uint32_t mode_tone; /* 0 = ok/idle, 1 = warn/live/tui, 2 = err/secret */
    const uint8_t* tab_utf8;
    size_t tab_len;
    const uint8_t* badge_utf8;
    size_t badge_len;
    const uint8_t* palette_query_utf8;
    size_t palette_query_len;
    const uint8_t* drawer_body_utf8;
    size_t drawer_body_len;
} kova_win_chrome_state_c_t;

bool kova_win_supported(void);
kova_win_shell_t* kova_win_create(const uint8_t* title_utf8, size_t title_len,
                                  uint32_t width_px, uint32_t height_px);
void kova_win_destroy(kova_win_shell_t* win);
void kova_win_set_title(kova_win_shell_t* win, const uint8_t* title_utf8, size_t title_len);
void kova_win_sync_ui_tree(kova_win_shell_t* win, const kova_win_chrome_state_c_t* state);
bool kova_win_wait_events(kova_win_shell_t* win, uint32_t timeout_ms);
bool kova_win_poll_event(kova_win_shell_t* win, kova_win_event_c_t* out_ev);
bool kova_win_poll_resize(kova_win_shell_t* win, uint32_t* out_w_px, uint32_t* out_h_px, float* out_scale);

/* Presents an RGBA8 framebuffer (rendered by kova-ui render_pal) via MacOsNativeHost GpuMount/IOSurface. */
bool kova_win_present_rgba(kova_win_shell_t* win, const uint8_t* rgba, uint32_t width_px, uint32_t height_px);
bool kova_win_present_rgba_dirty(kova_win_shell_t* win, const uint8_t* rgba, uint32_t width_px,
                                 uint32_t height_px, uint32_t dirty_y0_px, uint32_t dirty_y1_px);
bool kova_win_present_subrect_dirty(kova_win_shell_t* win, const uint8_t* fb_rgba, uint32_t fb_w_px,
                                    uint32_t fb_h_px, uint32_t src_x_px, uint32_t src_y_px,
                                    uint32_t rect_w_px, uint32_t rect_h_px,
                                    uint32_t dirty_y0_px, uint32_t dirty_y1_px);
void kova_win_rgba_to_bgra_rows(const uint8_t* src_rgba, size_t src_stride, uint8_t* dst_bgra,
                                size_t dst_stride, uint32_t width_px, uint32_t rows);
bool kova_win_uses_kova_ui_host(void);
uint32_t kova_win_host_scene_node_count(const kova_win_shell_t* win);
void kova_win_set_ime_caret_rect(kova_win_shell_t* win, float x, float y, float w, float h);

/* PNG snapshot helper (ImageIO on macOS, libpng on Linux) for reports/visual tests. */
bool kova_win_save_png_rgba(const uint8_t* rgba, uint32_t width_px, uint32_t height_px,
                            const uint8_t* path_utf8, size_t path_len);

/* Minimal OS helpers */
uint64_t kova_win_monotonic_ms(void);
uint64_t kova_win_monotonic_ns(void);
void kova_win_sleep_ms(uint32_t ms);
size_t kova_win_get_cwd(uint8_t* out_buf, size_t cap);
size_t kova_win_get_git_branch(const uint8_t* cwd_utf8, size_t cwd_len, uint8_t* out_buf, size_t cap);
void kova_win_clipboard_copy(const uint8_t* utf8, size_t len);
size_t kova_win_clipboard_paste(uint8_t* out_buf, size_t cap);
size_t kova_win_find_shell_integration_dir(uint8_t* out_buf, size_t cap);

#ifdef __cplusplus
}
#endif
