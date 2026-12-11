#include "kova/ffi/kova_terminal_abi.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <source_location>
#include <string>
#include <string_view>

namespace {

void check(bool cond,
           std::string_view msg = "check failed",
           std::source_location at = std::source_location::current()) {
    if (cond) return;
    std::cerr << at.file_name() << ':' << at.line() << ": " << msg << '\n';
    std::exit(EXIT_FAILURE);
}

void feed(kova_vt_session_t* s, std::string_view sv) {
    check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(sv.data()), sv.size()));
}

std::string drain_reply(kova_vt_session_t* s) {
    uint8_t buf[256]{};
    const size_t n = kova_vt_session_drain_pty_reply(s, buf, sizeof(buf));
    return std::string(reinterpret_cast<const char*>(buf), n);
}

std::string encode_kitty(kova_vt_session_t* s,
                         uint32_t key_code,
                         uint8_t mods = 0,
                         uint8_t event_type = KOVA_KEY_EVENT_PRESS,
                         uint32_t shifted = 0,
                         uint32_t base_key = 0,
                         uint32_t text_cp = 0) {
    kova_kitty_key_event_c_t ev{};
    ev.key_code = key_code;
    ev.shifted_key = shifted;
    ev.base_layout_key = base_key;
    ev.associated_text_cp = text_cp;
    ev.modifiers = mods;
    ev.event_type = event_type;
    uint8_t buf[128]{};
    const size_t n = kova_vt_session_encode_kitty_key(s, &ev, buf, sizeof(buf));
    return std::string(reinterpret_cast<const char*>(buf), n);
}

std::string encode_mouse(kova_vt_session_t* s,
                         uint8_t button,
                         uint8_t action,
                         uint32_t col,
                         uint32_t row,
                         uint32_t px_x,
                         uint32_t px_y,
                         uint8_t mods = 0) {
    uint8_t buf[128]{};
    const size_t n = kova_vt_session_encode_mouse_event(
        s, button, action, col, row, px_x, px_y, mods, buf, sizeof(buf));
    return std::string(reinterpret_cast<const char*>(buf), n);
}

// 1. Kitty keyboard protocol stack: push, pop, set/OR/AND-NOT, query, overflow clamp & RIS reset
void test_kitty_stack_operations_and_query() {
    kova_vt_session_t* s = kova_vt_session_create(80, 24);
    check(kova_vt_session_kitty_kbd_flags(s) == 0u);
    check(kova_vt_session_kitty_kbd_stack_depth(s) == 0u);

    // Query initial flags -> \x1b[?0u
    feed(s, "\x1b[?u");
    check(drain_reply(s) == "\x1b[?0u", "initial Kitty query must reply \\x1b[?0u");

    // Push 1, push 7, query -> \x1b[?7u
    feed(s, "\x1b[>1u\x1b[>7u\x1b[?u");
    check(kova_vt_session_kitty_kbd_stack_depth(s) == 2u);
    check(kova_vt_session_kitty_kbd_flags(s) == 7u);
    check(drain_reply(s) == "\x1b[?7u");

    // Set OR (mode 2): 7 | 8 = 15
    feed(s, "\x1b[=8;2u\x1b[?u");
    check(kova_vt_session_kitty_kbd_flags(s) == 15u);
    check(drain_reply(s) == "\x1b[?15u");

    // Set AND-NOT (mode 3): 15 & ~4 = 11
    feed(s, "\x1b[=4;3u\x1b[?u");
    check(kova_vt_session_kitty_kbd_flags(s) == 11u);
    check(drain_reply(s) == "\x1b[?11u");

    // Set exact (mode 1 default): 3
    feed(s, "\x1b[=3u");
    check(kova_vt_session_kitty_kbd_flags(s) == 3u);

    // Pop 1 -> returns to 1
    feed(s, "\x1b[<u");
    check(kova_vt_session_kitty_kbd_stack_depth(s) == 1u);
    check(kova_vt_session_kitty_kbd_flags(s) == 1u);

    // Over-pop clamps cleanly to 0 without underflow!
    feed(s, "\x1b[<99u");
    check(kova_vt_session_kitty_kbd_stack_depth(s) == 0u);
    check(kova_vt_session_kitty_kbd_flags(s) == 0u);

    // Bounded depth-16 circular overflow eviction (push 20 entries)
    for (int i = 1; i <= 20; ++i) {
        const std::string seq = "\x1b[>" + std::to_string(i & 31) + "u";
        feed(s, seq);
    }
    check(kova_vt_session_kitty_kbd_stack_depth(s) == 16u);
    check(kova_vt_session_kitty_kbd_flags(s) == 20u);

    // ESC c (RIS) resets Kitty keyboard stack completely!
    feed(s, "\x1b" "c");
    check(kova_vt_session_kitty_kbd_stack_depth(s) == 0u);
    check(kova_vt_session_kitty_kbd_flags(s) == 0u);

    kova_vt_session_destroy(s);
}

