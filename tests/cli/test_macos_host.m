// Compile the private view in this test target to exercise AppKit callbacks
// without adding test hooks to the desktop window C ABI.
#import "../../cmd/kova_terminal/desktop_host_pal_macos.m"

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

    view.consumeKey = NO;
    [view keyDown:down];
    [view windowDidResignKey:[NSNotification notificationWithName:NSWindowDidResignKeyNotification object:nil]];
    [view keyDown:repeat];
    [view keyUp:up];
    CHECK(next_event(view).b == 1);
    CHECK(next_event(view).kind == KEYS_RESET);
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

int main(void) {
    @autoreleasepool {
        test_key_releases();
        test_shifted_punctuation();
    }
    return EXIT_SUCCESS;
}
