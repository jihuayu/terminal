/*
 * Thin Cross-Platform Software RGBA8 DisplayList Backend + PNG Writer + POSIX/Win32 PTY Helper
 * for non-Apple targets (Linux / Windows). Maps 1:1 to `x.ui.scene.display_list.DisplayOp`.
 */

#include "kova/pal/kova_desktop_host.h"
#include "kova/pal/kova_pty_pal.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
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
typedef struct { float tx, ty, sx, sy; } xform_t;

struct kova_desktop_canvas {
    uint32_t width_px;
    uint32_t height_px;
    float scale;
    uint8_t* rgba;
    clip_rect_t clips[16];
    int clip_depth;
    float opacities[16];
    int opacity_depth;
    xform_t xforms[16];
    int xform_depth;
};

static clip_rect_t current_clip(const kova_desktop_canvas_t* c) {
    if (c->clip_depth > 0) return c->clips[c->clip_depth - 1];
    clip_rect_t full = {0, 0, (int)c->width_px, (int)c->height_px};
    return full;
}

static float current_opacity(const kova_desktop_canvas_t* c) {
    float op = 1.0f;
    for (int i = 0; i < c->opacity_depth; ++i) op *= c->opacities[i];
    return op;
}

static xform_t current_xform(const kova_desktop_canvas_t* c) {
    xform_t xf = {0.0f, 0.0f, 1.0f, 1.0f};
    for (int i = 0; i < c->xform_depth; ++i) {
        xf.tx += c->xforms[i].tx * xf.sx;
        xf.ty += c->xforms[i].ty * xf.sy;
        xf.sx *= c->xforms[i].sx;
        xf.sy *= c->xforms[i].sy;
    }
    return xf;
}

static void blend_px(kova_desktop_canvas_t* c, int x, int y, uint32_t rgba) {
    clip_rect_t cl = current_clip(c);
    if (x < cl.x0 || y < cl.y0 || x >= cl.x1 || y >= cl.y1) return;
    uint8_t r = (uint8_t)((rgba >> 24) & 0xffu);
    uint8_t g = (uint8_t)((rgba >> 16) & 0xffu);
    uint8_t b = (uint8_t)((rgba >> 8) & 0xffu);
    uint8_t a = (uint8_t)(rgba & 0xffu);
    float op = current_opacity(c);
    if (op < 0.999f) a = (uint8_t)roundf((float)a * op);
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
    c->opacity_depth = 0;
    c->xform_depth = 0;
    return true;
}

void kova_desktop_canvas_begin_frame(kova_desktop_canvas_t* c, uint32_t bg_rgba) {
    if (!c || !c->rgba) return;
    c->clip_depth = 0;
    c->opacity_depth = 0;
    c->xform_depth = 0;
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
    xform_t xf = current_xform(c);
    float gx = xf.tx + x * xf.sx;
    float gy = xf.ty + y * xf.sy;
    float gw = w * xf.sx;
    float gh = h * xf.sy;
    clip_rect_t prev = current_clip(c);
    int nx0 = (int)floorf(gx * c->scale);
    int ny0 = (int)floorf(gy * c->scale);
    int nx1 = (int)ceilf((gx + gw) * c->scale);
    int ny1 = (int)ceilf((gy + gh) * c->scale);
    if (nx0 < prev.x0) nx0 = prev.x0;
    if (ny0 < prev.y0) ny0 = prev.y0;
    if (nx1 > prev.x1) nx1 = prev.x1;
    if (ny1 > prev.y1) ny1 = prev.y1;
    clip_rect_t cl = {nx0, ny0, nx1, ny1};
    c->clips[c->clip_depth++] = cl;
}

void kova_desktop_canvas_push_clip_rounded(kova_desktop_canvas_t* c, float x, float y, float w, float h, float radius) {
    (void)radius;
    kova_desktop_canvas_push_clip(c, x, y, w, h);
}

void kova_desktop_canvas_pop_clip(kova_desktop_canvas_t* c) {
    if (c && c->clip_depth > 0) c->clip_depth--;
}

void kova_desktop_canvas_push_opacity(kova_desktop_canvas_t* c, float opacity) {
    if (!c || c->opacity_depth >= 16) return;
    if (!isfinite(opacity)) opacity = 1.0f;
    if (opacity < 0.0f) opacity = 0.0f;
    if (opacity > 1.0f) opacity = 1.0f;
    c->opacities[c->opacity_depth++] = opacity;
}

void kova_desktop_canvas_pop_opacity(kova_desktop_canvas_t* c) {
    if (c && c->opacity_depth > 0) c->opacity_depth--;
}

void kova_desktop_canvas_push_transform(kova_desktop_canvas_t* c, float tx, float ty, float sx, float sy) {
    if (!c || c->xform_depth >= 16) return;
    xform_t xf = {tx, ty, sx, sy};
    c->xforms[c->xform_depth++] = xf;
}

