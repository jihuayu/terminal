/*
 * Ultra-Thin Layer 4 Native macOS Window + IOSurface Presentation + NSTextInputClient Shell.
 *
 * ZERO CoreGraphics drawing, ZERO CoreText font/text rendering, ZERO glyph rasterization!
 * 100% of rendering & text shaping lives in `deps/kova-ui/src/pal/` (`render_pal.cpp`,
 * `render_pal_cg.mm`, `text_pal_coretext.mm`). This file ONLY manages:
 *   - AppKit NSWindow & NSView (<NSTextInputClient, NSWindowDelegate>)
 *   - Zero-copy IOSurface backing presentation on CALayer.contents
 *   - Native keyboard / IME markedText+insertText / mouse / wheel / resize event queue
 *   - Minimal OS clipboard, monotonic clock, git branch & ImageIO PNG export
 */

#import <Cocoa/Cocoa.h>
#import <IOSurface/IOSurface.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include "kova/pal/kova_window_shell.h"

#include <limits.h>
#include <math.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { KOVA_WIN_EV_CAP = 512 };

typedef struct kova_ev_ring {
    kova_win_event_c_t items[KOVA_WIN_EV_CAP];
    uint32_t head;
    uint32_t tail;
} kova_ev_ring_t;

static void ring_push(kova_ev_ring_t* q, const kova_win_event_c_t* ev) {
    uint32_t next = (q->tail + 1u) % KOVA_WIN_EV_CAP;
    if (next == q->head) q->head = (q->head + 1u) % KOVA_WIN_EV_CAP;
    q->items[q->tail] = *ev;
    q->tail = next;
}

static bool ring_pop(kova_ev_ring_t* q, kova_win_event_c_t* out) {
    if (q->head == q->tail) return false;
    *out = q->items[q->head];
    q->head = (q->head + 1u) % KOVA_WIN_EV_CAP;
    return true;
}

static uint32_t translate_mods(NSEventModifierFlags f) {
    uint32_t m = 0;
    if (f & NSEventModifierFlagShift)   m |= KOVA_WIN_MOD_SHIFT;
    if (f & NSEventModifierFlagControl) m |= KOVA_WIN_MOD_CTRL;
    if (f & NSEventModifierFlagOption)  m |= KOVA_WIN_MOD_ALT;
    if (f & NSEventModifierFlagCommand) m |= KOVA_WIN_MOD_SUPER;
    return m;
}

static uint32_t translate_vkey(NSEvent* event) {
    switch (event.keyCode) {
        case 36: case 76: return KOVA_WIN_VKEY_ENTER;
        case 48: return KOVA_WIN_VKEY_TAB;
        case 53: return KOVA_WIN_VKEY_ESC;
        case 51: return KOVA_WIN_VKEY_BACKSPACE;
        case 117: return KOVA_WIN_VKEY_DELETE;
        case 115: return KOVA_WIN_VKEY_HOME;
        case 119: return KOVA_WIN_VKEY_END;
        case 116: return KOVA_WIN_VKEY_PAGE_UP;
        case 121: return KOVA_WIN_VKEY_PAGE_DOWN;
        case 123: return KOVA_WIN_VKEY_LEFT;
        case 124: return KOVA_WIN_VKEY_RIGHT;
        case 126: return KOVA_WIN_VKEY_UP;
        case 125: return KOVA_WIN_VKEY_DOWN;
        default: break;
    }
    NSString* chars = event.charactersIgnoringModifiers;
    if (chars.length > 0) {
        unichar ch = [chars characterAtIndex:0];
        if (ch >= 0x20 && ch <= 0x7e) return (uint32_t)ch;
    }
    return 0;
}

@interface KovaTerminalSurfaceView : NSView <NSTextInputClient, NSWindowDelegate>
@property (nonatomic, assign) kova_win_shell_t* owner;
@property (nonatomic, strong) NSMutableString* markedStr;
@property (nonatomic, assign) NSRange markedSel;
@property (nonatomic, assign) NSRect imeCaret;
@property (nonatomic, assign) BOOL handledByIme;
@end

