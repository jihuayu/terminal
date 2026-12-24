/*
 * Headless / Non-macOS Window Shell Stub for Layer 4 (`kova_window_shell.h`).
 * All rendering on Linux/Windows still executes natively via `deps/kova-ui/src/pal/`
 * (`render_pal_cairo.cpp` + `text_pal_pango.cpp` or `render_pal_d2d.cpp` + `text_pal_dwrite.cpp`).
 */

#include "kova/pal/kova_window_shell.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <errno.h>
#include <png.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#else
#include <windows.h>
#endif

bool kova_win_supported(void) { return false; }
kova_win_shell_t* kova_win_create(const uint8_t* t, size_t tl, uint32_t w, uint32_t h) {
    (void)t; (void)tl; (void)w; (void)h; return NULL;
}
void kova_win_destroy(kova_win_shell_t* win) { (void)win; }
void kova_win_set_title(kova_win_shell_t* win, const uint8_t* t, size_t tl) { (void)win; (void)t; (void)tl; }
void kova_win_sync_ui_tree(kova_win_shell_t* win, const kova_win_chrome_state_c_t* st) { (void)win; (void)st; }
bool kova_win_wait_events(kova_win_shell_t* win, uint32_t ms) { (void)win; (void)ms; return false; }
bool kova_win_poll_event(kova_win_shell_t* win, kova_win_event_c_t* ev) { (void)win; (void)ev; return false; }
bool kova_win_poll_resize(kova_win_shell_t* win, uint32_t* w, uint32_t* h, float* s) {
    (void)win; (void)w; (void)h; (void)s; return false;
}
bool kova_win_present_rgba(kova_win_shell_t* win, const uint8_t* rgba, uint32_t w, uint32_t h) {
    (void)win; (void)rgba; (void)w; (void)h; return false;
}
bool kova_win_present_rgba_dirty(kova_win_shell_t* win, const uint8_t* rgba, uint32_t w,
                                 uint32_t h, uint32_t y0, uint32_t y1) {
    (void)win; (void)rgba; (void)w; (void)h; (void)y0; (void)y1; return false;
}
bool kova_win_present_subrect_dirty(kova_win_shell_t* win, const uint8_t* rgba, uint32_t fw, uint32_t fh,
                                    uint32_t sx, uint32_t sy, uint32_t rw, uint32_t rh, uint32_t y0, uint32_t y1) {
    (void)win; (void)rgba; (void)fw; (void)fh; (void)sx; (void)sy; (void)rw; (void)rh; (void)y0; (void)y1; return false;
}
void kova_win_rgba_to_bgra_rows(const uint8_t* src_rgba, size_t src_stride, uint8_t* dst_bgra,
                                size_t dst_stride, uint32_t width_px, uint32_t rows) {
    if (!src_rgba || !dst_bgra || width_px == 0 || rows == 0) return;
    if (width_px > UINT32_MAX / 4u) return;
    size_t min_stride = (size_t)width_px * 4u;
    if (src_stride < min_stride || dst_stride < min_stride) return;
    for (uint32_t y = 0; y < rows; ++y) {
        const uint8_t* sr = src_rgba + (size_t)y * src_stride;
        uint8_t* dr = dst_bgra + (size_t)y * dst_stride;
        for (uint32_t x = 0; x < width_px; ++x) {
            size_t off = (size_t)x * 4u;
            uint8_t r = sr[off + 0];
            uint8_t g = sr[off + 1];
            uint8_t b = sr[off + 2];
            uint8_t a = sr[off + 3];
            dr[off + 0] = b;
            dr[off + 1] = g;
            dr[off + 2] = r;
            dr[off + 3] = a;
        }
    }
}
bool kova_win_uses_kova_ui_host(void) { return false; }
uint32_t kova_win_host_scene_node_count(const kova_win_shell_t* win) { (void)win; return 0u; }
void kova_win_set_ime_caret_rect(kova_win_shell_t* win, float x, float y, float w, float h) {
    (void)win; (void)x; (void)y; (void)w; (void)h;
}