void kova_desktop_canvas_pop_transform(kova_desktop_canvas_t* c) {
    if (c && c->xform_depth > 0) c->xform_depth--;
}

static bool point_in_rounded_rect(float px, float py, float x, float y, float w, float h, float r) {
    if (px < x || py < y || px > x + w || py > y + h) return false;
    if (r <= 0.0f) return true;
    float cx = px < x + r ? (x + r) : (px > x + w - r ? (x + w - r) : px);
    float cy = py < y + r ? (y + r) : (py > y + h - r ? (y + h - r) : py);
    float dx = px - cx;
    float dy = py - cy;
    return (dx * dx + dy * dy) <= (r * r);
}

void kova_desktop_canvas_fill_rect(kova_desktop_canvas_t* c, float x, float y, float w, float h, uint32_t rgba) {
    if (!c || !c->rgba || w <= 0.0f || h <= 0.0f) return;
    xform_t xf = current_xform(c);
    float gx = xf.tx + x * xf.sx, gy = xf.ty + y * xf.sy;
    float gw = w * xf.sx, gh = h * xf.sy;
    int x0 = (int)floorf(gx * c->scale);
    int y0 = (int)floorf(gy * c->scale);
    int x1 = (int)ceilf((gx + gw) * c->scale);
    int y1 = (int)ceilf((gy + gh) * c->scale);
    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            blend_px(c, px, py, rgba);
        }
    }
}