struct kova_win_shell {
    NSWindow* window = nil;
    KovaTerminalSurfaceView* view = nil;
    kova_ev_ring_t queue = {};
    IOSurfaceRef surfaces[2] = {NULL, NULL};
    uint32_t surf_idx = 0;
    uint32_t surf_w = 0;
    uint32_t surf_h = 0;
    uint32_t width_px = 0;
    uint32_t height_px = 0;
    float scale = 1.0f;
    bool resize_pending = false;
    bool closed = false;
};

static size_t clamp_utf8_len(const char* s, size_t n, size_t cap) {
    if (n <= cap) return n;
    size_t len = cap;
    while (len > 0 && ((uint8_t)s[len] & 0xc0u) == 0x80u) len--;
    return len;
}

static void push_utf8_event(kova_win_shell_t* win, uint32_t kind, NSString* str, uint32_t preedit_cursor) {
    if (!win) return;
    const char* utf8 = str ? str.UTF8String : "";
    size_t raw_len = utf8 ? strlen(utf8) : 0;
    size_t len = clamp_utf8_len(utf8, raw_len, sizeof(((kova_win_event_c_t*)0)->utf8_bytes));
    if (preedit_cursor > (uint32_t)len) preedit_cursor = (uint32_t)len;
    kova_win_event_c_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = kind;
    ev.utf8_len = (uint32_t)len;
    ev.preedit_cursor = preedit_cursor;
    if (len > 0) memcpy(ev.utf8_bytes, utf8, len);
    ring_push(&win->queue, &ev);
}

@implementation KovaTerminalSurfaceView

- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)wantsUpdateLayer { return YES; }

- (void)pushMouse:(uint32_t)kind event:(NSEvent*)event button:(uint32_t)btn {
    if (!self.owner) return;
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    kova_win_event_c_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = kind;
    ev.mods = translate_mods(event.modifierFlags);
    ev.mouse_x = (float)p.x;
    ev.mouse_y = (float)p.y;
    ev.mouse_button = btn;
    ev.click_count = (uint32_t)event.clickCount;
    ring_push(&self.owner->queue, &ev);
}

- (void)mouseDown:(NSEvent*)e { [self.window makeFirstResponder:self]; [self pushMouse:KOVA_WIN_EV_MOUSE_DOWN event:e button:0]; }
- (void)mouseUp:(NSEvent*)e   { [self pushMouse:KOVA_WIN_EV_MOUSE_UP event:e button:0]; }
- (void)rightMouseDown:(NSEvent*)e { [self pushMouse:KOVA_WIN_EV_MOUSE_DOWN event:e button:1]; }
- (void)mouseMoved:(NSEvent*)e { [self pushMouse:KOVA_WIN_EV_MOUSE_MOVE event:e button:0]; }
- (void)mouseDragged:(NSEvent*)e { [self pushMouse:KOVA_WIN_EV_MOUSE_MOVE event:e button:0]; }

- (void)scrollWheel:(NSEvent*)event {
    if (!self.owner) return;
    kova_win_event_c_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = KOVA_WIN_EV_WHEEL;
    ev.mods = translate_mods(event.modifierFlags);
    ev.delta_x = (int32_t)llround(event.scrollingDeltaX);
    ev.delta_y = (int32_t)llround(event.scrollingDeltaY);
    ring_push(&self.owner->queue, &ev);
}

- (void)keyDown:(NSEvent*)event {
    if (!self.owner) return;
    uint32_t mods = translate_mods(event.modifierFlags);
    uint32_t vkey = translate_vkey(event);
    bool bypass_ime = ((mods & (KOVA_WIN_MOD_CTRL | KOVA_WIN_MOD_SUPER)) != 0) &&
                      self.markedStr.length == 0;
    if (!bypass_ime) {
        self.handledByIme = NO;
        [self interpretKeyEvents:@[event]];
        if (self.handledByIme) return;
    }
    if (vkey != 0) {
        kova_win_event_c_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = KOVA_WIN_EV_KEYDOWN;
        ev.key_code = vkey;
        ev.mods = mods;
        ring_push(&self.owner->queue, &ev);
    }
}

