/* AppKit implementation of the desktop window C ABI. AppKit runs on the
 * main thread, driven by the terminal's poll/wait loop. */
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct kova_term_window kova_term_window_t;

/* Keep this layout and the tags in sync with desktop_host_logic.kova. */
typedef struct {
    uint32_t kind;
    int32_t a, b;
    uint32_t c, d;
} kova_term_event_t;

enum {
    KEYDOWN = 1, WHEEL = 3, LBUTTON_DOWN = 4, MOUSE_MOVE = 5,
    LBUTTON_UP = 6, LBUTTON_DOUBLE = 7, RBUTTON_UP = 8, MBUTTON_DOWN = 9,
    RBUTTON_DOWN = 10, MBUTTON_UP = 11, KEYS_RESET = 12,
    EVENT_QUEUE_SIZE = 256,
};

enum { KEY_PRESS = 1, KEY_REPEAT = 2, KEY_RELEASE = 3 };

enum {
    MOD_SHIFT = 1, MOD_CTRL = 2, MOD_ALT = 4, MOD_SUPER = 8,
    MOUSE_LEFT = 1, MOUSE_MIDDLE = 2, MOUSE_RIGHT = 3, MOUSE_HOVER = 4,
};

enum {
    MENU_COPY = 1, MENU_PASTE, MENU_SELECT_ALL, MENU_CLEAR_SCREEN,
    MENU_SCROLL_BOTTOM, MENU_VI_COPY, MENU_QUICK_HINTS, MENU_CLOSE,
};

static uint32_t modifiers(NSEventModifierFlags flags) {
    return ((flags & NSEventModifierFlagShift) ? MOD_SHIFT : 0u) |
           ((flags & NSEventModifierFlagControl) ? MOD_CTRL : 0u) |
           ((flags & NSEventModifierFlagOption) ? MOD_ALT : 0u) |
           ((flags & NSEventModifierFlagCommand) ? MOD_SUPER : 0u);
}

static NSString *plain_text(id text) {
    return [text isKindOfClass:[NSAttributedString class]] ? [text string] : text;
}

static uint32_t single_scalar(NSString *text) {
    if (text.length == 1) return [text characterAtIndex:0];
    if (text.length == 2) {
        UniChar hi = [text characterAtIndex:0];
        UniChar lo = [text characterAtIndex:1];
        if (CFStringIsSurrogateHighCharacter(hi) && CFStringIsSurrogateLowCharacter(lo)) {
            return CFStringGetLongCharacterForSurrogatePair(hi, lo);
        }
    }
    return 0;
}

/* Canonical terminal key codes from core/input_encoder.kova. */
static uint32_t special_key(uint32_t ch) {
    switch (ch) {
        case '\r': case '\n': case NSEnterCharacter: return 0x110000;
        case '\t': case NSBackTabCharacter: return 0x110001;
        case 27: return 0x110002;
        case NSBackspaceCharacter: case NSDeleteCharacter: return 0x110003;
        case NSDeleteFunctionKey: return 0x110004;
        case NSInsertFunctionKey: return 0x110005;
        case NSHomeFunctionKey: return 0x110006;
        case NSEndFunctionKey: return 0x110007;
        case NSPageUpFunctionKey: return 0x110008;
        case NSPageDownFunctionKey: return 0x110009;
        case NSLeftArrowFunctionKey: return 0x11000a;
        case NSRightArrowFunctionKey: return 0x11000b;
        case NSUpArrowFunctionKey: return 0x11000c;
        case NSDownArrowFunctionKey: return 0x11000d;
        default:
            if (ch >= NSF1FunctionKey && ch <= NSF12FunctionKey) {
                return 0x110010 + ch - NSF1FunctionKey;
            }
            return 0;
    }
}

static NSColor *frame_background(uint32_t rgb) {
    return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.0
                              green:((rgb >> 8) & 255) / 255.0
                               blue:(rgb & 255) / 255.0 alpha:1.0];
}