void kova_desktop_canvas_fill_rounded_rect(kova_desktop_canvas_t* c, float x, float y, float w, float h,
                                           float radius, uint32_t rgba) {
    if (!c || !c->rgba || w <= 0.0f || h <= 0.0f) return;
    if (radius <= 0.01f) { kova_desktop_canvas_fill_rect(c, x, y, w, h, rgba); return; }
    xform_t xf = current_xform(c);
    float gx = xf.tx + x * xf.sx, gy = xf.ty + y * xf.sy;
    float gw = w * xf.sx, gh = h * xf.sy;
    float max_r = 0.5f * (gw < gh ? gw : gh);
    float r = radius > max_r ? max_r : radius;
    int x0 = (int)floorf(gx * c->scale);
    int y0 = (int)floorf(gy * c->scale);
    int x1 = (int)ceilf((gx + gw) * c->scale);
    int y1 = (int)ceilf((gy + gh) * c->scale);
    float inv_s = 1.0f / c->scale;
    for (int py = y0; py < y1; ++py) {
        float ly = ((float)py + 0.5f) * inv_s;
        for (int px = x0; px < x1; ++px) {
            float lx = ((float)px + 0.5f) * inv_s;
            if (point_in_rounded_rect(lx, ly, gx, gy, gw, gh, r)) {
                blend_px(c, px, py, rgba);
            }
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

void kova_desktop_canvas_stroke_rounded_rect(kova_desktop_canvas_t* c, float x, float y, float w, float h,
                                             float radius, float stroke_w, uint32_t rgba) {
    if (!c || !c->rgba || w <= 0.0f || h <= 0.0f || stroke_w <= 0.0f) return;
    if (radius <= 0.01f) { kova_desktop_canvas_stroke_rect(c, x, y, w, h, stroke_w, rgba); return; }
    xform_t xf = current_xform(c);
    float gx = xf.tx + x * xf.sx, gy = xf.ty + y * xf.sy;
    float gw = w * xf.sx, gh = h * xf.sy;
    float max_r = 0.5f * (gw < gh ? gw : gh);
    float r = radius > max_r ? max_r : radius;
    float ix = gx + stroke_w, iy = gy + stroke_w;
    float iw = gw - stroke_w * 2.0f, ih = gh - stroke_w * 2.0f;
    float ir = r > stroke_w ? (r - stroke_w) : 0.0f;
    int x0 = (int)floorf(gx * c->scale);
    int y0 = (int)floorf(gy * c->scale);
    int x1 = (int)ceilf((gx + gw) * c->scale);
    int y1 = (int)ceilf((gy + gh) * c->scale);
    float inv_s = 1.0f / c->scale;
    for (int py = y0; py < y1; ++py) {
        float ly = ((float)py + 0.5f) * inv_s;
        for (int px = x0; px < x1; ++px) {
            float lx = ((float)px + 0.5f) * inv_s;
            if (point_in_rounded_rect(lx, ly, gx, gy, gw, gh, r)) {
                bool in_inner = (iw > 0.0f && ih > 0.0f) && point_in_rounded_rect(lx, ly, ix, iy, iw, ih, ir);
                if (!in_inner) blend_px(c, px, py, rgba);
            }
        }
    }
}

void kova_desktop_canvas_draw_text(kova_desktop_canvas_t* c, float x, float y, float font_size,
                                   uint32_t rgba, const uint8_t* utf8, size_t len) {
    if (!c || !c->rgba || !utf8 || len == 0) return;
    xform_t xf = current_xform(c);
    float gx = xf.tx + x * xf.sx;
    float gy = xf.ty + y * xf.sy;
    int pen_x = (int)roundf(gx * c->scale);
    int base_y = (int)roundf(gy * c->scale);
    int step = (int)fmaxf(6.0f, roundf(font_size * (8.0f / 14.0f) * c->scale));
    int top_y = base_y - (int)roundf(font_size * 0.75f * c->scale);
    for (size_t i = 0; i < len; ++i) {
        uint8_t ch = utf8[i];
        if ((ch & 0xc0u) == 0x80u) continue;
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

float kova_desktop_canvas_measure_text(kova_desktop_canvas_t* c, float font_size,
                                       const uint8_t* utf8, size_t len) {
    (void)c;
    if (!utf8 || len == 0) return 0.0f;
    size_t chars = 0;
    for (size_t i = 0; i < len; ++i) {
        if ((utf8[i] & 0xc0u) != 0x80u) chars++;
    }
    return (float)chars * font_size * (8.0f / 14.0f);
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

static void ensure_parent_dirs(const char* filepath) {
    if (!filepath || !*filepath) return;
    size_t len = strlen(filepath);
    char* tmp = (char*)calloc(1, len + 1);
    if (!tmp) return;
    memcpy(tmp, filepath, len);
    for (size_t i = 1; i < len; ++i) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            char saved = tmp[i];
            tmp[i] = '\0';
            if (tmp[0] != '\0') {
#if defined(_WIN32)
                (void)_mkdir(tmp);
#else
                (void)mkdir(tmp, 0755);
#endif
            }
            tmp[i] = saved;
        }
    }
    free(tmp);
}

bool kova_desktop_canvas_save_png(const kova_desktop_canvas_t* c, const uint8_t* path_utf8, size_t path_len) {
    if (!c || !c->rgba || c->width_px == 0 || c->height_px == 0 || !path_utf8 || path_len == 0) return false;
    char* path = (char*)calloc(1, path_len + 1);
    if (!path) return false;
    memcpy(path, path_utf8, path_len);

    ensure_parent_dirs(path);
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

size_t kova_desktop_get_cwd(uint8_t* out_buf, size_t cap) {
    if (!out_buf || cap == 0) return 0;
    char tmp[4096];
#if defined(_WIN32)
    if (!_getcwd(tmp, sizeof(tmp))) return 0;
#else
    if (!getcwd(tmp, sizeof(tmp))) return 0;
#endif
    size_t n = strlen(tmp);
    if (n > cap) n = cap;
    memcpy(out_buf, tmp, n);
    return n;
}

size_t kova_desktop_resolve_dir(const uint8_t* base_utf8, size_t base_len,
                                const uint8_t* target_utf8, size_t target_len,
                                uint8_t* out_buf, size_t cap) {
    if (!out_buf || cap == 0 || !target_utf8 || target_len == 0) return 0;
#if defined(_WIN32)
    (void)base_utf8; (void)base_len;
    size_t n = target_len < cap ? target_len : cap;
    memcpy(out_buf, target_utf8, n);
    return n;
#else
    char combined[PATH_MAX * 2];
    char target[PATH_MAX];
    if (target_len >= sizeof(target)) return 0;
    memcpy(target, target_utf8, target_len);
    target[target_len] = '\0';

    if (target[0] == '~' && (target[1] == '\0' || target[1] == '/')) {
        const char* home = getenv("HOME");
        if (!home) return 0;
        snprintf(combined, sizeof(combined), "%s%s", home, target + 1);
    } else if (target[0] == '/') {
        snprintf(combined, sizeof(combined), "%s", target);
    } else if (base_utf8 && base_len > 0 && base_len < PATH_MAX) {
        char base[PATH_MAX];
        memcpy(base, base_utf8, base_len);
        base[base_len] = '\0';
        snprintf(combined, sizeof(combined), "%s/%s", base, target);
    } else {
        snprintf(combined, sizeof(combined), "%s", target);
    }

    char resolved[PATH_MAX];
    if (!realpath(combined, resolved)) return 0;
    struct stat st;
    if (stat(resolved, &st) != 0 || !S_ISDIR(st.st_mode)) return 0;
    size_t n = strlen(resolved);
    if (n > cap) n = cap;
    memcpy(out_buf, resolved, n);
    return n;
#endif
}

size_t kova_desktop_get_git_branch(const uint8_t* cwd_utf8, size_t cwd_len,
                                   uint8_t* out_buf, size_t cap) {
#if defined(_WIN32)
    (void)cwd_utf8; (void)cwd_len; (void)out_buf; (void)cap;
    return 0;
#else
    if (!cwd_utf8 || cwd_len == 0 || !out_buf || cap == 0) return 0;
    char dir[PATH_MAX];
    if (cwd_len >= sizeof(dir)) return 0;
    memcpy(dir, cwd_utf8, cwd_len);
    dir[cwd_len] = '\0';

    for (int depth = 0; depth < 12; ++depth) {
        char git_path[PATH_MAX];
        snprintf(git_path, sizeof(git_path), "%s/.git", dir);
        struct stat st;
        if (stat(git_path, &st) == 0) {
            char head_path[PATH_MAX];
            if (S_ISDIR(st.st_mode)) {
                snprintf(head_path, sizeof(head_path), "%s/HEAD", git_path);
            } else {
                FILE* gf = fopen(git_path, "r");
                if (!gf) return 0;
                char line[PATH_MAX];
                bool got = (fgets(line, sizeof(line), gf) != NULL);
                fclose(gf);
                if (!got || strncmp(line, "gitdir:", 7) != 0) return 0;
                char* p = line + 7;
                while (*p == ' ' || *p == '\t') p++;
                size_t pl = strlen(p);
                while (pl > 0 && (p[pl - 1] == '\n' || p[pl - 1] == '\r')) p[--pl] = '\0';
                if (p[0] == '/') {
                    snprintf(head_path, sizeof(head_path), "%s/HEAD", p);
                } else {
                    snprintf(head_path, sizeof(head_path), "%s/%s/HEAD", dir, p);
                }
            }
            FILE* hf = fopen(head_path, "r");
            if (!hf) return 0;
            char hline[512];
            bool got = (fgets(hline, sizeof(hline), hf) != NULL);
            fclose(hf);
            if (!got) return 0;
            size_t hl = strlen(hline);
            while (hl > 0 && (hline[hl - 1] == '\n' || hline[hl - 1] == '\r')) hline[--hl] = '\0';
            const char* branch = hline;
            if (strncmp(hline, "ref: refs/heads/", 16) == 0) {
                branch = hline + 16;
            } else if (hl > 8) {
                hline[8] = '\0';
            }
            size_t bl = strlen(branch);
            if (bl > cap) bl = cap;
            memcpy(out_buf, branch, bl);
            return bl;
        }
        char* slash = strrchr(dir, '/');
        if (!slash || slash == dir) break;
        *slash = '\0';
    }
    return 0;
#endif
}

void kova_desktop_copy_to_clipboard(const uint8_t* utf8, size_t len) {
    (void)utf8; (void)len;
}

void* kova_desktop_spawn_shell_pty_in_dir(const uint8_t* shell_utf8, size_t shell_len,
                                          const uint8_t* cmd_utf8, size_t cmd_len,
                                          const uint8_t* cwd_utf8, size_t cwd_len,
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
    char* cwd = NULL;
    if (cmd_utf8 && cmd_len > 0) {
        cmd = (char*)calloc(1, cmd_len + 1);
        if (!cmd) { free(shell); return NULL; }
        memcpy(cmd, cmd_utf8, cmd_len);
    }
    if (cwd_utf8 && cwd_len > 0) {
        cwd = (char*)calloc(1, cwd_len + 1);
        if (!cwd) { free(cmd); free(shell); return NULL; }
        memcpy(cwd, cwd_utf8, cwd_len);
    }

    const char* argv[7];
    argv[0] = shell;
#if defined(_WIN32)
    if (cmd) {
        argv[1] = "/C";
        argv[2] = cmd;
        argv[3] = NULL;
    } else {
        argv[1] = NULL;
    }
#else
    if (cmd && cwd) {
        argv[1] = "-c";
        argv[2] = "cd -- \"$1\" && eval \"$2\"";
        argv[3] = "_";
        argv[4] = cwd;
        argv[5] = cmd;
        argv[6] = NULL;
    } else if (cmd) {
        argv[1] = "-c";
        argv[2] = cmd;
        argv[3] = NULL;
    } else {
        argv[1] = NULL;
    }
#endif

    kova_pal_pty_t* pty = kova_pal_pty_spawn(shell, argv, cols, rows);
    free(cwd);
    free(cmd);
    free(shell);
    return (void*)pty;
}

void* kova_desktop_spawn_shell_pty(const uint8_t* shell_utf8, size_t shell_len,
                                   const uint8_t* cmd_utf8, size_t cmd_len,
                                   uint16_t cols, uint16_t rows) {
    return kova_desktop_spawn_shell_pty_in_dir(shell_utf8, shell_len, cmd_utf8, cmd_len, NULL, 0, cols, rows);
}