#if !defined(_WIN32)
static void ensure_parent_dirs(const char* path) {
    char buf[PATH_MAX];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(buf)) return;
    memcpy(buf, path, n + 1);
    for (char* p = buf + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(buf, 0755);
            *p = '/';
        }
    }
}
#endif

bool kova_win_save_png_rgba(const uint8_t* rgba, uint32_t width_px, uint32_t height_px,
                            const uint8_t* path_utf8, size_t path_len) {
#if !defined(_WIN32)
    if (!rgba || width_px == 0 || height_px == 0 || !path_utf8 || path_len == 0 || path_len >= PATH_MAX) {
        return false;
    }
    char path[PATH_MAX];
    memcpy(path, path_utf8, path_len);
    path[path_len] = '\0';
    ensure_parent_dirs(path);
    FILE* fp = fopen(path, "wb");
    if (!fp) return false;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) { fclose(fp); return false; }
    png_infop info = png_create_info_struct(png);
    if (!info) { png_destroy_write_struct(&png, NULL); fclose(fp); return false; }
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        fclose(fp);
        return false;
    }
    png_init_io(png, fp);
    png_set_IHDR(png, info, width_px, height_px, 8, PNG_COLOR_TYPE_RGBA,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    size_t stride = (size_t)width_px * 4u;
    for (uint32_t y = 0; y < height_px; ++y) {
        png_write_row(png, (png_const_bytep)(rgba + (size_t)y * stride));
    }
    png_write_end(png, NULL);
    png_destroy_write_struct(&png, &info);
    return fclose(fp) == 0;
#else
    (void)rgba; (void)width_px; (void)height_px; (void)path_utf8; (void)path_len;
    return false;
#endif
}

uint64_t kova_win_monotonic_ms(void) {
#if !defined(_WIN32)
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
#else
    return (uint64_t)GetTickCount64();
#endif
}

uint64_t kova_win_monotonic_ns(void) {
#if !defined(_WIN32)
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#else
    return (uint64_t)GetTickCount64() * 1000000ull;
#endif
}

void kova_win_sleep_ms(uint32_t ms) {
#if !defined(_WIN32)
    usleep((useconds_t)ms * 1000u);
#else
    Sleep(ms);
#endif
}

static size_t clamp_utf8_len_stub(const char* s, size_t n, size_t cap) {
    if (n <= cap) return n;
    size_t len = cap;
    while (len > 0 && ((uint8_t)s[len] & 0xc0u) == 0x80u) len--;
    return len;
}

#if !defined(_WIN32)
static size_t read_git_head_stub(const char* head_path, uint8_t* out_buf, size_t cap) {
    FILE* f = fopen(head_path, "rb");
    if (!f) return 0;
    char line[256];
    size_t n = fread(line, 1, sizeof(line) - 1, f);
    fclose(f);
    line[n] = '\0';
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
    const char* p = line;
    const char* pfx = "ref: refs/heads/";
    if (strncmp(line, pfx, strlen(pfx)) == 0) {
        p = line + strlen(pfx);
    } else if (n > 8) {
        line[8] = '\0';
    }
    size_t plen = clamp_utf8_len_stub(p, strlen(p), cap);
    memcpy(out_buf, p, plen);
    return plen;
}
#endif

size_t kova_win_get_cwd(uint8_t* out_buf, size_t cap) {
#if !defined(_WIN32)
    if (!out_buf || cap == 0) return 0;
    char tmp[PATH_MAX];
    if (!getcwd(tmp, sizeof(tmp))) return 0;
    size_t n = clamp_utf8_len_stub(tmp, strlen(tmp), cap);
    memcpy(out_buf, tmp, n);
    return n;
#else
    (void)out_buf; (void)cap; return 0;
#endif
}

