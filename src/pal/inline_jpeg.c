// macOS MonoGrid accepts raw RGBA. Keep ImageIO out of headless VT code.
#include <stdint.h>
#include <stdlib.h>
#ifdef __APPLE__
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#endif

void *kova_terminal_decode_jpeg(const unsigned char *data, size_t len, uint32_t w, uint32_t h) {
#ifdef __APPLE__
    if (!w || !h || (uint64_t)w * h > 16777216 || len > 67108864) return NULL;
    CFDataRef bytes = CFDataCreate(NULL, data, (CFIndex)len);
    if (!bytes) return NULL;
    CGImageSourceRef source = CGImageSourceCreateWithData(bytes, NULL);
    CFRelease(bytes);
    if (!source) return NULL;
    CGImageRef image = CGImageSourceCreateImageAtIndex(source, 0, NULL);
    CFRelease(source);
    if (!image) return NULL;
    void *pixels = NULL;
    if (CGImageGetWidth(image) == w && CGImageGetHeight(image) == h) {
        pixels = calloc((size_t)w * h, 4);
        CGColorSpaceRef color = CGColorSpaceCreateDeviceRGB();
        CGContextRef ctx = pixels && color ? CGBitmapContextCreate(pixels, w, h, 8, 4 * w, color,
            kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big) : NULL;
        if (color) CGColorSpaceRelease(color);
        if (ctx) {
            CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), image);
            CGContextRelease(ctx);
        } else {
            free(pixels);
            pixels = NULL;
        }
    }
    CGImageRelease(image);
    return pixels;
#else
    (void)data; (void)len; (void)w; (void)h;
    return NULL;
#endif
}

void kova_terminal_release_jpeg(void *data) { free(data); }

#ifdef __APPLE__
// Weak fallback until keel-ui's macOS CoreGraphics backend exports kova_pal_image_register_*.
__attribute__((weak)) uint64_t kova_pal_image_register_bytes(
    const uint8_t *data, size_t len, uint32_t *out_w, uint32_t *out_h) {
    (void)data; (void)len;
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    return 0;
}

__attribute__((weak)) uint64_t kova_pal_image_register_file(
    const char *utf8_path, uint32_t *out_w, uint32_t *out_h) {
    (void)utf8_path;
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    return 0;
}

__attribute__((weak)) void kova_pal_image_release(uint64_t image_id) {
    (void)image_id;
}
#endif