@interface KovaTerminalView : NSView <NSTextInputClient, NSWindowDelegate, NSApplicationDelegate> {
@public
    kova_term_event_t events[EVENT_QUEUE_SIZE];
    uint32_t eventHead, eventTail;
    uint32_t clientWidth, clientHeight;
    CGFloat backingScale;
    BOOL resizePending, closeRequested, mouseTracking, preeditDirty;
    NSData *preedit;
    NSMutableData *commits;
    NSImage *frame;
    NSColor *background;
    uint32_t menuCommand;
@private
    NSRect _caretPixels;
    NSString *_markedText;
    NSRange _markedSelection;
    NSEvent *_interpretedKey;
    BOOL _interpretedComposition;
    NSMutableDictionary<NSNumber *, NSValue *> *_heldKeys;
    double _wheelRemainder;
}
- (void)updateBackingSize;
- (void)enqueue:(kova_term_event_t)event;
- (NSPoint)viewPointForPixelPoint:(NSPoint)pixel;
- (void)setIMECaretPixels:(NSRect)pixels;
@end

@implementation KovaTerminalView

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)event { return YES; }

- (void)enqueue:(kova_term_event_t)event {
    uint32_t next = (eventTail + 1u) % EVENT_QUEUE_SIZE;
    if (next == eventHead) eventHead = (eventHead + 1u) % EVENT_QUEUE_SIZE;
    events[eventTail] = event;
    eventTail = next;
}

- (NSPoint)viewPointForPixelPoint:(NSPoint)pixel {
    NSPoint origin = self.bounds.origin;
    CGFloat scale = backingScale ?: 1.0;
    return NSMakePoint(origin.x + pixel.x / scale, origin.y + pixel.y / scale);
}

- (NSRect)imeCaretRectInView {
    NSRect pixels = NSIsEmptyRect(_caretPixels) ? NSMakeRect(0, 0, 8, 17) : _caretPixels;
    CGFloat scale = backingScale ?: 1.0;
    return (NSRect){[self viewPointForPixelPoint:pixels.origin],
                    NSMakeSize(NSWidth(pixels) / scale, NSHeight(pixels) / scale)};
}

- (void)setIMECaretPixels:(NSRect)pixels {
    _caretPixels = pixels;
    [self.inputContext invalidateCharacterCoordinates];
    [self setNeedsDisplay:YES];
}

- (NSPoint)pixelPointForEvent:(NSEvent *)event {
    // The view is flipped, so its local point is already measured down from
    // the top edge. AppKit's backing coordinates have an upward Y axis.
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    NSPoint origin = self.bounds.origin;
    return NSMakePoint((point.x - origin.x) * backingScale, (point.y - origin.y) * backingScale);
}

- (void)updateBackingSize {
    if (!self.window) return;
    NSRect pixels = [self convertRectToBacking:self.bounds];
    uint32_t width = (uint32_t)llround(NSWidth(pixels));
    uint32_t height = (uint32_t)llround(NSHeight(pixels));
    CGFloat scale = self.window.backingScaleFactor;
    if (!width || !height) return;
    if (width != clientWidth || height != clientHeight || scale != backingScale) {
        clientWidth = width;
        clientHeight = height;
        if (scale != backingScale) {
            self.window.contentMinSize = NSMakeSize(160 / scale, 120 / scale);
        }
        backingScale = scale;
        resizePending = YES;
        [self.inputContext invalidateCharacterCoordinates];
        self.needsDisplay = YES;
    }
}

- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    [self updateBackingSize];
}
- (void)windowDidResize:(NSNotification *)notification { [self updateBackingSize]; }
- (void)windowDidMove:(NSNotification *)notification {
    [self.inputContext invalidateCharacterCoordinates];
}
- (void)releaseHeldKeys {
    if (_heldKeys.count == 0) return;
    // The desktop loop needs the saved key IDs to match releases before the reset.
    for (NSValue *press in _heldKeys.objectEnumerator) {
        kova_term_event_t release;
        [press getValue:&release size:sizeof(release)];
        release.b = KEY_RELEASE;
        [self enqueue:release];
    }
    [_heldKeys removeAllObjects];
    [self enqueue:(kova_term_event_t){.kind = KEYS_RESET}];
}
- (void)windowDidResignKey:(NSNotification *)notification { [self releaseHeldKeys]; }
- (BOOL)resignFirstResponder {
    if (![super resignFirstResponder]) return NO;
    [self releaseHeldKeys];
    return YES;
}
- (BOOL)windowShouldClose:(NSWindow *)sender {
    closeRequested = YES;
    return NO;
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
    closeRequested = YES;
    return NSTerminateCancel;
}

