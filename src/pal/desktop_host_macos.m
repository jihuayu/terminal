/*
 * Native macOS Cocoa + CoreGraphics + CoreText Desktop Host PAL for Kova Terminal v2.
 *
 * Provides:
 *   1. Real RGBA8 2D DisplayList canvas rasterization via CGBitmapContext + CoreText
 *      (Menlo/SF Mono with full system CJK & Emoji font cascade) and PNG export via ImageIO.
 *   2. Real AppKit NSWindow + NSView (<NSTextInputClient, NSWindowDelegate>) with keyboard,
 *      arrow/function/Ctrl/Cmd/IME forwarding, mouse wheel, Retina resize, and RGBA8 present.
 *   3. Real POSIX shell PTY spawning via kova_pal_pty_spawn.
 */

#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include "kova/pal/kova_desktop_host.h"
#include "kova/pal/kova_pty_pal.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Provide weak graphics transfer shims when linking native desktop host without standalone.kova. */
__attribute__((weak)) bool kova_pal_read_sandboxed_transfer(
    uint8_t mode, const void* path, size_t n, size_t max_bytes, void* buf, size_t* out_len) {
    (void)mode; (void)path; (void)n; (void)max_bytes; (void)buf;
    if (out_len) *out_len = 0;
    return false;
}

__attribute__((weak)) void kova_pal_graphics_free(void* p) {
    free(p);
}

/* ==========================================================================
 * Helpers
 * ========================================================================== */

static void unpack_rgba_f(uint32_t rgba, CGFloat out[4]) {
    out[0] = ((rgba >> 24) & 0xffu) / 255.0;
    out[1] = ((rgba >> 16) & 0xffu) / 255.0;
    out[2] = ((rgba >> 8) & 0xffu) / 255.0;
    out[3] = (rgba & 0xffu) / 255.0;
}

static bool write_rgba_png(const uint8_t* rgba, uint32_t w, uint32_t h,
                           const uint8_t* path_utf8, size_t path_len) {
    if (!rgba || w == 0 || h == 0 || !path_utf8 || path_len == 0) return false;
    if ((uint64_t)w > (uint64_t)LONG_MAX / 4u / (uint64_t)h) return false;
    @autoreleasepool {
        NSString* path = [[NSString alloc] initWithBytes:path_utf8
                                                  length:path_len
                                                encoding:NSUTF8StringEncoding];
        if (!path || path.length == 0) return false;

        /* Ensure parent directory exists. */
        NSString* parent = [path stringByDeletingLastPathComponent];
        if (parent.length > 0) {
            [[NSFileManager defaultManager] createDirectoryAtPath:parent
                                      withIntermediateDirectories:YES
                                                       attributes:nil
                                                            error:nil];
        }

        size_t stride = (size_t)w * 4u;
        size_t byte_len = stride * (size_t)h;
        CFDataRef data = CFDataCreate(kCFAllocatorDefault, rgba, (CFIndex)byte_len);
        if (!data) return false;
        CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
        CFRelease(data);
        if (!provider) return false;

        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGImageRef img = cs ? CGImageCreate(
            w, h, 8, 32, stride, cs,
            kCGBitmapByteOrder32Big | kCGImageAlphaPremultipliedLast,
            provider, NULL, false, kCGRenderingIntentDefault
        ) : NULL;
        if (cs) CGColorSpaceRelease(cs);
        CGDataProviderRelease(provider);
        if (!img) return false;

        NSURL* url = [NSURL fileURLWithPath:path];
        CFStringRef png_type = (__bridge CFStringRef)UTTypePNG.identifier;
        CGImageDestinationRef dst = CGImageDestinationCreateWithURL((__bridge CFURLRef)url, png_type, 1, NULL);
        bool ok = false;
        if (dst) {
            CGImageDestinationAddImage(dst, img, NULL);
            ok = CGImageDestinationFinalize(dst);
            CFRelease(dst);
        }
        CGImageRelease(img);
        return ok;
    }
}