/* NSTextInputClient — real Chinese/Japanese/Korean IME preedit & commit */
- (void)insertText:(id)string replacementRange:(NSRange)replacementRange {
    (void)replacementRange;
    NSString* plain = [string isKindOfClass:[NSAttributedString class]]
        ? [(NSAttributedString*)string string] : (NSString*)string;
    [self.markedStr setString:@""];
    self.markedSel = NSMakeRange(0, 0);
    push_utf8_event(self.owner, KOVA_WIN_EV_IME_PREEDIT, @"", 0);
    if (plain.length > 0) {
        push_utf8_event(self.owner, KOVA_WIN_EV_TEXT, plain, 0);
        self.handledByIme = YES;
    }
}

- (void)setMarkedText:(id)string selectedRange:(NSRange)selectedRange replacementRange:(NSRange)replacementRange {
    (void)replacementRange;
    NSString* plain = [string isKindOfClass:[NSAttributedString class]]
        ? [(NSAttributedString*)string string] : (NSString*)string;
    [self.markedStr setString:plain ?: @""];
    self.markedSel = selectedRange;
    NSUInteger prefix_u16 = selectedRange.location <= self.markedStr.length ? selectedRange.location : self.markedStr.length;
    NSString* prefix = [self.markedStr substringToIndex:prefix_u16];
    uint32_t cursor_utf8 = (uint32_t)strlen(prefix.UTF8String ?: "");
    push_utf8_event(self.owner, KOVA_WIN_EV_IME_PREEDIT, self.markedStr, cursor_utf8);
    self.handledByIme = YES;
}

- (void)unmarkText {
    if (self.markedStr.length > 0) self.handledByIme = YES;
    [self.markedStr setString:@""];
    self.markedSel = NSMakeRange(0, 0);
    push_utf8_event(self.owner, KOVA_WIN_EV_IME_PREEDIT, @"", 0);
}

- (void)doCommandBySelector:(SEL)selector { (void)selector; }
- (NSRange)selectedRange { return NSMakeRange(0, 0); }
- (NSRange)markedRange { return self.markedStr.length > 0 ? NSMakeRange(0, self.markedStr.length) : NSMakeRange(NSNotFound, 0); }
- (BOOL)hasMarkedText { return self.markedStr.length > 0; }
- (NSArray<NSAttributedStringKey>*)validAttributesForMarkedText { return @[]; }
- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)r actualRange:(NSRangePointer)a { (void)r; (void)a; return nil; }
- (NSUInteger)characterIndexForPoint:(NSPoint)p { (void)p; return 0; }

- (NSRect)firstRectForCharacterRange:(NSRange)r actualRange:(NSRangePointer)a {
    (void)r; if (a) *a = NSMakeRange(0, 0);
    if (!self.window) return NSZeroRect;
    NSRect win_r = [self convertRect:self.imeCaret toView:nil];
    return [self.window convertRectToScreen:win_r];
}

/* NSWindowDelegate */
- (void)recordResize {
    if (!self.owner || !self.window) return;
    CGFloat sc = self.window.backingScaleFactor;
    if (sc <= 0.0) sc = 1.0;
    NSRect b = self.bounds;
    uint32_t w = (uint32_t)llround(b.size.width * sc);
    uint32_t h = (uint32_t)llround(b.size.height * sc);
    if (w == 0 || h == 0) return;
    self.owner->width_px = w;
    self.owner->height_px = h;
    self.owner->scale = (float)sc;
    self.owner->resize_pending = true;
    kova_win_event_c_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = KOVA_WIN_EV_RESIZE;
    ev.width_px = w;
    ev.height_px = h;
    ev.scale = (float)sc;
    ring_push(&self.owner->queue, &ev);
}

- (void)windowDidResize:(NSNotification*)n { (void)n; [self recordResize]; }
- (void)windowDidChangeBackingProperties:(NSNotification*)n { (void)n; [self recordResize]; }
- (BOOL)windowShouldClose:(NSWindow*)sender {
    (void)sender;
    if (self.owner) {
        self.owner->closed = true;
        kova_win_event_c_t ev; memset(&ev, 0, sizeof(ev)); ev.kind = KOVA_WIN_EV_CLOSE;
        ring_push(&self.owner->queue, &ev);
    }
    return YES;
}
@end

