// Compile the private view in this test target to exercise AppKit callbacks
// without adding test hooks to the desktop window C ABI.
#import "../../cmd/kova_terminal/desktop_host_pal_macos.m"

typedef struct kova_vt_session kova_vt_session_t;
typedef struct {
    uint32_t key_code;
    uint32_t shifted_key;
    uint32_t base_layout_key;
    uint32_t associated_text_cp;
    uint8_t modifiers;
    uint8_t event_type;
} kova_kitty_key_event_c_t;
extern kova_vt_session_t *kova_vt_session_create(uint32_t cols, uint32_t rows);
extern void kova_vt_session_destroy(kova_vt_session_t *session);
extern bool kova_vt_session_feed(kova_vt_session_t *session, const uint8_t *bytes, size_t len);
extern size_t kova_vt_session_encode_kitty_key(const kova_vt_session_t *session,
                                               const kova_kitty_key_event_c_t *ev,
                                               uint8_t *out_bytes,
                                               size_t buf_cap);

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

@interface TestTerminalView : KovaTerminalView
@property(nonatomic) BOOL consumeKey;
@property(nonatomic) BOOL displayInvalidated;
@end

// Supply a fixed layout translation so Shift+1 is independent of the input
// source selected on the machine running CTest.
@interface ShiftedDigitEvent : NSObject
@end

@implementation ShiftedDigitEvent
- (NSString *)characters { return @"!"; }
- (NSString *)charactersIgnoringModifiers { return @"!"; }
- (NSString *)charactersByApplyingModifiers:(NSEventModifierFlags)flags {
    CHECK(flags == 0);
    return @"1";
}
- (NSEventModifierFlags)modifierFlags { return NSEventModifierFlagShift; }
- (BOOL)isARepeat { return NO; }
- (unsigned short)keyCode { return 18; }
@end

@implementation TestTerminalView
- (void)setNeedsDisplay:(BOOL)flag {
    [super setNeedsDisplay:flag];
    self.displayInvalidated = flag;
}

- (void)interpretKeyEvents:(NSArray<NSEvent *> *)keyEvents {
    if (!self.consumeKey) {
        [self insertText:keyEvents.firstObject.characters replacementRange:NSMakeRange(NSNotFound, 0)];
    }
}
@end

static NSEvent *key_event(NSEventType type, unsigned short code, NSString *characters,
                          NSEventModifierFlags flags, BOOL repeat) {
    return [NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:flags timestamp:0
                       windowNumber:0 context:nil characters:characters charactersIgnoringModifiers:characters
                          isARepeat:repeat keyCode:code];
}

static kova_term_event_t next_event(KovaTerminalView *view) {
    CHECK(view->eventHead != view->eventTail);
    kova_term_event_t event = view->events[view->eventHead];
    view->eventHead = (view->eventHead + 1) % EVENT_QUEUE_SIZE;
    return event;
}

static void test_key_releases(void) {
    TestTerminalView *view = [[TestTerminalView alloc] initWithFrame:NSMakeRect(0, 0, 160, 100)];
    NSEvent *down = key_event(NSEventTypeKeyDown, 0, @"a", 0, NO);
    NSEvent *up = key_event(NSEventTypeKeyUp, 0, @"a", NSEventModifierFlagShift, NO);
    NSEvent *repeat = key_event(NSEventTypeKeyDown, 0, @"a", 0, YES);
    [view keyDown:down];
    [view keyDown:repeat];
    [view keyUp:up];
    [view keyUp:up];
    kova_term_event_t press = next_event(view);
    CHECK(press.kind == KEYDOWN && press.a == 'a' && press.b == 1);
    CHECK(next_event(view).b == 2);
    kova_term_event_t release = next_event(view);
    CHECK(release.kind == KEYDOWN && release.a == 'a' && release.b == 3);
    CHECK((release.c >> 8) == (press.c >> 8) && (release.c & 0xff) == MOD_SHIFT);
    CHECK(view->eventHead == view->eventTail);

    view.consumeKey = YES;
    [view keyDown:down];
    [view keyUp:up];
    CHECK(view->eventHead == view->eventTail);

    // Menu copy is synthetic and does not register a physical press.
    [view copy:nil];
    [view keyUp:key_event(NSEventTypeKeyUp, 8, @"c", NSEventModifierFlagCommand, NO)];
    CHECK(next_event(view).c == MOD_SUPER);
    CHECK(view->eventHead == view->eventTail);
}

static void test_focus_loss_key_release(void) {
    TestTerminalView *view = [[TestTerminalView alloc] initWithFrame:NSMakeRect(0, 0, 160, 100)];
    [view keyDown:key_event(NSEventTypeKeyDown, 0, @"a", 0, NO)];
    kova_term_event_t press = next_event(view);
    CHECK(press.kind == KEYDOWN && press.a == 'a' && press.b == KEY_PRESS);

    [view windowDidResignKey:[NSNotification notificationWithName:NSWindowDidResignKeyNotification object:nil]];
    kova_term_event_t release = next_event(view);
    CHECK(release.kind == KEYDOWN && release.a == press.a && release.b == KEY_RELEASE);
    CHECK(release.c == press.c && release.d == press.d);
    CHECK(next_event(view).kind == KEYS_RESET);

    kova_vt_session_t *vt = kova_vt_session_create(80, 24);
    CHECK(vt != NULL);
    const uint8_t kitty_mode[] = "\x1b[>15u";
    CHECK(kova_vt_session_feed(vt, kitty_mode, sizeof(kitty_mode) - 1));
    kova_kitty_key_event_c_t key = {
        .key_code = (uint32_t)release.a,
        .shifted_key = release.d,
        .event_type = (uint8_t)release.b,
    };
    uint8_t output[64];
    const char expected[] = "\x1b[97;1:3u";
    size_t written = kova_vt_session_encode_kitty_key(vt, &key, output, sizeof(output));
    CHECK(written == sizeof(expected) - 1 && memcmp(output, expected, written) == 0);
    kova_vt_session_destroy(vt);

    [view keyDown:key_event(NSEventTypeKeyDown, 0, @"a", 0, YES)];
    [view keyUp:key_event(NSEventTypeKeyUp, 0, @"a", 0, NO)];
    CHECK(view->eventHead == view->eventTail);
}