- (void)drawRect:(NSRect)dirtyRect {
    [(background ?: frame_background(0x0d1117)) setFill];
    NSRectFill(dirtyRect);
    if (frame) {
        // The renderer supplies physical pixels. Anchor them at the top left
        // and let the background fill any newly exposed space while resizing.
        NSSize size = frame.size;
        NSRect points = {self.bounds.origin, NSMakeSize(size.width / backingScale, size.height / backingScale)};
        [NSGraphicsContext currentContext].imageInterpolation = NSImageInterpolationNone;
        [frame drawInRect:points fromRect:NSZeroRect
                operation:NSCompositingOperationCopy fraction:1.0 respectFlipped:YES hints:nil];
    }
    if (self.hasMarkedText) [self drawMarkedText];
}

- (void)drawMarkedText {
    NSRect caret = [self imeCaretRectInView];
    CGFloat scale = backingScale ?: 1.0;
    NSFont *font = [NSFont monospacedSystemFontOfSize:MAX(1.0, NSHeight(caret) * 0.8)
                                            weight:NSFontWeightRegular];
    NSDictionary<NSAttributedStringKey, id> *attributes = @{
        NSFontAttributeName: font,
        NSForegroundColorAttributeName: NSColor.textColor,
        NSUnderlineStyleAttributeName: @(NSUnderlineStyleSingle),
    };
    NSSize size = [_markedText sizeWithAttributes:attributes];
    NSRect overlay = caret;
    overlay.size.width = MAX(NSWidth(caret), ceil(size.width * scale) / scale);
    overlay.size.height = MAX(NSHeight(caret), ceil(size.height * scale) / scale);
    [NSColor.textBackgroundColor setFill];
    NSRectFill(overlay);

    CGFloat offset = floor((NSHeight(overlay) - size.height) * 0.5 * scale) / scale;
    [_markedText drawAtPoint:NSMakePoint(NSMinX(caret), NSMinY(caret) + offset)
              withAttributes:attributes];
}

- (void)forwardKey:(uint32_t)key shifted:(uint32_t)shifted modifiers:(uint32_t)mods event:(NSEvent *)event {
    NSNumber *code = @(event.keyCode);
    if (event.isARepeat && !_heldKeys[code]) return;

    // b is the terminal event type. c also carries the hardware key ID so
    // the desktop loop can pair PTY releases after routing local shortcuts.
    uint32_t keyID = (uint32_t)event.keyCode + 1;
    kova_term_event_t keyEvent = {KEYDOWN, (int32_t)key, event.isARepeat ? KEY_REPEAT : KEY_PRESS,
                                  mods | (keyID << 8), shifted};
    if (!event.isARepeat) {
        if (!_heldKeys) _heldKeys = [NSMutableDictionary dictionary];
        _heldKeys[code] = [NSValue valueWithBytes:&keyEvent objCType:@encode(kova_term_event_t)];
    }
    [self enqueue:keyEvent];
}

- (void)forwardPrintableKey:(uint32_t)scalar modifiers:(uint32_t)mods event:(NSEvent *)event {
    uint32_t key = scalar;
    uint32_t shifted = 0;
    if (mods & MOD_SHIFT) {
        // charactersIgnoringModifiers still includes Shift. Ask AppKit to
        // translate the same key using the current layout with no modifiers.
        uint32_t base = single_scalar([event charactersByApplyingModifiers:0]);
        if (base >= 32 && base != 127 && base != scalar) {
            key = base;
            shifted = scalar;
        }
    }
    [self forwardKey:key shifted:shifted modifiers:mods event:event];
}