/* ==========================================================================
 * 1. CoreGraphics + CoreText RGBA8 Canvas Rasterizer
 * ========================================================================== */

struct kova_desktop_canvas {
    uint32_t width_px;
    uint32_t height_px;
    float scale;
    uint8_t* rgba;
    CGColorSpaceRef color_space;
    CGContextRef ctx;
    CTFontRef cached_font;
    float cached_font_size;
    int clip_depth;
};

static bool canvas_allocate(kova_desktop_canvas_t* c, uint32_t w, uint32_t h, float scale) {
    if (!c || w == 0 || h == 0 || w > 8192u || h > 8192u) return false;
    if (scale <= 0.0f || !isfinite(scale)) scale = 1.0f;

    size_t stride = (size_t)w * 4u;
    size_t bytes = stride * (size_t)h;
    uint8_t* buf = (uint8_t*)calloc(1, bytes);
    if (!buf) return false;

    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (!cs) {
        free(buf);
        return false;
    }

    CGContextRef ctx = CGBitmapContextCreate(
        buf, w, h, 8, stride, cs,
        kCGBitmapByteOrder32Big | kCGImageAlphaPremultipliedLast
    );
    if (!ctx) {
        CGColorSpaceRelease(cs);
        free(buf);
        return false;
    }

    /* Flip to top-left origin matching TerminalCanvasSurface DisplayList coordinates. */
    CGContextTranslateCTM(ctx, 0.0, (CGFloat)h);
    CGContextScaleCTM(ctx, (CGFloat)scale, -(CGFloat)scale);
    CGContextSetAllowsAntialiasing(ctx, true);
    CGContextSetShouldAntialias(ctx, true);
    CGContextSetAllowsFontSmoothing(ctx, true);
    CGContextSetShouldSmoothFonts(ctx, true);

    if (c->ctx) CGContextRelease(c->ctx);
    if (c->color_space) CGColorSpaceRelease(c->color_space);
    if (c->rgba) free(c->rgba);

    c->width_px = w;
    c->height_px = h;
    c->scale = scale;
    c->rgba = buf;
    c->color_space = cs;
    c->ctx = ctx;
    c->clip_depth = 0;
    return true;
}

static CTFontRef canvas_get_font(kova_desktop_canvas_t* c, float font_size) {
    if (font_size <= 1.0f || !isfinite(font_size)) font_size = 13.0f;
    if (c->cached_font && fabsf(c->cached_font_size - font_size) < 0.05f) {
        return c->cached_font;
    }
    if (c->cached_font) {
        CFRelease(c->cached_font);
        c->cached_font = NULL;
    }
    CTFontRef font = CTFontCreateWithName(CFSTR("Menlo-Regular"), (CGFloat)font_size, NULL);
    if (!font) {
        font = CTFontCreateUIFontForLanguage(kCTFontUIFontUserFixedPitch, (CGFloat)font_size, NULL);
    }
    /* Match TerminalCanvasSurface's cell advance (8.0px at 14.0pt) so adjacent
     * colored runs on the same row never overlap horizontally. */
    if (font) {
        UniChar sample = 'M';
        CGGlyph glyph = 0;
        CGSize adv = CGSizeZero;
        if (CTFontGetGlyphsForCharacters(font, &sample, &glyph, 1) &&
            CTFontGetAdvancesForGlyphs(font, kCTFontOrientationHorizontal, &glyph, &adv, 1) > 0.0) {
            CGFloat target_cell_w = (CGFloat)font_size * (8.0 / 14.0);
            if (adv.width > target_cell_w + 0.05) {
                CGFloat calibrated = (CGFloat)font_size * (target_cell_w / adv.width);
                CTFontRef scaled = CTFontCreateCopyWithAttributes(font, calibrated, NULL, NULL);
                if (scaled) {
                    CFRelease(font);
                    font = scaled;
                }
            }
        }
    }
    c->cached_font = font;
    c->cached_font_size = font_size;
    return font;
}