static void test_shifted_punctuation(void) {
    TestTerminalView *view = [[TestTerminalView alloc] initWithFrame:NSMakeRect(0, 0, 160, 100)];
    [view keyDown:(NSEvent *)[[ShiftedDigitEvent alloc] init]];
    kova_term_event_t press = next_event(view);
    CHECK(press.kind == KEYDOWN && press.a == '1' && press.b == 1 && press.d == '!');
    CHECK((press.c & 0xff) == MOD_SHIFT);
    [view keyUp:key_event(NSEventTypeKeyUp, 18, @"1", 0, NO)];
    kova_term_event_t release = next_event(view);
    CHECK(release.a == '1' && release.b == 3 && release.d == '!');
    CHECK(view->eventHead == view->eventTail);
}

static NSBitmapImageRep *render_view(KovaTerminalView *view) {
    NSInteger width = (NSInteger)(NSWidth(view.bounds) * view->backingScale);
    NSInteger height = (NSInteger)(NSHeight(view.bounds) * view->backingScale);
    NSBitmapImageRep *bitmap = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
        pixelsWide:width pixelsHigh:height bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO
        colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
    CGContextRef context = CGContextRetain([NSGraphicsContext graphicsContextWithBitmapImageRep:bitmap].CGContext);
    CHECK(context != NULL);
    CGContextTranslateCTM(context, 0, height);
    CGContextScaleCTM(context, view->backingScale, -view->backingScale);
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithCGContext:context flipped:YES]];
    [view drawRect:view.bounds];
    [NSGraphicsContext restoreGraphicsState];
    CGContextRelease(context);
    return bitmap;
}

static BOOL has_ink(NSBitmapImageRep *bitmap, NSColor *fill, NSColor *background, NSInteger x, NSInteger y) {
    for (NSInteger row = y + 1; row < y + 24; ++row) {
        for (NSInteger col = x + 1; col < x + 32; ++col) {
            NSColor *pixel = [bitmap colorAtX:col y:row];
            if (![pixel isEqual:fill] && ![pixel isEqual:background]) return YES;
        }
    }
    return NO;
}

static void test_inline_preedit(CGFloat scale, NSString *composition) {
    TestTerminalView *view = [[TestTerminalView alloc] initWithFrame:NSMakeRect(0, 0, 160, 100)];
    view->backingScale = scale;
    view->background = NSColor.magentaColor;
    NSRect caret = NSMakeRect(24, 36, 12, 24);
    NSRange noReplacement = NSMakeRange(NSNotFound, 0);
    [view setIMECaretPixels:caret];
    CHECK(NSEqualRects(view.imeCaretRectInView, NSMakeRect(24 / scale, 36 / scale, 12 / scale, 24 / scale)));
    NSBitmapImageRep *empty = render_view(view);
    NSColor *backgroundPixel = [empty colorAtX:24 y:36];

    view.displayInvalidated = NO;
    [view setMarkedText:composition selectedRange:NSMakeRange(0, 0) replacementRange:noReplacement];
    CHECK(view.displayInvalidated && view.hasMarkedText);
    NSBitmapImageRep *marked = render_view(view);
    NSColor *fill = [marked colorAtX:24 y:36];
    CHECK(![fill isEqual:backgroundPixel]);
    CHECK([[marked colorAtX:23 y:36] isEqual:backgroundPixel]);
    CHECK([[marked colorAtX:24 y:35] isEqual:backgroundPixel]);
    CHECK(has_ink(marked, fill, backgroundPixel, 24, 36));

    view.displayInvalidated = NO;
    [view setIMECaretPixels:NSOffsetRect(caret, 16, 30)];
    CHECK(view.displayInvalidated);
    NSBitmapImageRep *moved = render_view(view);
    CHECK([[moved colorAtX:24 y:36] isEqual:backgroundPixel]);
    CHECK([[moved colorAtX:40 y:66] isEqual:fill]);

    view.displayInvalidated = NO;
    [view unmarkText];
    CHECK(view.displayInvalidated && !view.hasMarkedText);
    CHECK([[render_view(view) colorAtX:40 y:66] isEqual:backgroundPixel]);

    [view setMarkedText:composition selectedRange:NSMakeRange(0, 0) replacementRange:noReplacement];
    view.displayInvalidated = NO;
    [view insertText:composition replacementRange:noReplacement];
    CHECK(view.displayInvalidated && !view.hasMarkedText);
    CHECK([view->commits isEqualToData:[composition dataUsingEncoding:NSUTF8StringEncoding]]);
    CHECK([[render_view(view) colorAtX:40 y:66] isEqual:backgroundPixel]);
}

int main(void) {
    @autoreleasepool {
        test_key_releases();
        test_focus_loss_key_release();
        test_shifted_punctuation();
        test_inline_preedit(1.0, @"中文");
        test_inline_preedit(2.0, @"日本語");
        test_inline_preedit(2.0, @"한글");
    }
    return EXIT_SUCCESS;
}