static bool ensure_iosurfaces(kova_win_shell_t* win, uint32_t w, uint32_t h) {
    if (w == 0 || h == 0 || w > 16384u || h > 16384u) return false;
    if (win->surfaces[0] && win->surfaces[1] && win->surf_w == w && win->surf_h == h) return true;
    for (int i = 0; i < 2; ++i) {
        if (win->surfaces[i]) { CFRelease(win->surfaces[i]); win->surfaces[i] = NULL; }
    }
    NSDictionary* props = @{
        (id)kIOSurfaceWidth: @(w),
        (id)kIOSurfaceHeight: @(h),
        (id)kIOSurfaceBytesPerElement: @(4),
        (id)kIOSurfaceBytesPerRow: @((uint64_t)w * 4ull),
        (id)kIOSurfacePixelFormat: @(kCVPixelFormatType_32BGRA),
    };
    for (int i = 0; i < 2; ++i) {
        win->surfaces[i] = IOSurfaceCreate((__bridge CFDictionaryRef)props);
        if (!win->surfaces[i]) {
            for (int j = 0; j < i; ++j) { CFRelease(win->surfaces[j]); win->surfaces[j] = NULL; }
            return false;
        }
    }
    win->surf_w = w;
    win->surf_h = h;
    win->surf_idx = 0;
    return true;
}

bool kova_win_supported(void) { return true; }

kova_win_shell_t* kova_win_create(const uint8_t* title_utf8, size_t title_len,
                                  uint32_t width_px, uint32_t height_px) {
    if (width_px == 0 || height_px == 0 || width_px > 16384u || height_px > 16384u) return NULL;
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        kova_win_shell_t* win = new (std::nothrow) kova_win_shell();
        if (!win) return NULL;

        CGFloat sc = NSScreen.mainScreen ? NSScreen.mainScreen.backingScaleFactor : 2.0;
        if (sc <= 0.0) sc = 1.0;
        NSRect rect = NSMakeRect(0, 0, (CGFloat)width_px / sc, (CGFloat)height_px / sc);
        NSWindowStyleMask mask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                 NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable |
                                 NSWindowStyleMaskFullSizeContentView;
        NSWindow* nsw = [[NSWindow alloc] initWithContentRect:rect
                                                    styleMask:mask
                                                      backing:NSBackingStoreBuffered
                                                        defer:NO];
        if (!nsw) { delete win; return NULL; }
        nsw.titlebarAppearsTransparent = YES;
        nsw.titleVisibility = NSWindowTitleHidden;
        nsw.releasedWhenClosed = NO;
        nsw.acceptsMouseMovedEvents = YES;
        if (title_utf8 && title_len > 0) {
            NSString* t = [[NSString alloc] initWithBytes:title_utf8 length:title_len encoding:NSUTF8StringEncoding];
            if (t) nsw.title = t;
        }
        KovaTerminalSurfaceView* view = [[KovaTerminalSurfaceView alloc] initWithFrame:rect];
        view.owner = win;
        view.markedStr = [NSMutableString string];
        view.wantsLayer = YES;
        view.layer.contentsGravity = kCAGravityResize;
        view.layer.contentsScale = sc;
        nsw.contentView = view;
        nsw.delegate = view;
        [nsw center];
        [nsw makeKeyAndOrderFront:nil];
        [nsw makeFirstResponder:view];
        [NSApp activateIgnoringOtherApps:YES];

        CGFloat actual_sc = nsw.backingScaleFactor > 0.0 ? nsw.backingScaleFactor : sc;
        NSRect b = view.bounds;
        win->window = nsw;
        win->view = view;
        win->width_px = (uint32_t)llround(b.size.width * actual_sc);
        win->height_px = (uint32_t)llround(b.size.height * actual_sc);
        win->scale = (float)actual_sc;
        win->resize_pending = true;
        return win;
    }
}

void kova_win_destroy(kova_win_shell_t* win) {
    if (!win) return;
    @autoreleasepool {
        if (win->view) win->view.owner = NULL;
        if (win->window) { win->window.delegate = nil; [win->window close]; win->window = nil; }
        win->view = nil;
        for (int i = 0; i < 2; ++i) {
            if (win->surfaces[i]) { CFRelease(win->surfaces[i]); win->surfaces[i] = NULL; }
        }
        delete win;
    }
}