kova_desktop_canvas_t* kova_desktop_canvas_create(uint32_t width_px, uint32_t height_px, float scale) {
    kova_desktop_canvas_t* c = (kova_desktop_canvas_t*)calloc(1, sizeof(kova_desktop_canvas_t));
    if (!c) return NULL;
    if (!canvas_allocate(c, width_px, height_px, scale)) {
        free(c);
        return NULL;
    }
    return c;
}

void kova_desktop_canvas_destroy(kova_desktop_canvas_t* c) {
    if (!c) return;
    if (c->cached_font) CFRelease(c->cached_font);
    if (c->ctx) CGContextRelease(c->ctx);
    if (c->color_space) CGColorSpaceRelease(c->color_space);
    free(c->rgba);
    free(c);
}

bool kova_desktop_canvas_resize(kova_desktop_canvas_t* c, uint32_t width_px, uint32_t height_px, float scale) {
    if (!c) return false;
    if (scale <= 0.0f || !isfinite(scale)) scale = 1.0f;
    if (c->width_px == width_px && c->height_px == height_px && fabsf(c->scale - scale) < 0.01f) {
        return true;
    }
    return canvas_allocate(c, width_px, height_px, scale);
}

void kova_desktop_canvas_begin_frame(kova_desktop_canvas_t* c, uint32_t bg_rgba) {
    if (!c || !c->ctx) return;
    while (c->clip_depth > 0) {
        CGContextRestoreGState(c->ctx);
        c->clip_depth--;
    }
    CGFloat comps[4];
    unpack_rgba_f(bg_rgba, comps);
    CGContextSetRGBFillColor(c->ctx, comps[0], comps[1], comps[2], comps[3]);
    CGFloat logical_w = (CGFloat)c->width_px / (CGFloat)c->scale;
    CGFloat logical_h = (CGFloat)c->height_px / (CGFloat)c->scale;
    CGContextFillRect(c->ctx, CGRectMake(0.0, 0.0, logical_w, logical_h));
}

void kova_desktop_canvas_push_clip(kova_desktop_canvas_t* c, float x, float y, float w, float h) {
    if (!c || !c->ctx) return;
    CGContextSaveGState(c->ctx);
    c->clip_depth++;
    CGContextClipToRect(c->ctx, CGRectMake(x, y, w, h));
}

void kova_desktop_canvas_pop_clip(kova_desktop_canvas_t* c) {
    if (!c || !c->ctx || c->clip_depth <= 0) return;
    CGContextRestoreGState(c->ctx);
    c->clip_depth--;
}

void kova_desktop_canvas_fill_rect(kova_desktop_canvas_t* c, float x, float y, float w, float h, uint32_t rgba) {
    if (!c || !c->ctx || w <= 0.0f || h <= 0.0f) return;
    CGFloat comps[4];
    unpack_rgba_f(rgba, comps);
    CGContextSetRGBFillColor(c->ctx, comps[0], comps[1], comps[2], comps[3]);
    CGContextFillRect(c->ctx, CGRectMake(x, y, w, h));
}

void kova_desktop_canvas_stroke_rect(kova_desktop_canvas_t* c, float x, float y, float w, float h,
                                     float stroke_w, uint32_t rgba) {
    if (!c || !c->ctx || w <= 0.0f || h <= 0.0f || stroke_w <= 0.0f) return;
    CGFloat comps[4];
    unpack_rgba_f(rgba, comps);
    CGContextSetRGBStrokeColor(c->ctx, comps[0], comps[1], comps[2], comps[3]);
    CGContextSetLineWidth(c->ctx, stroke_w);
    CGContextStrokeRect(c->ctx, CGRectMake(x, y, w, h));
}