size_t kova_win_get_git_branch(const uint8_t* cwd_utf8, size_t cwd_len, uint8_t* out_buf, size_t cap) {
#if !defined(_WIN32)
    if (!cwd_utf8 || cwd_len == 0 || !out_buf || cap == 0 || cwd_len >= PATH_MAX - 32) return 0;
    char cur[PATH_MAX];
    memcpy(cur, cwd_utf8, cwd_len);
    cur[cwd_len] = '\0';
    for (int depth = 0; depth < 12; ++depth) {
        char dotgit[PATH_MAX + 16];
        snprintf(dotgit, sizeof(dotgit), "%s/.git", cur);
        struct stat st;
        if (stat(dotgit, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                char head[PATH_MAX + 32];
                snprintf(head, sizeof(head), "%s/HEAD", dotgit);
                return read_git_head_stub(head, out_buf, cap);
            }
            if (S_ISREG(st.st_mode)) {
                FILE* gf = fopen(dotgit, "rb");
                if (gf) {
                    char gl[PATH_MAX + 16];
                    size_t gn = fread(gl, 1, sizeof(gl) - 1, gf);
                    fclose(gf);
                    gl[gn] = '\0';
                    while (gn > 0 && (gl[gn - 1] == '\n' || gl[gn - 1] == '\r')) gl[--gn] = '\0';
                    const char* gpx = "gitdir: ";
                    if (strncmp(gl, gpx, strlen(gpx)) == 0) {
                        const char* gdir = gl + strlen(gpx);
                        char head[PATH_MAX * 2 + 32];
                        if (gdir[0] == '/') snprintf(head, sizeof(head), "%s/HEAD", gdir);
                        else snprintf(head, sizeof(head), "%s/%s/HEAD", cur, gdir);
                        return read_git_head_stub(head, out_buf, cap);
                    }
                }
            }
        }
        char* slash = strrchr(cur, '/');
        if (!slash || slash == cur) break;
        *slash = '\0';
    }
#else
    (void)cwd_utf8; (void)cwd_len; (void)out_buf; (void)cap;
#endif
    return 0;
}

static uint8_t g_stub_clip[8192];
static size_t g_stub_clip_len = 0;

void kova_win_clipboard_copy(const uint8_t* utf8, size_t len) {
    if (!utf8) return;
    if (len > sizeof(g_stub_clip)) len = sizeof(g_stub_clip);
    memcpy(g_stub_clip, utf8, len);
    g_stub_clip_len = len;
}

size_t kova_win_clipboard_paste(uint8_t* out_buf, size_t cap) {
    if (!out_buf || cap == 0 || g_stub_clip_len == 0) return 0;
    size_t n = g_stub_clip_len < cap ? g_stub_clip_len : cap;
    memcpy(out_buf, g_stub_clip, n);
    return n;
}

size_t kova_win_find_shell_integration_dir(uint8_t* out_buf, size_t cap) {
#if !defined(_WIN32)
    if (!out_buf || cap == 0) return 0;
    const char* env_dir = getenv("KOVA_SHELL_INTEGRATION_DIR");
    if (env_dir && env_dir[0]) {
        struct stat st;
        if (stat(env_dir, &st) == 0 && S_ISDIR(st.st_mode)) {
            size_t n = strlen(env_dir);
            if (n > cap) n = cap;
            memcpy(out_buf, env_dir, n);
            return n;
        }
    }
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd))) {
        char cand[PATH_MAX + 64];
        snprintf(cand, sizeof(cand), "%s/assets/shell-integration", cwd);
        struct stat st;
        if (stat(cand, &st) == 0 && S_ISDIR(st.st_mode)) {
            size_t n = strlen(cand);
            if (n > cap) n = cap;
            memcpy(out_buf, cand, n);
            return n;
        }
    }
#else
    (void)out_buf; (void)cap;
#endif
    return 0;
}