// 2. Primary vs Alternate Screen isolated stacks (crashed TUI MUST NEVER leak CSI u to host shell!)
void test_primary_vs_alternate_screen_stack_isolation() {
    kova_vt_session_t* s = kova_vt_session_create(80, 24);

    // Primary screen starts with flags=0 (normal shell)
    check(encode_kitty(s, 'i', KOVA_KITTY_MOD_CTRL) == "\x09", "legacy Ctrl+I in shell before TUI");

    // TUI enters Alternate Screen (?1049h) and pushes aggressive Kitty flags 31!
    feed(s, "\x1b[?1049h\x1b[>31u\x1b[?u");
    check(drain_reply(s) == "\x1b[?31u");
    check(kova_vt_session_kitty_kbd_flags(s) == 31u);
    check(encode_kitty(s, 'i', KOVA_KITTY_MOD_CTRL) == "\x1b[105;5u");

    // Simulate crashed TUI: exits ?1049l WITHOUT calling CSI < u!
    feed(s, "\x1b[?1049l\x1b[?u");
    check(drain_reply(s) == "\x1b[?0u", "exiting alt screen must restore Primary stack (0)!");
    check(kova_vt_session_kitty_kbd_flags(s) == 0u);
    check(encode_kitty(s, 'i', KOVA_KITTY_MOD_CTRL) == "\x09",
          "zero CSI u leakage back into Primary shell after crashed TUI");

    // Primary pushes flags=1; TUI enters ?1049h -> Alt MUST start cleanly at 0 (not inherit 1 or stale 31)!
    feed(s, "\x1b[>1u\x1b[?1049h\x1b[?u");
    check(drain_reply(s) == "\x1b[?0u", "fresh alt screen starts with clean stack (0)");
    feed(s, "\x1b[>15u\x1b[?1049l");
    check(kova_vt_session_kitty_kbd_flags(s) == 1u, "Primary screen's own stack (1) preserved across alt screen");

    kova_vt_session_destroy(s);
}

// 3. Full Kitty CSI u key encoding matrix via C ABI
void test_kitty_csi_u_encoding_cabi() {
    kova_vt_session_t* s = kova_vt_session_create(80, 24);
    feed(s, "\x1b[>1u");

    // Core disambiguations
    check(encode_kitty(s, 'i', KOVA_KITTY_MOD_CTRL) == "\x1b[105;5u", "Ctrl+I");
    check(encode_kitty(s, 0x110001u, 0) == "\t", "Tab disambiguated from Ctrl+I");
    check(encode_kitty(s, 'm', KOVA_KITTY_MOD_CTRL) == "\x1b[109;5u", "Ctrl+M");
    check(encode_kitty(s, 0x110000u, 0) == "\r", "Enter disambiguated from Ctrl+M");
    check(encode_kitty(s, 0x110000u, KOVA_KITTY_MOD_SHIFT) == "\x1b[13;2u", "Shift+Enter");
    check(encode_kitty(s, ';', KOVA_KITTY_MOD_CTRL) == "\x1b[59;5u", "Ctrl+;");
    check(encode_kitty(s, 0x110002u, 0) == "\x1b[27u", "Escape disambiguated");
    check(encode_kitty(s, 'c', KOVA_KITTY_MOD_SUPER) == "\x1b[99;9u", "Super+c");
    check(encode_kitty(s, 'a', 0, KOVA_KEY_EVENT_RELEASE).empty(), "release silent without flag 2");
    check(encode_kitty(s, '1', KOVA_KITTY_MOD_SHIFT, KOVA_KEY_EVENT_PRESS, '!') == "!",
          "legacy Shift+1 emits the typed punctuation");

    // Enable flags 7 (disambiguate + events + alternates)
    feed(s, "\x1b[=7u");
    check(encode_kitty(s, 'a', KOVA_KITTY_MOD_SHIFT | KOVA_KITTY_MOD_CTRL, KOVA_KEY_EVENT_REPEAT, 'A') ==
          "\x1b[97:65;6:2u",
          "Ctrl+Shift+A repeat with shifted alternate");
    check(encode_kitty(s, 'a', 0, KOVA_KEY_EVENT_RELEASE) == "\x1b[97;1:3u", "key release event");
    check(encode_kitty(s, 0x0441u, KOVA_KITTY_MOD_SHIFT | KOVA_KITTY_MOD_CTRL, KOVA_KEY_EVENT_PRESS, 0x0421u, 'c') ==
          "\x1b[1089:1057:99;6u",
          "Ctrl+Shift+Cyrillic with shifted and Latin base layout key under flags=7");
    feed(s, "\x1b[=15u");
    check(encode_kitty(s, '1', KOVA_KITTY_MOD_SHIFT, KOVA_KEY_EVENT_PRESS, '!') == "\x1b[49:33;2u",
          "report-all with alternates identifies Shift+1 and its shifted scalar");
    check(encode_kitty(s, '1', 0, KOVA_KEY_EVENT_RELEASE, '!') == "\x1b[49;1:3u",
          "releasing Shift first preserves the primary key of the digit");
    check(encode_kitty(s, 0x0441u, KOVA_KITTY_MOD_SHIFT, KOVA_KEY_EVENT_PRESS, 0x0421u, 'c') ==
          "\x1b[1089:1057:99;2u",
          "Shift+Cyrillic with shifted and Latin base layout key under flags=15");

    // Enable flags 24 (all keys + associated text)
    feed(s, "\x1b[=24u");
    check(encode_kitty(s, 'a', 0, KOVA_KEY_EVENT_PRESS) == "\x1b[97;1;97u", "flag 8+16 associated text");
    check(encode_kitty(s, 0x110000u, 0, KOVA_KEY_EVENT_PRESS) == "\x1b[13u", "flag 8 plain Enter as CSI 13u");

    kova_vt_session_destroy(s);
}