void kova_desktop_canvas_draw_text(kova_desktop_canvas_t* c, float x, float y, float font_size,
                                   uint32_t rgba, const uint8_t* utf8, size_t len) {
    if (!c || !c->ctx || !utf8 || len == 0) return;
    @autoreleasepool {
        NSString* text = [[NSString alloc] initWithBytes:utf8 length:len encoding:NSUTF8StringEncoding];
        if (!text || text.length == 0) return;
        CTFontRef font = canvas_get_font(c, font_size);
        if (!font) return;

        CGFloat comps[4];
        unpack_rgba_f(rgba, comps);
        CGColorRef color = CGColorCreate(c->color_space, comps);
        if (!color) return;

        NSDictionary* attrs = @{
            (__bridge NSString*)kCTFontAttributeName: (__bridge id)font,
            (__bridge NSString*)kCTForegroundColorAttributeName: (__bridge id)color,
        };
        NSAttributedString* attr_str = [[NSAttributedString alloc] initWithString:text attributes:attrs];
        CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)attr_str);
        if (line) {
            CGContextSaveGState(c->ctx);
            /* Context Y is flipped downward; flip text matrix so glyphs draw upright at baseline y. */
            CGContextSetTextMatrix(c->ctx, CGAffineTransformMakeScale(1.0, -1.0));
            CGContextSetTextPosition(c->ctx, (CGFloat)x, (CGFloat)y);
            CTLineDraw(line, c->ctx);
            CGContextRestoreGState(c->ctx);
            CFRelease(line);
        }
        CGColorRelease(color);
    }
}

const uint8_t* kova_desktop_canvas_rgba_ptr(const kova_desktop_canvas_t* c) {
    return c ? c->rgba : NULL;
}

uint32_t kova_desktop_canvas_width(const kova_desktop_canvas_t* c) {
    return c ? c->width_px : 0u;
}

uint32_t kova_desktop_canvas_height(const kova_desktop_canvas_t* c) {
    return c ? c->height_px : 0u;
}

bool kova_desktop_canvas_save_png(const kova_desktop_canvas_t* c, const uint8_t* path_utf8, size_t path_len) {
    if (!c || !c->rgba) return false;
    return write_rgba_png(c->rgba, c->width_px, c->height_px, path_utf8, path_len);
}

/* ==========================================================================
 * 2. Native macOS Cocoa Desktop Window Host (NSWindow + KovaTerminalView)
 * ========================================================================== */

enum { KOVA_DESKTOP_EV_CAP = 256 };

static uint32_t map_cocoa_mods(NSEventModifierFlags flags) {
    uint32_t m = 0;
    if (flags & NSEventModifierFlagShift)   m |= KOVA_DESKTOP_MOD_SHIFT;
    if (flags & NSEventModifierFlagControl) m |= KOVA_DESKTOP_MOD_CTRL;
    if (flags & NSEventModifierFlagOption)  m |= KOVA_DESKTOP_MOD_ALT;
    if (flags & NSEventModifierFlagCommand) m |= KOVA_DESKTOP_MOD_SUPER;
    return m;
}

static uint32_t map_special_key(uint32_t ch) {
    switch (ch) {
        case '\r': case '\n': case NSEnterCharacter: return 0x110000u;
        case '\t': case NSBackTabCharacter: return 0x110001u;
        case 27: return 0x110002u;
        case NSBackspaceCharacter: case NSDeleteCharacter: return 0x110003u;
        case NSDeleteFunctionKey: return 0x110004u;
        case NSInsertFunctionKey: return 0x110005u;
        case NSHomeFunctionKey: return 0x110006u;
        case NSEndFunctionKey: return 0x110007u;
        case NSPageUpFunctionKey: return 0x110008u;
        case NSPageDownFunctionKey: return 0x110009u;
        case NSLeftArrowFunctionKey: return 0x11000au;
        case NSRightArrowFunctionKey: return 0x11000bu;
        case NSUpArrowFunctionKey: return 0x11000cu;
        case NSDownArrowFunctionKey: return 0x11000du;
        default:
            if (ch >= NSF1FunctionKey && ch <= NSF12FunctionKey) {
                return 0x110010u + (ch - NSF1FunctionKey);
            }
            return 0u;
    }
}