void kova_win_set_title(kova_win_shell_t* win, const uint8_t* title_utf8, size_t title_len) {
    if (!win || !win->window || !title_utf8 || title_len == 0) return;
    @autoreleasepool {
        NSString* t = [[NSString alloc] initWithBytes:title_utf8 length:title_len encoding:NSUTF8StringEncoding];
        if (t) win->window.title = t;
    }
}

bool kova_win_wait_events(kova_win_shell_t* win, uint32_t timeout_ms) {
    if (!win) return false;
    @autoreleasepool {
        NSDate* limit = timeout_ms == 0
            ? [NSDate distantPast]
            : [NSDate dateWithTimeIntervalSinceNow:(double)timeout_ms / 1000.0];
        NSEvent* ev = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:limit inMode:NSDefaultRunLoopMode dequeue:YES];
        bool any = false;
        while (ev) {
            any = true;
            [NSApp sendEvent:ev];
            ev = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate distantPast] inMode:NSDefaultRunLoopMode dequeue:YES];
        }
        [NSApp updateWindows];
        return any || (win->queue.head != win->queue.tail);
    }
}

bool kova_win_poll_event(kova_win_shell_t* win, kova_win_event_c_t* out_ev) {
    if (!win || !out_ev) return false;
    return ring_pop(&win->queue, out_ev);
}

bool kova_win_poll_resize(kova_win_shell_t* win, uint32_t* out_w_px, uint32_t* out_h_px, float* out_scale) {
    if (!win || !win->resize_pending) return false;
    win->resize_pending = false;
    if (out_w_px) *out_w_px = win->width_px;
    if (out_h_px) *out_h_px = win->height_px;
    if (out_scale) *out_scale = win->scale;
    return true;
}

bool kova_win_present_rgba(kova_win_shell_t* win, const uint8_t* rgba, uint32_t width_px, uint32_t height_px) {
    if (!win || !win->view || !rgba || width_px == 0 || height_px == 0) return false;
    @autoreleasepool {
        if (!ensure_iosurfaces(win, width_px, height_px)) return false;
        win->surf_idx = 1u - win->surf_idx;
        IOSurfaceRef surf = win->surfaces[win->surf_idx];
        if (IOSurfaceLock(surf, 0, NULL) != kIOReturnSuccess) return false;
        uint8_t* dst = (uint8_t*)IOSurfaceGetBaseAddress(surf);
        size_t dst_stride = IOSurfaceGetBytesPerRow(surf);
        size_t src_stride = (size_t)width_px * 4u;
        if (!dst || dst_stride < src_stride) {
            IOSurfaceUnlock(surf, 0, NULL);
            return false;
        }
        for (uint32_t y = 0; y < height_px; ++y) {
            const uint8_t* sr = rgba + (size_t)y * src_stride;
            uint8_t* dr = dst + (size_t)y * dst_stride;
            for (uint32_t x = 0; x < width_px; ++x) {
                /* RGBA8 -> BGRA8 for IOSurface kCVPixelFormatType_32BGRA */
                dr[x * 4 + 0] = sr[x * 4 + 2];
                dr[x * 4 + 1] = sr[x * 4 + 1];
                dr[x * 4 + 2] = sr[x * 4 + 0];
                dr[x * 4 + 3] = sr[x * 4 + 3];
            }
        }
        IOSurfaceUnlock(surf, 0, NULL);
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        win->view.layer.contentsScale = win->scale;
        win->view.layer.contents = (__bridge id)surf;
        [CATransaction commit];
        return true;
    }
}

void kova_win_set_ime_caret_rect(kova_win_shell_t* win, float x, float y, float w, float h) {
    if (!win || !win->view) return;
    win->view.imeCaret = NSMakeRect(x, y, w > 1.0f ? w : 2.0f, h > 1.0f ? h : 16.0f);
}