// 4. xterm modifyOtherKeys (`CSI > 4 ; mode m`) fallback & priority
void test_xterm_modify_other_keys() {
    kova_vt_session_t* s = kova_vt_session_create(80, 24);
    check(kova_vt_session_modify_other_keys_mode(s) == 0u);

    // Enable modifyOtherKeys mode 1
    feed(s, "\x1b[>4;1m");
    check(kova_vt_session_modify_other_keys_mode(s) == 1u);
    check(encode_kitty(s, 0x110000u, KOVA_KITTY_MOD_SHIFT) == "\x1b[27;2;13~", "mode 1 Shift+Enter");
    check(encode_kitty(s, 'i', KOVA_KITTY_MOD_CTRL) == "\x1b[27;5;105~", "mode 1 Ctrl+I");
    check(encode_kitty(s, 'm', KOVA_KITTY_MOD_CTRL) == "\x1b[27;5;109~", "mode 1 Ctrl+M");
    check(encode_kitty(s, ';', KOVA_KITTY_MOD_CTRL) == "\x1b[27;5;59~", "mode 1 Ctrl+;");
    check(encode_kitty(s, 'a', KOVA_KITTY_MOD_CTRL) == "\x01", "mode 1 Ctrl+A remains legacy 0x01");

    // Enable modifyOtherKeys mode 2
    feed(s, "\x1b[>4;2m");
    check(kova_vt_session_modify_other_keys_mode(s) == 2u);
    check(encode_kitty(s, 'a', KOVA_KITTY_MOD_CTRL) == "\x1b[27;5;97~", "mode 2 Ctrl+A -> CSI 27;5;97~");
    check(encode_kitty(s, 'a', KOVA_KITTY_MOD_ALT) == "\x1b[27;3;97~", "mode 2 Alt+A -> CSI 27;3;97~");

    // Kitty protocol takes precedence when pushed; popping restores modifyOtherKeys!
    feed(s, "\x1b[>1u");
    check(encode_kitty(s, 'a', KOVA_KITTY_MOD_CTRL) == "\x1b[97;5u", "Kitty overrides modifyOtherKeys");
    feed(s, "\x1b[<u");
    check(encode_kitty(s, 'a', KOVA_KITTY_MOD_CTRL) == "\x1b[27;5;97~", "popping Kitty restores modifyOtherKeys");

    // Reset via CSI > 4 m
    feed(s, "\x1b[>4m");
    check(kova_vt_session_modify_other_keys_mode(s) == 0u);
    check(encode_kitty(s, 'a', KOVA_KITTY_MOD_CTRL) == "\x01");

    kova_vt_session_destroy(s);
}