@interface KovaV2TerminalView : NSView <NSTextInputClient, NSWindowDelegate> {
@public
    kova_desktop_event_t events[KOVA_DESKTOP_EV_CAP];
    uint32_t head;
    uint32_t tail;
    uint32_t width_px;
    uint32_t height_px;
    CGFloat backing_scale;
    BOOL resize_pending;
    BOOL close_requested;
    NSImage* frame_image;
    uint8_t* last_rgba;
    uint32_t last_w;
    uint32_t last_h;
    NSRect ime_caret_rect;
    NSString* marked_text;
    NSRange marked_sel;
    BOOL text_handled_in_key;
}
- (void)enqueueEvent:(kova_desktop_event_t)ev;
- (void)refreshBackingSize;
@end

@implementation KovaV2TerminalView

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }

- (void)enqueueEvent:(kova_desktop_event_t)ev {
    uint32_t next = (tail + 1u) % KOVA_DESKTOP_EV_CAP;
    if (next == head) head = (head + 1u) % KOVA_DESKTOP_EV_CAP;
    events[tail] = ev;
    tail = next;
}

- (void)refreshBackingSize {
    CGFloat scale = self.window.backingScaleFactor;
    if (scale <= 0.0) scale = NSScreen.mainScreen.backingScaleFactor;
    if (scale <= 0.0) scale = 1.0;
    NSRect backing = [self convertRectToBacking:self.bounds];
    uint32_t w = (uint32_t)fmax(1.0, round(backing.size.width));
    uint32_t h = (uint32_t)fmax(1.0, round(backing.size.height));
    if (w != width_px || h != height_px || fabs(scale - backing_scale) > 0.01) {
        width_px = w;
        height_px = h;
        backing_scale = scale;
        resize_pending = YES;
        kova_desktop_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = KOVA_DESKTOP_EV_RESIZE;
        ev.width_px = w;
        ev.height_px = h;
        ev.scale = (float)scale;
        [self enqueueEvent:ev];
    }
}

- (void)setFrameSize:(NSSize)newSize {
    [super setFrameSize:newSize];
    [self refreshBackingSize];
}

- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    [self refreshBackingSize];
}

- (void)windowWillClose:(NSNotification*)note {
    (void)note;
    close_requested = YES;
    kova_desktop_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = KOVA_DESKTOP_EV_CLOSE;
    [self enqueueEvent:ev];
}

- (void)windowDidBecomeKey:(NSNotification*)note {
    (void)note;
    kova_desktop_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = KOVA_DESKTOP_EV_FOCUS;
    ev.delta_x = 1;
    [self enqueueEvent:ev];
}

- (void)windowDidResignKey:(NSNotification*)note {
    (void)note;
    kova_desktop_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = KOVA_DESKTOP_EV_FOCUS;
    ev.delta_x = 0;
    [self enqueueEvent:ev];
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [[NSColor colorWithSRGBRed:0.05 green:0.067 blue:0.09 alpha:1.0] setFill];
    NSRectFill(self.bounds);
    if (frame_image) {
        [frame_image drawInRect:self.bounds
                       fromRect:NSZeroRect
                      operation:NSCompositingOperationCopy
                       fraction:1.0
                 respectFlipped:YES
                          hints:nil];
    }
}

