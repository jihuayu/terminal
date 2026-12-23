/*
 * Cross-platform headless software RGBA8 rasterizer + PNG writer + POSIX PTY helper
 * for non-Apple targets (Linux / Windows). Keeps kova-terminal-desktop --headless
 * and kova-terminal-visual-report PNG screenshots working with zero external GUI deps.
 */

#include "kova/pal/kova_desktop_host.h"
#include "kova/pal/kova_pty_pal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

#if !defined(_WIN32)
__attribute__((weak)) bool kova_pal_read_sandboxed_transfer(
    uint8_t mode, const void* path, size_t n, size_t max_bytes, void* buf, size_t* out_len) {
    (void)mode; (void)path; (void)n; (void)max_bytes; (void)buf;
    if (out_len) *out_len = 0;
    return false;
}

__attribute__((weak)) void kova_pal_graphics_free(void* p) {
    free(p);
}
#endif

/* Minimal 5x7 ASCII bitmap glyphs for readable headless software rasterization on Linux/Win. */
static void glyph_5x7(uint8_t ch, uint8_t rows[7]) {
    memset(rows, 0, 7);
    if (ch >= 'a' && ch <= 'z') ch = (uint8_t)(ch - 'a' + 'A');
    switch (ch) {
        case ' ': break;
        case '!': rows[0]=4; rows[1]=4; rows[2]=4; rows[3]=4; rows[4]=4; rows[6]=4; break;
        case '$': rows[0]=4; rows[1]=15; rows[2]=20; rows[3]=14; rows[4]=5; rows[5]=30; rows[6]=4; break;
        case '-': rows[3]=31; break;
        case '.': rows[6]=4; break;
        case '+': rows[1]=4; rows[2]=4; rows[3]=31; rows[4]=4; rows[5]=4; break;
        case '|': rows[0]=4; rows[1]=4; rows[2]=4; rows[3]=4; rows[4]=4; rows[5]=4; rows[6]=4; break;
        case '/': rows[0]=1; rows[1]=2; rows[2]=2; rows[3]=4; rows[4]=8; rows[5]=8; rows[6]=16; break;
        case ':': rows[2]=4; rows[5]=4; break;
        case '0': rows[0]=14; rows[1]=17; rows[2]=19; rows[3]=21; rows[4]=25; rows[5]=17; rows[6]=14; break;
        case '1': rows[0]=4; rows[1]=12; rows[2]=4; rows[3]=4; rows[4]=4; rows[5]=4; rows[6]=14; break;
        case '2': rows[0]=14; rows[1]=17; rows[2]=1; rows[3]=6; rows[4]=8; rows[5]=16; rows[6]=31; break;
        case '3': rows[0]=30; rows[1]=1; rows[2]=1; rows[3]=14; rows[4]=1; rows[5]=1; rows[6]=30; break;
        case '4': rows[0]=2; rows[1]=6; rows[2]=10; rows[3]=18; rows[4]=31; rows[5]=2; rows[6]=2; break;
        case '5': rows[0]=31; rows[1]=16; rows[2]=30; rows[3]=1; rows[4]=1; rows[5]=17; rows[6]=14; break;
        case '6': rows[0]=14; rows[1]=16; rows[2]=30; rows[3]=17; rows[4]=17; rows[5]=17; rows[6]=14; break;
        case '7': rows[0]=31; rows[1]=1; rows[2]=2; rows[3]=4; rows[4]=8; rows[5]=8; rows[6]=8; break;
        case '8': rows[0]=14; rows[1]=17; rows[2]=17; rows[3]=14; rows[4]=17; rows[5]=17; rows[6]=14; break;
        case '9': rows[0]=14; rows[1]=17; rows[2]=17; rows[3]=15; rows[4]=1; rows[5]=2; rows[6]=28; break;
        case 'A': rows[0]=14; rows[1]=17; rows[2]=17; rows[3]=31; rows[4]=17; rows[5]=17; rows[6]=17; break;
        case 'B': rows[0]=30; rows[1]=17; rows[2]=17; rows[3]=30; rows[4]=17; rows[5]=17; rows[6]=30; break;
        case 'C': rows[0]=14; rows[1]=17; rows[2]=16; rows[3]=16; rows[4]=16; rows[5]=17; rows[6]=14; break;
        case 'D': rows[0]=28; rows[1]=18; rows[2]=17; rows[3]=17; rows[4]=17; rows[5]=18; rows[6]=28; break;
        case 'E': rows[0]=31; rows[1]=16; rows[2]=16; rows[3]=30; rows[4]=16; rows[5]=16; rows[6]=31; break;
        case 'F': rows[0]=31; rows[1]=16; rows[2]=16; rows[3]=30; rows[4]=16; rows[5]=16; rows[6]=16; break;
        case 'G': rows[0]=14; rows[1]=17; rows[2]=16; rows[3]=23; rows[4]=17; rows[5]=17; rows[6]=14; break;
        case 'H': rows[0]=17; rows[1]=17; rows[2]=17; rows[3]=31; rows[4]=17; rows[5]=17; rows[6]=17; break;
        case 'I': rows[0]=14; rows[1]=4; rows[2]=4; rows[3]=4; rows[4]=4; rows[5]=4; rows[6]=14; break;
        case 'J': rows[0]=7; rows[1]=2; rows[2]=2; rows[3]=2; rows[4]=18; rows[5]=18; rows[6]=12; break;
        case 'K': rows[0]=17; rows[1]=18; rows[2]=20; rows[3]=24; rows[4]=20; rows[5]=18; rows[6]=17; break;
        case 'L': rows[0]=16; rows[1]=16; rows[2]=16; rows[3]=16; rows[4]=16; rows[5]=16; rows[6]=31; break;
        case 'M': rows[0]=17; rows[1]=27; rows[2]=21; rows[3]=21; rows[4]=17; rows[5]=17; rows[6]=17; break;
        case 'N': rows[0]=17; rows[1]=25; rows[2]=21; rows[3]=19; rows[4]=17; rows[5]=17; rows[6]=17; break;
        case 'O': rows[0]=14; rows[1]=17; rows[2]=17; rows[3]=17; rows[4]=17; rows[5]=17; rows[6]=14; break;
        case 'P': rows[0]=30; rows[1]=17; rows[2]=17; rows[3]=30; rows[4]=16; rows[5]=16; rows[6]=16; break;
        case 'Q': rows[0]=14; rows[1]=17; rows[2]=17; rows[3]=17; rows[4]=21; rows[5]=18; rows[6]=13; break;
        case 'R': rows[0]=30; rows[1]=17; rows[2]=17; rows[3]=30; rows[4]=20; rows[5]=18; rows[6]=17; break;
        case 'S': rows[0]=15; rows[1]=16; rows[2]=16; rows[3]=14; rows[4]=1; rows[5]=1; rows[6]=30; break;
        case 'T': rows[0]=31; rows[1]=4; rows[2]=4; rows[3]=4; rows[4]=4; rows[5]=4; rows[6]=4; break;
        case 'U': rows[0]=17; rows[1]=17; rows[2]=17; rows[3]=17; rows[4]=17; rows[5]=17; rows[6]=14; break;
        case 'V': rows[0]=17; rows[1]=17; rows[2]=17; rows[3]=17; rows[4]=17; rows[5]=10; rows[6]=4; break;
        case 'W': rows[0]=17; rows[1]=17; rows[2]=17; rows[3]=21; rows[4]=21; rows[5]=27; rows[6]=17; break;
        case 'X': rows[0]=17; rows[1]=17; rows[2]=10; rows[3]=4; rows[4]=10; rows[5]=17; rows[6]=17; break;
        case 'Y': rows[0]=17; rows[1]=17; rows[2]=10; rows[3]=4; rows[4]=4; rows[5]=4; rows[6]=4; break;
        case 'Z': rows[0]=31; rows[1]=1; rows[2]=2; rows[3]=4; rows[4]=8; rows[5]=16; rows[6]=31; break;
        default: rows[1]=14; rows[2]=17; rows[3]=17; rows[4]=17; rows[5]=14; break;
    }
}