// 5. Fine-grained mouse tracking (1000 / 1002 / 1003 / 1016) + DECRQM
void test_fine_mouse_tracking_modes_and_sgr_pixels() {
    kova_vt_session_t* s = kova_vt_session_create(80, 24);
    check(kova_vt_session_mouse_track_mode(s) == KOVA_MOUSE_TRACK_OFF);
    check(!kova_vt_session_mouse_sgr_pixels_1016(s));
    check(encode_mouse(s, 0, KOVA_MOUSE_ACT_PRESS, 5, 3, 50, 48).empty());

    // Mode 1000 + 1006: Click & Wheel ONLY (Drag & Hover suppressed!)
    feed(s, "\x1b[?1000h\x1b[?1006h");
    check(kova_vt_session_mouse_track_mode(s) == KOVA_MOUSE_TRACK_NORMAL_1000);
    check(encode_mouse(s, 0, KOVA_MOUSE_ACT_PRESS, 5, 3, 50, 48) == "\x1b[<0;6;4M");
    check(encode_mouse(s, 0, KOVA_MOUSE_ACT_RELEASE, 5, 3, 50, 48) == "\x1b[<0;6;4m");
    check(encode_mouse(s, 0, KOVA_MOUSE_ACT_WHEEL_UP, 5, 3, 50, 48) == "\x1b[<64;6;4M");
    check(encode_mouse(s, 0, KOVA_MOUSE_ACT_DRAG, 6, 3, 60, 48).empty(), "1000 must suppress drag");
    check(encode_mouse(s, 0, KOVA_MOUSE_ACT_HOVER_MOVE, 6, 3, 60, 48).empty(), "1000 must suppress hover");

    // Verify DECRQM distinguishes 1000 vs 1002 vs 1003 vs 1006 vs 1016!
    feed(s, "\x1b[?1000$p");
    check(drain_reply(s) == "\x1b[?1000;1$y");
    feed(s, "\x1b[?1002$p");
    check(drain_reply(s) == "\x1b[?1002;2$y");
    feed(s, "\x1b[?1006$p");
    check(drain_reply(s) == "\x1b[?1006;1$y");
    feed(s, "\x1b[?1016$p");
    check(drain_reply(s) == "\x1b[?1016;2$y");

    // Mode 1002: Drag enabled, Hover still suppressed!
    feed(s, "\x1b[?1002h");
    check(kova_vt_session_mouse_track_mode(s) == KOVA_MOUSE_TRACK_BUTTON_1002);
    check(encode_mouse(s, 0, KOVA_MOUSE_ACT_DRAG, 6, 3, 60, 48) == "\x1b[<32;7;4M");
    check(encode_mouse(s, 0, KOVA_MOUSE_ACT_HOVER_MOVE, 6, 3, 60, 48).empty(), "1002 must suppress hover");

    // Mode 1003: Hover enabled (`cb = 35`)!
    feed(s, "\x1b[?1003h");
    check(kova_vt_session_mouse_track_mode(s) == KOVA_MOUSE_TRACK_ANY_1003);
    check(encode_mouse(s, 0, KOVA_MOUSE_ACT_HOVER_MOVE, 6, 3, 60, 48) == "\x1b[<35;7;4M");

    // Mode 1016 (SGR-Pixels): exact pixel coordinates `(px_x, px_y)`!
    feed(s, "\x1b[?1016h");
    check(kova_vt_session_mouse_sgr_pixels_1016(s));
    feed(s, "\x1b[?1016$p");
    check(drain_reply(s) == "\x1b[?1016;1$y");
    feed(s, "\x1b[?1006$p");
    check(drain_reply(s) == "\x1b[?1006;2$y", "1016 supersedes 1006 coordinate encoding");
    check(encode_mouse(s, 0, KOVA_MOUSE_ACT_PRESS, 6, 3, 642, 318) == "\x1b[<0;642;318M");
    check(encode_mouse(s, 0, KOVA_MOUSE_ACT_RELEASE, 6, 3, 642, 318) == "\x1b[<0;642;318m");
    check(encode_mouse(s, 0, KOVA_MOUSE_ACT_HOVER_MOVE, 6, 3, 642, 318) == "\x1b[<35;642;318M");

    // ESC c (RIS) resets mouse tracking & pixel mode cleanly!
    feed(s, "\x1b" "c");
    check(kova_vt_session_mouse_track_mode(s) == KOVA_MOUSE_TRACK_OFF);
    check(!kova_vt_session_mouse_sgr_pixels_1016(s));
    check(encode_mouse(s, 0, KOVA_MOUSE_ACT_PRESS, 6, 3, 642, 318).empty());

    kova_vt_session_destroy(s);
}

} // namespace

int main() {
    test_kitty_stack_operations_and_query();
    test_primary_vs_alternate_screen_stack_isolation();
    test_kitty_csi_u_encoding_cabi();
    test_xterm_modify_other_keys();
    test_fine_mouse_tracking_modes_and_sgr_pixels();
    std::cout << "[PASS] TERMINA-9 Kitty Keyboard Protocol + xterm modifyOtherKeys + Fine Mouse 1000/1002/1003/1016\n";
    return 0;
}