- (void)keyDown:(NSEvent*)event {
    uint32_t mods = map_cocoa_mods(event.modifierFlags);
    NSString* chars = event.charactersIgnoringModifiers;
    uint32_t ch = (chars.length > 0) ? [chars characterAtIndex:0] : 0u;
    uint32_t special = map_special_key(ch);

    if (special != 0u || (mods & (KOVA_DESKTOP_MOD_CTRL | KOVA_DESKTOP_MOD_SUPER | KOVA_DESKTOP_MOD_ALT))) {
        kova_desktop_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = KOVA_DESKTOP_EV_KEYDOWN;
        ev.key_code = special != 0u ? special : ch;
        ev.mods = mods;
        [self enqueueEvent:ev];
        return;
    }

    text_handled_in_key = NO;
    [self interpretKeyEvents:@[event]];
    if (!text_handled_in_key && event.characters.length > 0) {
        const char* utf8 = event.characters.UTF8String;
        if (utf8 && utf8[0] != '\0') {
            size_t n = strlen(utf8);
            if (n > sizeof(((kova_desktop_event_t*)0)->utf8_bytes)) {
                n = sizeof(((kova_desktop_event_t*)0)->utf8_bytes);
            }
            kova_desktop_event_t ev;
            memset(&ev, 0, sizeof(ev));
            ev.kind = KOVA_DESKTOP_EV_TEXT;
            ev.mods = mods;
            ev.utf8_len = (uint32_t)n;
            memcpy(ev.utf8_bytes, utf8, n);
            [self enqueueEvent:ev];
        }
    }
}

- (void)scrollWheel:(NSEvent*)event {
    kova_desktop_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = KOVA_DESKTOP_EV_WHEEL;
    ev.mods = map_cocoa_mods(event.modifierFlags);
    ev.delta_x = (int32_t)llround(event.scrollingDeltaX);
    ev.delta_y = (int32_t)llround(event.scrollingDeltaY);
    [self enqueueEvent:ev];
}

/* NSTextInputClient */
- (void)insertText:(id)string replacementRange:(NSRange)replacementRange {
    (void)replacementRange;
    NSString* s = [string isKindOfClass:[NSAttributedString class]] ? [(NSAttributedString*)string string] : (NSString*)string;
    marked_text = nil;
    marked_sel = NSMakeRange(NSNotFound, 0);
    if (!s || s.length == 0) return;
    const char* utf8 = s.UTF8String;
    if (!utf8 || utf8[0] == '\0') return;
    size_t n = strlen(utf8);
    if (n > sizeof(((kova_desktop_event_t*)0)->utf8_bytes)) {
        n = sizeof(((kova_desktop_event_t*)0)->utf8_bytes);
    }
    kova_desktop_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = KOVA_DESKTOP_EV_TEXT;
    ev.utf8_len = (uint32_t)n;
    memcpy(ev.utf8_bytes, utf8, n);
    [self enqueueEvent:ev];
    text_handled_in_key = YES;
}

- (void)setMarkedText:(id)string selectedRange:(NSRange)selectedRange replacementRange:(NSRange)replacementRange {
    (void)replacementRange;
    NSString* s = [string isKindOfClass:[NSAttributedString class]] ? [(NSAttributedString*)string string] : (NSString*)string;
    marked_text = (s.length > 0) ? [s copy] : nil;
    marked_sel = selectedRange;
    text_handled_in_key = YES;
}

- (void)unmarkText {
    marked_text = nil;
    marked_sel = NSMakeRange(NSNotFound, 0);
}

- (NSRange)selectedRange { return NSMakeRange(NSNotFound, 0); }
- (NSRange)markedRange { return marked_text ? NSMakeRange(0, marked_text.length) : NSMakeRange(NSNotFound, 0); }
- (BOOL)hasMarkedText { return marked_text != nil && marked_text.length > 0; }
- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)range actualRange:(NSRangePointer)actualRange {
    (void)range; (void)actualRange; return nil;
}
- (NSArray<NSAttributedStringKey>*)validAttributesForMarkedText { return @[]; }
- (NSRect)firstRectForCharacterRange:(NSRange)range actualRange:(NSRangePointer)actualRange {
    (void)range; (void)actualRange;
    if (!self.window) return NSZeroRect;
    NSRect view_rect = [self convertRect:ime_caret_rect toView:nil];
    return [self.window convertRectToScreen:view_rect];
}
- (NSUInteger)characterIndexForPoint:(NSPoint)point { (void)point; return NSNotFound; }
- (void)doCommandBySelector:(SEL)selector { (void)selector; }