typedef struct { int x0, y0, x1, y1; } clip_rect_t;

struct kova_desktop_canvas {
    uint32_t width_px;
    uint32_t height_px;
    float scale;
    uint8_t* rgba;
    clip_rect_t clips[16];
    int clip_depth;
};

static clip_rect_t current_clip(const kova_desktop_canvas_t* c) {
    if (c->clip_depth > 0) return c->clips[c->clip_depth - 1];
    clip_rect_t full = {0, 0, (int)c->width_px, (int)c->height_px};
    return full;
}

static void blend_px(kova_desktop_canvas_t* c, int x, int y, uint32_t rgba) {
    clip_rect_t cl = current_clip(c);
    if (x < cl.x0 || y < cl.y0 || x >= cl.x1 || y >= cl.y1) return;
    uint8_t r = (uint8_t)((rgba >> 24) & 0xffu);
    uint8_t g = (uint8_t)((rgba >> 16) & 0xffu);
    uint8_t b = (uint8_t)((rgba >> 8) & 0xffu);
    uint8_t a = (uint8_t)(rgba & 0xffu);
    uint8_t* p = c->rgba + ((size_t)y * (size_t)c->width_px + (size_t)x) * 4u;
    if (a == 255u) {
        p[0] = r; p[1] = g; p[2] = b; p[3] = 255u;
    } else if (a > 0u) {
        uint32_t inv = 255u - a;
        p[0] = (uint8_t)((r * a + p[0] * inv) / 255u);
        p[1] = (uint8_t)((g * a + p[1] * inv) / 255u);
        p[2] = (uint8_t)((b * a + p[2] * inv) / 255u);
        p[3] = 255u;
    }
}

