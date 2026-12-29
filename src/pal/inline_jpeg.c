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