- (void)dealloc {
    free(last_rgba);
    last_rgba = NULL;
}

@end

struct kova_desktop_window {
    NSWindow* window;
    KovaV2TerminalView* view;
};

bool kova_desktop_window_supported(void) {
    return true;
}

kova_desktop_window_t* kova_desktop_window_create(const uint8_t* title_utf8, size_t title_len,
                                                  uint32_t width_px, uint32_t height_px) {
    if (width_px == 0) width_px = 960;
    if (height_px == 0) height_px = 600;
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];

        NSString* title = @"Kova Terminal v2";
        if (title_utf8 && title_len > 0) {
            NSString* parsed = [[NSString alloc] initWithBytes:title_utf8 length:title_len encoding:NSUTF8StringEncoding];
            if (parsed.length > 0) title = parsed;
        }

        NSRect frame = NSMakeRect(120, 120, (CGFloat)width_px, (CGFloat)height_px);
        NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                  NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
        NSWindow* window = [[NSWindow alloc] initWithContentRect:frame
                                                       styleMask:style
                                                         backing:NSBackingStoreBuffered
                                                           defer:NO];
        if (!window) return NULL;
        [window setTitle:title];
        [window setReleasedWhenClosed:NO];

        KovaV2TerminalView* view = [[KovaV2TerminalView alloc] initWithFrame:NSMakeRect(0, 0, (CGFloat)width_px, (CGFloat)height_px)];
        view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        [window setContentView:view];
        [window setDelegate:view];
        [window makeFirstResponder:view];
        [window center];
        [window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        [view refreshBackingSize];

        kova_desktop_window_t* handle = (kova_desktop_window_t*)calloc(1, sizeof(kova_desktop_window_t));
        if (!handle) {
            [window close];
            return NULL;
        }
        handle->window = window;
        handle->view = view;
        return handle;
    }
}

void kova_desktop_window_destroy(kova_desktop_window_t* win) {
    if (!win) return;
    @autoreleasepool {
        if (win->window) {
            [win->window setDelegate:nil];
            [win->window orderOut:nil];
            [win->window close];
            win->window = nil;
        }
        win->view = nil;
        free(win);
    }
}

void kova_desktop_window_set_title(kova_desktop_window_t* win, const uint8_t* title_utf8, size_t title_len) {
    if (!win || !win->window || !title_utf8 || title_len == 0) return;
    @autoreleasepool {
        NSString* title = [[NSString alloc] initWithBytes:title_utf8 length:title_len encoding:NSUTF8StringEncoding];
        if (title.length > 0) [win->window setTitle:title];
    }
}

bool kova_desktop_window_wait_events(kova_desktop_window_t* win, uint32_t timeout_ms) {
    if (!win || !win->view) return false;
    @autoreleasepool {
        KovaV2TerminalView* view = win->view;
        BOOL has_queued = (view->head != view->tail) || view->resize_pending;
        NSDate* deadline = (has_queued || timeout_ms == 0)
            ? NSDate.distantPast
            : [NSDate dateWithTimeIntervalSinceNow:(double)timeout_ms / 1000.0];
        for (unsigned i = 0; i < KOVA_DESKTOP_EV_CAP && !view->close_requested; ++i) {
            NSEvent* ev = [NSApp nextEventMatchingMask:NSEventMaskAny
                                             untilDate:deadline
                                                inMode:NSDefaultRunLoopMode
                                               dequeue:YES];
            if (!ev) break;
            [NSApp sendEvent:ev];
            deadline = NSDate.distantPast;
        }
        [NSApp updateWindows];
        return !view->close_requested;
    }
}

