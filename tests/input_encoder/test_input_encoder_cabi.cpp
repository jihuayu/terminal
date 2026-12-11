#include "kova/ffi/kova_terminal_abi.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

std::string encode_key(bool decckm, uint32_t key, bool shift, bool ctrl, bool alt) {
    char buf[64]{};
    const size_t n = kova_terminal_encode_key(decckm, key, shift, ctrl, alt, buf, sizeof(buf));
    return std::string(buf, n);
}

void test_cabi_key_matrix() {
    // All 26 Ctrl+A..Z (both upper and lower) -> 0x01..0x1A
    for (uint32_t i = 0; i < 26; ++i) {
        const std::string up = encode_key(false, 'A' + i, false, true, false);
        const std::string lo = encode_key(false, 'a' + i, false, true, false);
        const std::string alt = encode_key(false, 'a' + i, false, true, true);
        check(up.size() == 1 && static_cast<uint8_t>(up[0]) == static_cast<uint8_t>(i + 1),
              "Ctrl+A..Z uppercase C0 byte");
        check(lo.size() == 1 && static_cast<uint8_t>(lo[0]) == static_cast<uint8_t>(i + 1),
              "Ctrl+a..z lowercase C0 byte");
        check(alt.size() == 2 && static_cast<uint8_t>(alt[0]) == 0x1b &&
                  static_cast<uint8_t>(alt[1]) == static_cast<uint8_t>(i + 1),
              "Ctrl+Alt+a..z ESC+C0");
    }

    // Ctrl + [ \ ] ^ _ @
    check(encode_key(false, '[', false, true, false) == std::string(1, '\x1b'), "Ctrl+[ -> 0x1b");
    check(encode_key(false, '\\', false, true, false) == std::string(1, '\x1c'), "Ctrl+\\ -> 0x1c");
    check(encode_key(false, ']', false, true, false) == std::string(1, '\x1d'), "Ctrl+] -> 0x1d");
    check(encode_key(false, '^', false, true, false) == std::string(1, '\x1e'), "Ctrl+^ -> 0x1e");
    check(encode_key(false, '_', false, true, false) == std::string(1, '\x1f'), "Ctrl+_ -> 0x1f");
    const std::string ctrl_nul = encode_key(false, '@', false, true, false);
    check(ctrl_nul.size() == 1 && ctrl_nul[0] == '\0', "Ctrl+@ -> 0x00");

    // Home/End/Ins/Del/PgUp/PgDn in Normal & DECCKM + modifiers
    check(encode_key(false, 0x110006, false, false, false) == "\x1b[H", "Home normal");
    check(encode_key(true, 0x110006, false, false, false) == "\x1bOH", "Home DECCKM");
    check(encode_key(true, 0x110006, true, true, false) == "\x1b[1;6H", "Ctrl+Shift+Home");
    check(encode_key(false, 0x110007, false, false, false) == "\x1b[F", "End normal");
    check(encode_key(true, 0x110007, false, false, false) == "\x1bOF", "End DECCKM");
    check(encode_key(false, 0x110005, false, false, false) == "\x1b[2~", "Insert");
    check(encode_key(false, 0x110004, false, false, false) == "\x1b[3~", "Delete");
    check(encode_key(false, 0x110004, false, true, false) == "\x1b[3;5~", "Ctrl+Delete");
    check(encode_key(false, 0x110008, false, false, false) == "\x1b[5~", "PageUp");
    check(encode_key(false, 0x110009, false, false, false) == "\x1b[6~", "PageDown");

    // F1..F12 unmodified + Shift+F5 / Ctrl+F12
    const char* f_expected[12] = {
        "\x1bOP", "\x1bOQ", "\x1bOR", "\x1bOS",
        "\x1b[15~", "\x1b[17~", "\x1b[18~", "\x1b[19~",
        "\x1b[20~", "\x1b[21~", "\x1b[23~", "\x1b[24~",
    };
    for (uint32_t i = 0; i < 12; ++i) {
        check(encode_key(false, 0x110010 + i, false, false, false) == f_expected[i],
              "F1..F12 unmodified");
    }
    check(encode_key(false, 0x110014, true, false, false) == "\x1b[15;2~", "Shift+F5");
    check(encode_key(false, 0x11001b, false, true, false) == "\x1b[24;5~", "Ctrl+F12");
}

void test_cabi_paste_sanitization() {
    const uint8_t raw[] = {'a', 'b', 0x00, 'c', 0x1b, '[', '2', '0', '1', '~', 'd'};
    char out[128]{};
    const size_t n_bp = kova_terminal_encode_paste(raw, sizeof(raw), true, out, sizeof(out));
    check(std::string_view(out, n_bp) == "\x1b[200~abc[201~d\x1b[201~",
          "Bracketed paste strips NUL and ESC");

    const size_t n_raw = kova_terminal_encode_paste(raw, sizeof(raw), false, out, sizeof(out));
    check(std::string_view(out, n_raw) == "abc[201~d",
          "Non-bracketed paste still strips NUL and ESC");
}