bool kova_win_save_png_rgba(const uint8_t* rgba, uint32_t width_px, uint32_t height_px,
                            const uint8_t* path_utf8, size_t path_len) {
    if (!rgba || width_px == 0 || height_px == 0 || !path_utf8 || path_len == 0) return false;
    if ((uint64_t)width_px > (uint64_t)LONG_MAX / 4u / (uint64_t)height_px) return false;
    @autoreleasepool {
        NSString* path = [[NSString alloc] initWithBytes:path_utf8 length:path_len encoding:NSUTF8StringEncoding];
        if (!path || path.length == 0) return false;
        NSString* parent = [path stringByDeletingLastPathComponent];
        if (parent.length > 0) {
            [[NSFileManager defaultManager] createDirectoryAtPath:parent
                                      withIntermediateDirectories:YES attributes:nil error:nil];
        }
        size_t stride = (size_t)width_px * 4u;
        CFDataRef data = CFDataCreate(kCFAllocatorDefault, rgba, (CFIndex)(stride * (size_t)height_px));
        if (!data) return false;
        CGDataProviderRef prov = CGDataProviderCreateWithCFData(data);
        CFRelease(data);
        if (!prov) return false;
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGImageRef img = cs ? CGImageCreate(
            width_px, height_px, 8, 32, stride, cs,
            (CGBitmapInfo)kCGBitmapByteOrder32Big | (CGBitmapInfo)kCGImageAlphaLast, prov, NULL, false, kCGRenderingIntentDefault
        ) : NULL;
        if (cs) CGColorSpaceRelease(cs);
        CGDataProviderRelease(prov);
        if (!img) return false;
        NSURL* url = [NSURL fileURLWithPath:path];
        CGImageDestinationRef dst = CGImageDestinationCreateWithURL(
            (__bridge CFURLRef)url, (__bridge CFStringRef)UTTypePNG.identifier, 1, NULL);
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

uint64_t kova_win_monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

uint64_t kova_win_monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void kova_win_sleep_ms(uint32_t ms) { usleep((useconds_t)ms * 1000u); }

size_t kova_win_get_cwd(uint8_t* out_buf, size_t cap) {
    if (!out_buf || cap == 0) return 0;
    char tmp[PATH_MAX];
    if (!getcwd(tmp, sizeof(tmp))) return 0;
    size_t n = clamp_utf8_len(tmp, strlen(tmp), cap);
    memcpy(out_buf, tmp, n);
    return n;
}

static size_t read_git_head_file(const char* head_path, uint8_t* out_buf, size_t cap) {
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
    size_t plen = clamp_utf8_len(p, strlen(p), cap);
    memcpy(out_buf, p, plen);
    return plen;
}

size_t kova_win_get_git_branch(const uint8_t* cwd_utf8, size_t cwd_len, uint8_t* out_buf, size_t cap) {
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
                return read_git_head_file(head, out_buf, cap);
            }
            if (S_ISREG(st.st_mode)) {
                /* Linked git worktree: `.git` is a file containing `gitdir: <path>` */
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
                        char head[PATH_MAX + 32];
                        if (gdir[0] == '/') {
                            snprintf(head, sizeof(head), "%s/HEAD", gdir);
                        } else {
                            snprintf(head, sizeof(head), "%s/%s/HEAD", cur, gdir);
                        }
                        return read_git_head_file(head, out_buf, cap);
                    }
                }
            }
        }
        char* slash = strrchr(cur, '/');
        if (!slash || slash == cur) break;
        *slash = '\0';
    }
    return 0;
}

void kova_win_clipboard_copy(const uint8_t* utf8, size_t len) {
    if (!utf8 || len == 0) return;
    @autoreleasepool {
        NSString* s = [[NSString alloc] initWithBytes:utf8 length:len encoding:NSUTF8StringEncoding];
        if (!s) return;
        NSPasteboard* pb = [NSPasteboard generalPasteboard];
        [pb clearContents];
        [pb setString:s forType:NSPasteboardTypeString];
    }
}

size_t kova_win_clipboard_paste(uint8_t* out_buf, size_t cap) {
    if (!out_buf || cap == 0) return 0;
    @autoreleasepool {
        NSString* s = [[NSPasteboard generalPasteboard] stringForType:NSPasteboardTypeString];
        if (!s || s.length == 0) return 0;
        const char* utf8 = s.UTF8String;
        if (!utf8) return 0;
        size_t n = clamp_utf8_len(utf8, strlen(utf8), cap);
        memcpy(out_buf, utf8, n);
        return n;
    }
}

size_t kova_win_find_shell_integration_dir(uint8_t* out_buf, size_t cap) {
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
    return 0;
}