bool kova_desktop_window_poll_event(kova_desktop_window_t* win, kova_desktop_event_t* out_ev) {
    if (!win || !win->view || !out_ev) return false;
    KovaV2TerminalView* view = win->view;
    if (view->head == view->tail) return false;
    *out_ev = view->events[view->head];
    view->head = (view->head + 1u) % KOVA_DESKTOP_EV_CAP;
    return true;
}

bool kova_desktop_window_poll_resize(kova_desktop_window_t* win, uint32_t* out_w, uint32_t* out_h, float* out_scale) {
    if (!win || !win->view) return false;
    KovaV2TerminalView* view = win->view;
    if (out_w) *out_w = view->width_px;
    if (out_h) *out_h = view->height_px;
    if (out_scale) *out_scale = (float)(view->backing_scale > 0.0 ? view->backing_scale : 1.0);
    bool pending = view->resize_pending;
    view->resize_pending = NO;
    return pending;
}

bool kova_desktop_window_present_rgba(kova_desktop_window_t* win, const uint8_t* rgba,
                                      uint32_t width_px, uint32_t height_px) {
    if (!win || !win->view || !rgba || width_px == 0 || height_px == 0) return false;
    if ((uint64_t)width_px > (uint64_t)LONG_MAX / 4u / (uint64_t)height_px) return false;
    @autoreleasepool {
        size_t stride = (size_t)width_px * 4u;
        size_t bytes = stride * (size_t)height_px;
        CFDataRef data = CFDataCreate(kCFAllocatorDefault, rgba, (CFIndex)bytes);
        if (!data) return false;
        CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
        CFRelease(data);
        if (!provider) return false;

        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGImageRef img = cs ? CGImageCreate(
            width_px, height_px, 8, 32, stride, cs,
            kCGBitmapByteOrder32Big | kCGImageAlphaPremultipliedLast,
            provider, NULL, false, kCGRenderingIntentDefault
        ) : NULL;
        if (cs) CGColorSpaceRelease(cs);
        CGDataProviderRelease(provider);
        if (!img) return false;

        KovaV2TerminalView* view = win->view;
        view->frame_image = [[NSImage alloc] initWithCGImage:img size:NSMakeSize(width_px, height_px)];
        CGImageRelease(img);

        uint8_t* copy = (uint8_t*)malloc(bytes);
        if (copy) {
            memcpy(copy, rgba, bytes);
            free(view->last_rgba);
            view->last_rgba = copy;
            view->last_w = width_px;
            view->last_h = height_px;
        }
        view.needsDisplay = YES;
        [view displayIfNeeded];
        return true;
    }
}

void kova_desktop_window_set_ime_caret_rect(kova_desktop_window_t* win, float x, float y, float w, float h) {
    if (!win || !win->view) return;
    win->view->ime_caret_rect = NSMakeRect(x, y, w, h);
}

bool kova_desktop_window_capture_png(kova_desktop_window_t* win, const uint8_t* path_utf8, size_t path_len) {
    if (!win || !win->view || !win->view->last_rgba) return false;
    return write_rgba_png(win->view->last_rgba, win->view->last_w, win->view->last_h, path_utf8, path_len);
}

/* ==========================================================================
 * 3. Clock, Sleep, and Shell PTY Helpers
 * ========================================================================== */

uint64_t kova_desktop_monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

void kova_desktop_sleep_ms(uint32_t ms) {
    if (ms == 0) return;
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    nanosleep(&ts, NULL);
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
        const char* env_shell = getenv("SHELL");
        const char* fallback = (env_shell && env_shell[0] != '\0') ? env_shell : "/bin/sh";
        shell = strdup(fallback);
        if (!shell) return NULL;
    }

    char* cmd = NULL;
    const char* argv[4];
    argv[0] = shell;
    if (cmd_utf8 && cmd_len > 0) {
        cmd = (char*)calloc(1, cmd_len + 1);
        if (!cmd) {
            free(shell);
            return NULL;
        }
        memcpy(cmd, cmd_utf8, cmd_len);
        argv[1] = "-c";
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