kova_desktop_canvas_t* kova_desktop_canvas_create(uint32_t width_px, uint32_t height_px, float scale) {
    if (width_px == 0 || height_px == 0 || width_px > 8192u || height_px > 8192u) return NULL;
    if (scale <= 0.0f || !isfinite(scale)) scale = 1.0f;
    kova_desktop_canvas_t* c = (kova_desktop_canvas_t*)calloc(1, sizeof(kova_desktop_canvas_t));
    if (!c) return NULL;
    c->rgba = (uint8_t*)calloc((size_t)width_px * (size_t)height_px, 4u);
    if (!c->rgba) { free(c); return NULL; }
    c->width_px = width_px;
    c->height_px = height_px;
    c->scale = scale;
    return c;
}

void kova_desktop_canvas_destroy(kova_desktop_canvas_t* c) {
    if (!c) return;
    free(c->rgba);
    free(c);
}

bool kova_desktop_canvas_resize(kova_desktop_canvas_t* c, uint32_t width_px, uint32_t height_px, float scale) {
    if (!c || width_px == 0 || height_px == 0 || width_px > 8192u || height_px > 8192u) return false;
    if (scale <= 0.0f || !isfinite(scale)) scale = 1.0f;
    uint8_t* next = (uint8_t*)calloc((size_t)width_px * (size_t)height_px, 4u);
    if (!next) return false;
    free(c->rgba);
    c->rgba = next;
    c->width_px = width_px;
    c->height_px = height_px;
    c->scale = scale;
    c->clip_depth = 0;
    return true;
}

void kova_desktop_canvas_begin_frame(kova_desktop_canvas_t* c, uint32_t bg_rgba) {
    if (!c || !c->rgba) return;
    c->clip_depth = 0;
    uint8_t r = (uint8_t)((bg_rgba >> 24) & 0xffu);
    uint8_t g = (uint8_t)((bg_rgba >> 16) & 0xffu);
    uint8_t b = (uint8_t)((bg_rgba >> 8) & 0xffu);
    uint8_t a = (uint8_t)(bg_rgba & 0xffu);
    size_t n = (size_t)c->width_px * (size_t)c->height_px;
    for (size_t i = 0; i < n; ++i) {
        c->rgba[i * 4 + 0] = r;
        c->rgba[i * 4 + 1] = g;
        c->rgba[i * 4 + 2] = b;
        c->rgba[i * 4 + 3] = a;
    }
}