- (void)keyDown:(NSEvent *)event {
    if (!event.isARepeat) [_heldKeys removeObjectForKey:@(event.keyCode)];
    uint32_t mods = modifiers(event.modifierFlags);
    uint32_t ch = single_scalar(event.charactersIgnoringModifiers);
    uint32_t special = special_key(ch);

    if (!self.hasMarkedText) {
        if (special) {
            [self forwardKey:special shifted:0 modifiers:mods event:event];
            return;
        }
        if ((mods & (MOD_CTRL | MOD_SUPER)) && ch >= 32 && ch < 127) {
            if (!(mods & MOD_SHIFT) && ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
            [self forwardPrintableKey:ch modifiers:mods event:event];
            return;
        }
    }

    // Let the input method consume dead keys and composition controls.
    _interpretedKey = event;
    _interpretedComposition = self.hasMarkedText;
    [self interpretKeyEvents:@[event]];
    _interpretedKey = nil;
}

- (void)keyUp:(NSEvent *)event {
    NSNumber *code = @(event.keyCode);
    NSValue *press = _heldKeys[code];
    if (!press) return;
    [_heldKeys removeObjectForKey:code];

    kova_term_event_t release;
    [press getValue:&release size:sizeof(release)];
    release.b = KEY_RELEASE;
    release.c = (release.c & ~0xffu) | modifiers(event.modifierFlags);
    [self enqueue:release];
}

- (void)flagsChanged:(NSEvent *)event {
    [self.inputContext handleEvent:event];
}

- (void)doCommandBySelector:(SEL)selector {
    if (!_interpretedKey || _interpretedComposition) return;
    uint32_t key = special_key(single_scalar(_interpretedKey.charactersIgnoringModifiers));
    if (key) {
        [self forwardKey:key shifted:0 modifiers:modifiers(_interpretedKey.modifierFlags) event:_interpretedKey];
    }
}

- (void)copy:(id)sender { [self enqueue:(kova_term_event_t){KEYDOWN, 'c', KEY_PRESS, MOD_SUPER, 0}]; }
- (void)paste:(id)sender { [self enqueue:(kova_term_event_t){KEYDOWN, 'v', KEY_PRESS, MOD_SUPER, 0}]; }
- (void)closeTerminalWindow:(id)sender { closeRequested = YES; }
- (void)selectMenuCommand:(NSMenuItem *)item { menuCommand = (uint32_t)item.tag; }

- (void)insertText:(id)text replacementRange:(NSRange)replacementRange {
    NSString *string = plain_text(text);
    BOOL composing = self.hasMarkedText || _interpretedComposition;
    if (self.hasMarkedText) [self unmarkText];
    [self setNeedsDisplay:YES];
    if (string.length == 0) return;

    uint32_t scalar = single_scalar(string);
    if (_interpretedKey && !composing && scalar >= 32 && scalar != 127) {
        uint32_t mods = modifiers(_interpretedKey.modifierFlags);
        // Option can produce composed characters. Pass those as the typed
        // scalar, preserving Alt for keys whose text is unchanged.
        uint32_t withoutOption = single_scalar(_interpretedKey.charactersIgnoringModifiers);
        if (withoutOption != scalar) mods &= ~MOD_ALT;
        [self forwardPrintableKey:scalar modifiers:mods event:_interpretedKey];
        return;
    }
    NSData *data = [string dataUsingEncoding:NSUTF8StringEncoding];
    if (!data) return;
    if (!commits) commits = [NSMutableData data];
    [commits appendData:data];
}

- (void)setMarkedText:(id)text selectedRange:(NSRange)selectedRange
     replacementRange:(NSRange)replacementRange {
    if (_interpretedKey) _interpretedComposition = YES;
    _markedText = [plain_text(text) copy];
    _markedSelection = selectedRange;
    preedit = [_markedText dataUsingEncoding:NSUTF8StringEncoding];
    preeditDirty = YES;
    [self setNeedsDisplay:YES];
}

- (void)unmarkText {
    if (_interpretedKey) _interpretedComposition = YES;
    _markedText = nil;
    _markedSelection = NSMakeRange(NSNotFound, 0);
    preedit = nil;
    preeditDirty = YES;
    [self setNeedsDisplay:YES];
}

- (BOOL)hasMarkedText { return _markedText.length > 0; }
- (NSRange)markedRange {
    return self.hasMarkedText ? NSMakeRange(0, _markedText.length) : NSMakeRange(NSNotFound, 0);
}
- (NSRange)selectedRange {
    return self.hasMarkedText ? _markedSelection : NSMakeRange(NSNotFound, 0);
}
- (NSArray<NSAttributedStringKey> *)validAttributesForMarkedText { return @[]; }

- (NSAttributedString *)attributedSubstringForProposedRange:(NSRange)range
                                               actualRange:(NSRangePointer)actualRange {
    if (!self.hasMarkedText || range.location >= _markedText.length) return nil;
    NSRange slice = NSMakeRange(range.location, MIN(range.length, _markedText.length - range.location));
    if (actualRange) *actualRange = slice;
    return [[NSAttributedString alloc] initWithString:[_markedText substringWithRange:slice]];
}

- (NSUInteger)characterIndexForPoint:(NSPoint)point { return NSNotFound; }

- (NSRect)firstRectForCharacterRange:(NSRange)range actualRange:(NSRangePointer)actualRange {
    if (actualRange) *actualRange = range;
    if (!self.window) return NSZeroRect;
    NSRect caret = [self imeCaretRectInView];
    return [self.window convertRectToScreen:[self convertRect:caret toView:nil]];
}

- (void)mouseEvent:(NSEvent *)event kind:(uint32_t)kind button:(uint32_t)button {
    NSPoint pixel = [self pixelPointForEvent:event];
    [self enqueue:(kova_term_event_t){kind, (int32_t)floor(pixel.x), (int32_t)floor(pixel.y),
                                    modifiers(event.modifierFlags), button}];
}

- (void)mouseDown:(NSEvent *)event {
    uint32_t mods = modifiers(event.modifierFlags);
    BOOL tracking = mouseTracking && !(mods & MOD_SHIFT);
    uint32_t kind = event.clickCount == 2 && !tracking ? LBUTTON_DOUBLE : LBUTTON_DOWN;
    [self mouseEvent:event kind:kind button:MOUSE_LEFT];
}
- (void)mouseUp:(NSEvent *)event { [self mouseEvent:event kind:LBUTTON_UP button:MOUSE_LEFT]; }
- (void)mouseDragged:(NSEvent *)event { [self mouseEvent:event kind:MOUSE_MOVE button:MOUSE_LEFT]; }
- (void)rightMouseDown:(NSEvent *)event { [self mouseEvent:event kind:RBUTTON_DOWN button:MOUSE_RIGHT]; }
- (void)rightMouseUp:(NSEvent *)event { [self mouseEvent:event kind:RBUTTON_UP button:MOUSE_RIGHT]; }
- (void)rightMouseDragged:(NSEvent *)event { [self mouseEvent:event kind:MOUSE_MOVE button:MOUSE_RIGHT]; }
- (void)otherMouseDown:(NSEvent *)event {
    if (event.buttonNumber == 2) [self mouseEvent:event kind:MBUTTON_DOWN button:MOUSE_MIDDLE];
}
- (void)otherMouseUp:(NSEvent *)event {
    if (event.buttonNumber == 2) [self mouseEvent:event kind:MBUTTON_UP button:MOUSE_MIDDLE];
}
- (void)otherMouseDragged:(NSEvent *)event {
    if (event.buttonNumber == 2) [self mouseEvent:event kind:MOUSE_MOVE button:MOUSE_MIDDLE];
}
- (void)mouseMoved:(NSEvent *)event {
    if (mouseTracking) [self mouseEvent:event kind:MOUSE_MOVE button:MOUSE_HOVER];
}

- (void)scrollWheel:(NSEvent *)event {
    // Kova's accumulator uses 40 units per line. Precise scrolling reports
    // points, so use the caret's line height to give those deltas the same units.
    CGFloat lineHeight = NSHeight(_caretPixels) / backingScale;
    double unitsPerDelta = event.hasPreciseScrollingDeltas ? 40.0 / MAX(12.0, lineHeight) : 40.0;
    _wheelRemainder += event.scrollingDeltaY * unitsPerDelta;
    int32_t delta = (int32_t)_wheelRemainder;
    _wheelRemainder -= delta;
    if (delta == 0) return;
    NSPoint pixel = [self pixelPointForEvent:event];
    [self enqueue:(kova_term_event_t){WHEEL, delta, (int32_t)floor(pixel.x),
                                    (uint32_t)(int32_t)floor(pixel.y), modifiers(event.modifierFlags)}];
}
@end

static KovaTerminalView *window_view(kova_term_window_t *win) {
    NSWindow *window = (__bridge NSWindow *)win;
    return (KovaTerminalView *)window.contentView;
}

static NSMenu *add_submenu(NSMenu *bar, NSString *title) {
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
    NSMenu *menu = [[NSMenu alloc] initWithTitle:title];
    item.submenu = menu;
    [bar addItem:item];
    return menu;
}

static void install_app_menu(NSWindow *host, KovaTerminalView *view) {
    NSMenu *bar = [[NSMenu alloc] init];
    NSMenu *app = add_submenu(bar, @"Kova Terminal");
    [app addItemWithTitle:@"Quit Kova Terminal" action:@selector(terminate:) keyEquivalent:@"q"].target = NSApp;
    NSMenu *edit = add_submenu(bar, @"Edit");
    [edit addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"].target = view;
    [edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"].target = view;
    NSMenu *window = add_submenu(bar, @"Window");
    [window addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"].target = host;
    [window addItemWithTitle:@"Zoom" action:@selector(performZoom:) keyEquivalent:@""].target = host;
    [window addItemWithTitle:@"Close Window" action:@selector(closeTerminalWindow:) keyEquivalent:@"w"].target = view;
    NSApp.mainMenu = bar;
    NSApp.windowsMenu = window;
}

kova_term_window_t *kova_term_window_create(const char *title_utf8, uint32_t width_px, uint32_t height_px) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSScreen *screen = NSScreen.mainScreen;
        if (!screen) return NULL;

        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        CGFloat scale = screen.backingScaleFactor;
        NSRect rect = NSMakeRect(0, 0, (width_px ?: 1024) / scale, (height_px ?: 640) / scale);
        NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                  NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
        NSWindow *window = [[NSWindow alloc] initWithContentRect:rect styleMask:style
                                                        backing:NSBackingStoreBuffered defer:NO screen:screen];
        if (!window) return NULL;
        window.releasedWhenClosed = NO;
        window.title = (title_utf8 ? [NSString stringWithUTF8String:title_utf8] : nil) ?: @"Kova Terminal";

        KovaTerminalView *view = [[KovaTerminalView alloc] initWithFrame:rect];
        window.contentView = view;
        window.delegate = view;
        window.acceptsMouseMovedEvents = YES;
        [window makeFirstResponder:view];

        NSApp.delegate = view;
        BOOL firstWindow = NSApp.mainMenu == nil;
        install_app_menu(window, view);
        if (firstWindow) [NSApp finishLaunching];
        [window center];
        [window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        [view updateBackingSize];
        return (kova_term_window_t *)CFBridgingRetain(window);
    }
}

void kova_term_window_destroy(kova_term_window_t *win) {
    if (!win) return;
    @autoreleasepool {
        NSWindow *window = CFBridgingRelease(win);
        if (NSApp.delegate == window_view(win)) NSApp.delegate = nil;
        window.delegate = nil;
        [window close];
    }
}

void kova_term_window_set_title(kova_term_window_t *win, const char *title_utf8) {
    if (!win || !title_utf8 || !title_utf8[0]) return;
    @autoreleasepool {
        NSString *title = [NSString stringWithUTF8String:title_utf8];
        if (title) ((__bridge NSWindow *)win).title = title;
    }
}

void kova_term_window_set_mouse_tracking(kova_term_window_t *win, bool active) {
    KovaTerminalView *view = window_view(win);
    if (view) view->mouseTracking = active;
}

static void add_context_item(NSMenu *menu, KovaTerminalView *view, NSString *title,
                             uint32_t command, BOOL enabled) {
    NSMenuItem *item = [menu addItemWithTitle:title action:@selector(selectMenuCommand:) keyEquivalent:@""];
    item.target = view;
    item.tag = command;
    item.enabled = enabled;
}

uint32_t kova_term_window_show_context_menu(kova_term_window_t *win, int32_t client_x, int32_t client_y,
                                           bool has_selection, bool scrolled_back) {
    if (!win) return 0;
    @autoreleasepool {
        KovaTerminalView *view = window_view(win);
        NSMenu *menu = [[NSMenu alloc] init];
        menu.autoenablesItems = NO;
        add_context_item(menu, view, @"Copy", MENU_COPY, has_selection);
        add_context_item(menu, view, @"Paste", MENU_PASTE, YES);
        [menu addItem:[NSMenuItem separatorItem]];
        add_context_item(menu, view, @"Select All", MENU_SELECT_ALL, YES);
        add_context_item(menu, view, @"Clear Screen", MENU_CLEAR_SCREEN, YES);
        add_context_item(menu, view, @"Scroll to Bottom", MENU_SCROLL_BOTTOM, scrolled_back);
        [menu addItem:[NSMenuItem separatorItem]];
        add_context_item(menu, view, @"Toggle Vi Copy Mode", MENU_VI_COPY, YES);
        add_context_item(menu, view, @"Quick Hints", MENU_QUICK_HINTS, YES);
        [menu addItem:[NSMenuItem separatorItem]];
        add_context_item(menu, view, @"Close Window", MENU_CLOSE, YES);
        view->menuCommand = 0;
        NSPoint point = [view viewPointForPixelPoint:NSMakePoint(client_x, client_y)];
        [menu popUpMenuPositioningItem:nil atLocation:point inView:view];
        return view->menuCommand;
    }
}

bool kova_term_window_wait_events(kova_term_window_t *win, uint32_t timeout_ms) {
    if (!win) return false;
    @autoreleasepool {
        KovaTerminalView *view = window_view(win);
        BOOL pending = view->eventHead != view->eventTail || view->resizePending || view->preeditDirty;
        NSDate *deadline = pending || !timeout_ms ? NSDate.distantPast :
                           [NSDate dateWithTimeIntervalSinceNow:timeout_ms / 1000.0];
        // Yield to Kova before a later key can overtake a pending IME commit.
        for (unsigned i = 0; i < EVENT_QUEUE_SIZE && !view->closeRequested && view->commits.length == 0; ++i) {
            if ((view->eventTail + 1u) % EVENT_QUEUE_SIZE == view->eventHead) break;
            NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:deadline
                                                  inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!event) break;
            [NSApp sendEvent:event];
            deadline = NSDate.distantPast;
        }
        [NSApp updateWindows];
        return !view->closeRequested;
    }
}

bool kova_term_window_poll_resize(kova_term_window_t *win, uint32_t *w, uint32_t *h, float *dpi) {
    if (!win) return false;
    KovaTerminalView *view = window_view(win);
    if (w) *w = view->clientWidth;
    if (h) *h = view->clientHeight;
    if (dpi) *dpi = (float)view->backingScale;
    bool pending = view->resizePending;
    view->resizePending = NO;
    return pending;
}

bool kova_term_window_poll_event(kova_term_window_t *win, kova_term_event_t *out_ev) {
    if (!win || !out_ev) return false;
    KovaTerminalView *view = window_view(win);
    if (view->eventHead == view->eventTail) return false;
    *out_ev = view->events[view->eventHead];
    view->eventHead = (view->eventHead + 1u) % EVENT_QUEUE_SIZE;
    return true;
}

bool kova_term_window_present_bgra(kova_term_window_t *win, const uint8_t *bgra,
                                  uint32_t w, uint32_t h, uint32_t bg_rgb) {
    if (!win || !bgra || !w || !h || (uint64_t)w > LONG_MAX / 4u / h) return false;
    @autoreleasepool {
        size_t stride = (size_t)w * 4;
        CFDataRef data = CFDataCreate(kCFAllocatorDefault, bgra, (CFIndex)(stride * h));
        if (!data) return false;
        CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
        CFRelease(data);
        if (!provider) return false;

        // BGRA8 in memory, with the alpha byte ignored as in Win32 BI_RGB.
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGImageRef image = space ? CGImageCreate(w, h, 8, 32, stride, space,
            kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst,
            provider, NULL, false, kCGRenderingIntentDefault) : NULL;
        if (space) CGColorSpaceRelease(space);
        CGDataProviderRelease(provider);
        if (!image) return false;

        KovaTerminalView *view = window_view(win);
        view->frame = [[NSImage alloc] initWithCGImage:image size:NSMakeSize(w, h)];
        CGImageRelease(image);
        view->background = frame_background(bg_rgb);
        view.needsDisplay = YES;
        return true;
    }
}

void kova_term_window_set_ime_caret_rect(kova_term_window_t *win, float x, float y, float w, float h) {
    if (!win) return;
    @autoreleasepool {
        [window_view(win) setIMECaretPixels:NSMakeRect(x, y, w, h)];
    }
}

bool kova_term_window_poll_ime(kova_term_window_t *win, bool is_commit, char *out, size_t cap, size_t *out_len) {
    if (!win) return false;
    @autoreleasepool {
        KovaTerminalView *view = window_view(win);
        if (!is_commit) {
            if (!view->preeditDirty) return false;
            view->preeditDirty = NO;
            size_t len = MIN(view->preedit.length, 511u);
            const uint8_t *bytes = view->preedit.bytes;
            while (len < view->preedit.length && len > 0 && (bytes[len] & 0xc0) == 0x80) --len;
            if (out && cap > 0) {
                size_t count = MIN(len, cap - 1);
                if (count > 0) memcpy(out, bytes, count);
                out[count] = '\0';
            }
            if (out_len) *out_len = len;
            return true;
        }

        if (!view->commits.length) return false;
        size_t count = out ? MIN(view->commits.length, cap) : 0;
        if (out_len) *out_len = count;
        if (!count) return false;
        memcpy(out, view->commits.bytes, count);
        if (count < cap) out[count] = '\0';
        [view->commits replaceBytesInRange:NSMakeRange(0, count) withBytes:NULL length:0];
        return true;
    }
}