void test_native_clipboard_selection_and_osc52() {
    // Save prior host OS clipboard content so this test never clobbers the user's clipboard.
    const int64_t saved_len = kova_terminal_clipboard_get_utf8(nullptr, 0);
    std::vector<uint8_t> saved;
    if (saved_len > 0) {
        saved.resize(static_cast<size_t>(saved_len));
        (void)kova_terminal_clipboard_get_utf8(saved.data(), saved.size());
    }

    const uint32_t backend = kova_terminal_clipboard_backend_kind();
#if defined(_WIN32)
    check(backend == 3u || backend == 0u, "Windows clipboard PAL reports Win32 (3) or memory fallback (0)");
#else
    check(backend <= 2u, "POSIX clipboard PAL reports Linux/macOS/memory backend");
#endif

    // Direct OS clipboard UTF-8 roundtrip (ASCII + CJK)
    const std::string sample = "Kova Terminal 终端 Clip!";
    check(kova_terminal_clipboard_set_utf8(reinterpret_cast<const uint8_t*>(sample.data()), sample.size()),
          "kova_terminal_clipboard_set_utf8 succeeds");
    const int64_t got_len = kova_terminal_clipboard_get_utf8(nullptr, 0);
    check(got_len == static_cast<int64_t>(sample.size()), "clipboard query returns exact UTF-8 byte length");
    std::string got(static_cast<size_t>(got_len > 0 ? got_len : 0), '\0');
    if (got_len > 0) {
        (void)kova_terminal_clipboard_get_utf8(reinterpret_cast<uint8_t*>(got.data()), got.size());
    }
    check(got == sample, "OS clipboard roundtrip preserves exact UTF-8/CJK text");

    // Session selection -> copy to OS clipboard -> paste back with bracketed paste
    kova_vt_session_t* s = kova_vt_session_create(40, 6);
    check(s != nullptr, "create VT session");
    const std::string_view feed = "\x1b[?2004h" "hello 终端\r\nsecond line";
    check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(feed.data()), feed.size()),
          "feed VT session with bracketed paste enabled");
    // Select from (row 0, col 6) "终端" through (row 1, col 6) "second"
    check(kova_vt_session_set_tracked_selection(s, 0, 6, 1, 6), "set tracked selection");

    char extracted[128]{};
    const size_t ex_len = kova_vt_session_extract_selection_utf8(s, extracted, sizeof(extracted));
    check(std::string_view(extracted, ex_len) == "终端\nsecond",
          "extract_selection_utf8 extracts multi-line CJK + ASCII cleanly");

    check(kova_vt_session_copy_selection_to_clipboard(s), "copy tracked selection to OS clipboard");

    char pasted[128]{};
    const size_t p_len = kova_vt_session_paste_clipboard_encoded(s, pasted, sizeof(pasted));
    check(std::string_view(pasted, p_len) == "\x1b[200~终端\nsecond\x1b[201~",
          "paste_clipboard_encoded wraps OS clipboard in bracketed paste");

    // OSC 52: denied by default -> sync returns false; allowed -> decodes base64 and writes to OS clipboard!
    const std::string_view osc52_write = "\x1b]52;c;T1NDNTIgT0sh\x07"; // "OSC52 OK!"
    check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(osc52_write.data()), osc52_write.size()),
          "feed OSC 52 while denied");
    check(!kova_vt_session_sync_osc52_to_clipboard(s), "sync_osc52_to_clipboard denied by default policy");

    kova_osc_security_policy_c_t allow{};
    allow.allow_osc52_write = true;
    allow.allow_osc52_read = false;
    allow.max_osc52_bytes = 4096;
    allow.max_osc8_uri_bytes = 2048;
    kova_vt_session_set_osc_policy(s, &allow);
    check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(osc52_write.data()), osc52_write.size()),
          "feed OSC 52 after authorizing write policy");
    check(kova_vt_session_sync_osc52_to_clipboard(s), "sync_osc52_to_clipboard writes decoded payload to OS clipboard");

    char clip_after[64]{};
    const int64_t after_len = kova_terminal_clipboard_get_utf8(reinterpret_cast<uint8_t*>(clip_after), sizeof(clip_after));
    check(after_len == 9 && std::string_view(clip_after, 9) == "OSC52 OK!",
          "OS clipboard contains Base64-decoded authorized OSC 52 text");

    kova_vt_session_destroy(s);

    // Restore original host OS clipboard
    if (!saved.empty()) {
        (void)kova_terminal_clipboard_set_utf8(saved.data(), saved.size());
    } else if (saved_len == 0) {
        (void)kova_terminal_clipboard_set_utf8(nullptr, 0);
    }
}

} // namespace

int main() {
    test_cabi_key_matrix();
    test_cabi_paste_sanitization();
    test_native_clipboard_selection_and_osc52();
    if (g_failures != 0) {
        std::fprintf(stderr, "kova_terminal_input_encoder_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("kova_terminal_input_encoder_tests: ALL PASS\n");
    return 0;
}