void kova_desktop_canvas_push_clip(kova_desktop_canvas_t* c, float x, float y, float w, float h) {
    if (!c || c->clip_depth >= 16) return;
    clip_rect_t prev = current_clip(c);
    int nx0 = (int)floorf(x * c->scale);
    int ny0 = (int)floorf(y * c->scale);
    int nx1 = (int)ceilf((x + w) * c->scale);
    int ny1 = (int)ceilf((y + h) * c->scale);
    if (nx0 < prev.x0) nx0 = prev.x0;
    if (ny0 < prev.y0) ny0 = prev.y0;
    if (nx1 > prev.x1) nx1 = prev.x1;
    if (ny1 > prev.y1) ny1 = prev.y1;
    clip_rect_t cl = {nx0, ny0, nx1, ny1};
    c->clips[c->clip_depth++] = cl;
}

void kova_desktop_canvas_pop_clip(kova_desktop_canvas_t* c) {
    if (c && c->clip_depth > 0) c->clip_depth--;
}

void kova_desktop_canvas_fill_rect(kova_desktop_canvas_t* c, float x, float y, float w, float h, uint32_t rgba) {
    if (!c || !c->rgba || w <= 0.0f || h <= 0.0f) return;
    int x0 = (int)floorf(x * c->scale);
    int y0 = (int)floorf(y * c->scale);
    int x1 = (int)ceilf((x + w) * c->scale);
    int y1 = (int)ceilf((y + h) * c->scale);
    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            blend_px(c, px, py, rgba);
        }
    }
}

void kova_desktop_canvas_stroke_rect(kova_desktop_canvas_t* c, float x, float y, float w, float h,
                                     float stroke_w, uint32_t rgba) {
    if (!c || w <= 0.0f || h <= 0.0f || stroke_w <= 0.0f) return;
    kova_desktop_canvas_fill_rect(c, x, y, w, stroke_w, rgba);
    kova_desktop_canvas_fill_rect(c, x, y + h - stroke_w, w, stroke_w, rgba);
    kova_desktop_canvas_fill_rect(c, x, y, stroke_w, h, rgba);
    kova_desktop_canvas_fill_rect(c, x + w - stroke_w, y, stroke_w, h, rgba);
}

void kova_desktop_canvas_draw_text(kova_desktop_canvas_t* c, float x, float y, float font_size,
                                   uint32_t rgba, const uint8_t* utf8, size_t len) {
    if (!c || !c->rgba || !utf8 || len == 0) return;
    int pen_x = (int)roundf(x * c->scale);
    int base_y = (int)roundf(y * c->scale);
    int step = (int)fmaxf(6.0f, roundf(font_size * 0.62f * c->scale));
    int top_y = base_y - (int)roundf(font_size * 0.75f * c->scale);
    for (size_t i = 0; i < len; ++i) {
        uint8_t ch = utf8[i];
        if ((ch & 0xc0u) == 0x80u) continue; /* skip UTF-8 continuation bytes */
        uint8_t rows[7];
        glyph_5x7(ch < 128u ? ch : '#', rows);
        for (int r = 0; r < 7; ++r) {
            for (int col = 0; col < 5; ++col) {
                if (rows[r] & (1u << (4 - col))) {
                    blend_px(c, pen_x + col, top_y + r, rgba);
                }
            }
        }
        pen_x += step;
    }
}

const uint8_t* kova_desktop_canvas_rgba_ptr(const kova_desktop_canvas_t* c) { return c ? c->rgba : NULL; }
uint32_t kova_desktop_canvas_width(const kova_desktop_canvas_t* c) { return c ? c->width_px : 0u; }
uint32_t kova_desktop_canvas_height(const kova_desktop_canvas_t* c) { return c ? c->height_px : 0u; }

/* Zero-dependency stored-DEFLATE PNG writer (spec-compliant CRC32 + Adler32). */
static uint32_t png_crc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int k = 0; k < 8; ++k) {
            crc = (crc >> 1) ^ (0xedb88320u & (uint32_t)(-(int32_t)(crc & 1u)));
        }
    }
    return ~crc;
}

static void put_be32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xffu);
}

static bool write_png_chunk(FILE* fp, const char type[4], const uint8_t* payload, uint32_t len) {
    uint8_t hdr[8];
    put_be32(hdr, len);
    memcpy(hdr + 4, type, 4);
    uint8_t* crc_buf = (uint8_t*)malloc(4u + len);
    if (!crc_buf) return false;
    memcpy(crc_buf, type, 4);
    if (len > 0) memcpy(crc_buf + 4, payload, len);
    uint32_t crc = png_crc32(crc_buf, 4u + len);
    free(crc_buf);
    uint8_t crc_be[4];
    put_be32(crc_be, crc);
    return fwrite(hdr, 1, 8, fp) == 8 &&
           (len == 0 || fwrite(payload, 1, len, fp) == len) &&
           fwrite(crc_be, 1, 4, fp) == 4;
}

bool kova_desktop_canvas_save_png(const kova_desktop_canvas_t* c, const uint8_t* path_utf8, size_t path_len) {
    if (!c || !c->rgba || c->width_px == 0 || c->height_px == 0 || !path_utf8 || path_len == 0) return false;
    char* path = (char*)calloc(1, path_len + 1);
    if (!path) return false;
    memcpy(path, path_utf8, path_len);

    FILE* fp = fopen(path, "wb");
    free(path);
    if (!fp) return false;

    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    bool ok = (fwrite(sig, 1, 8, fp) == 8);

    uint8_t ihdr[13];
    put_be32(ihdr + 0, c->width_px);
    put_be32(ihdr + 4, c->height_px);
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    ok = ok && write_png_chunk(fp, "IHDR", ihdr, 13);

    size_t row_bytes = 1u + (size_t)c->width_px * 4u;
    size_t raw_len = row_bytes * (size_t)c->height_px;
    uint8_t* raw = (uint8_t*)malloc(raw_len);
    if (!raw) { fclose(fp); return false; }
    for (uint32_t y = 0; y < c->height_px; ++y) {
        raw[y * row_bytes] = 0;
        memcpy(raw + y * row_bytes + 1, c->rgba + (size_t)y * (size_t)c->width_px * 4u, (size_t)c->width_px * 4u);
    }

    uint32_t s1 = 1u, s2 = 0u;
    for (size_t i = 0; i < raw_len; ++i) {
        s1 = (s1 + raw[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    uint32_t adler = (s2 << 16) | s1;

    size_t max_blocks = (raw_len + 65534u) / 65535u;
    if (max_blocks == 0) max_blocks = 1;
    size_t zlib_cap = 2u + raw_len + max_blocks * 5u + 4u;
    uint8_t* zbuf = (uint8_t*)malloc(zlib_cap);
    if (!zbuf) { free(raw); fclose(fp); return false; }

    size_t pos = 0;
    zbuf[pos++] = 0x78u;
    zbuf[pos++] = 0x01u;
    size_t off = 0;
    while (off < raw_len) {
        size_t chunk = raw_len - off;
        if (chunk > 65535u) chunk = 65535u;
        uint8_t final_flag = (off + chunk >= raw_len) ? 1u : 0u;
        uint16_t len16 = (uint16_t)chunk;
        uint16_t nlen16 = (uint16_t)(~len16);
        zbuf[pos++] = final_flag;
        zbuf[pos++] = (uint8_t)(len16 & 0xffu);
        zbuf[pos++] = (uint8_t)(len16 >> 8);
        zbuf[pos++] = (uint8_t)(nlen16 & 0xffu);
        zbuf[pos++] = (uint8_t)(nlen16 >> 8);
        memcpy(zbuf + pos, raw + off, chunk);
        pos += chunk;
        off += chunk;
    }
    put_be32(zbuf + pos, adler);
    pos += 4u;

    ok = ok && write_png_chunk(fp, "IDAT", zbuf, (uint32_t)pos);
    ok = ok && write_png_chunk(fp, "IEND", NULL, 0);

    free(zbuf);
    free(raw);
    bool closed = (fclose(fp) == 0);
    return ok && closed;
}

bool kova_desktop_window_supported(void) { return false; }
kova_desktop_window_t* kova_desktop_window_create(const uint8_t* t, size_t l, uint32_t w, uint32_t h) {
    (void)t; (void)l; (void)w; (void)h; return NULL;
}
void kova_desktop_window_destroy(kova_desktop_window_t* w) { (void)w; }
void kova_desktop_window_set_title(kova_desktop_window_t* w, const uint8_t* t, size_t l) { (void)w; (void)t; (void)l; }
bool kova_desktop_window_wait_events(kova_desktop_window_t* w, uint32_t ms) { (void)w; (void)ms; return false; }
bool kova_desktop_window_poll_event(kova_desktop_window_t* w, kova_desktop_event_t* ev) { (void)w; (void)ev; return false; }
bool kova_desktop_window_poll_resize(kova_desktop_window_t* w, uint32_t* ow, uint32_t* oh, float* os) {
    (void)w; (void)ow; (void)oh; (void)os; return false;
}
bool kova_desktop_window_present_rgba(kova_desktop_window_t* w, const uint8_t* r, uint32_t wp, uint32_t hp) {
    (void)w; (void)r; (void)wp; (void)hp; return false;
}
void kova_desktop_window_set_ime_caret_rect(kova_desktop_window_t* w, float x, float y, float width, float height) {
    (void)w; (void)x; (void)y; (void)width; (void)height;
}
bool kova_desktop_window_capture_png(kova_desktop_window_t* w, const uint8_t* p, size_t l) {
    (void)w; (void)p; (void)l; return false;
}

uint64_t kova_desktop_monotonic_ms(void) {
#if defined(_WIN32)
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
#endif
}

void kova_desktop_sleep_ms(uint32_t ms) {
    if (ms == 0) return;
#if defined(_WIN32)
    Sleep(ms);
#else
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    nanosleep(&ts, NULL);
#endif
}

void* kova_desktop_spawn_shell_pty(const uint8_t* shell_utf8, size_t shell_len,
                                   const uint8_t* cmd_utf8, size_t cmd_len,
                                   uint16_t cols, uint16_t rows) {
    char* shell = NULL;
    if (shell_utf8 && shell_len > 0) {
        shell = (char*)calloc(1, shell_len + 1);
        if (!shell) return NULL;
        memcpy(shell, shell_utf8, shell_len);
    } else {
#if defined(_WIN32)
        const char* env_shell = getenv("COMSPEC");
        const char* fallback = (env_shell && env_shell[0] != '\0') ? env_shell : "cmd.exe";
#else
        const char* env_shell = getenv("SHELL");
        const char* fallback = (env_shell && env_shell[0] != '\0') ? env_shell : "/bin/sh";
#endif
        size_t flen = strlen(fallback);
        shell = (char*)calloc(1, flen + 1);
        if (!shell) return NULL;
        memcpy(shell, fallback, flen);
    }

    char* cmd = NULL;
    const char* argv[4];
    argv[0] = shell;
    if (cmd_utf8 && cmd_len > 0) {
        cmd = (char*)calloc(1, cmd_len + 1);
        if (!cmd) { free(shell); return NULL; }
        memcpy(cmd, cmd_utf8, cmd_len);
#if defined(_WIN32)
        argv[1] = "/C";
#else
        argv[1] = "-c";
#endif
        argv[2] = cmd;
        argv[3] = NULL;
    } else {
        argv[1] = NULL;
    }

    kova_pal_pty_t* pty = kova_pal_pty_spawn(shell, argv, cols, rows);
    free(cmd);
    free(shell);
    return (void*)pty;
}
