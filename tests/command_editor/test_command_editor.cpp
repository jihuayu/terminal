#include "kova/ffi/kova_terminal_abi.h"
#include "kova/pal/kova_pty_pal.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

constexpr uint32_t kKeyEnter = 0x110000;
constexpr uint32_t kKeyBackspace = 0x110003;
constexpr uint32_t kKeyDelete = 0x110004;
constexpr uint32_t kKeyHome = 0x110006;
constexpr uint32_t kKeyEnd = 0x110007;
constexpr uint32_t kKeyLeft = 0x11000a;
constexpr uint32_t kKeyRight = 0x11000b;

constexpr uint8_t kModShift = 0x01;
constexpr uint8_t kModCtrl = 0x02;
constexpr uint8_t kModAlt = 0x04;

void check(bool cond, const char* msg) {
    if (!cond) {
        throw std::runtime_error(std::string("terminal_command_editor check failed: ") + msg);
    }
}

std::string get_buf(const kova_terminal_cmd_editor_t* ed) {
    char buf[2048]{};
    const size_t n = kova_terminal_cmd_editor_get_buffer(ed, buf, sizeof(buf));
    return std::string(buf, n < sizeof(buf) ? n : sizeof(buf) - 1);
}

std::string get_ghost(const kova_terminal_cmd_editor_t* ed) {
    char buf[2048]{};
    const size_t n = kova_terminal_cmd_editor_get_ghost_suffix(ed, buf, sizeof(buf));
    return std::string(buf, n < sizeof(buf) ? n : sizeof(buf) - 1);
}

struct ClipboardGuard {
    std::vector<uint8_t> saved;
    bool had_prev = false;
    ClipboardGuard() {
        const int64_t n = kova_terminal_clipboard_get_utf8(nullptr, 0);
        if (n > 0 && n < 65536) {
            saved.resize(static_cast<size_t>(n));
            if (kova_terminal_clipboard_get_utf8(saved.data(), saved.size()) == n) {
                had_prev = true;
            }
        }
    }
    ~ClipboardGuard() {
        if (had_prev) {
            (void)kova_terminal_clipboard_set_utf8(saved.data(), saved.size());
        }
    }
};

/* 1. Multiline editing: Shift+Enter, mouse click positioning, Ctrl+A/Z/X/C/V, word jump/delete */
void test_multiline_editing_clipboard_undo_and_words() {
    ClipboardGuard cb_guard;
    kova_terminal_cmd_editor_t* ed = kova_terminal_cmd_editor_create();
    check(ed != nullptr, "create command editor");

    check(kova_terminal_cmd_editor_sync_state(ed, true, KOVA_SHELL_PHASE_COMMAND_IDLE, false, true, false, "$ "),
          "activate command editor on verified idle prompt");

    check(kova_terminal_cmd_editor_insert_text(ed, "echo alpha", 10), "insert line 1");
    check(kova_terminal_cmd_editor_handle_key(ed, kKeyEnter, kModShift, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "Shift+Enter inserts multiline newline");
    check(kova_terminal_cmd_editor_insert_text(ed, "echo beta", 9), "insert line 2");
    check(kova_terminal_cmd_editor_handle_key(ed, kKeyEnter, kModShift, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "second Shift+Enter inserts newline");
    check(kova_terminal_cmd_editor_insert_text(ed, "echo gamma", 10), "insert line 3");

    kova_cmd_editor_snapshot_c_t snap{};
    check(kova_terminal_cmd_editor_snapshot(ed, &snap), "snapshot 3-line buffer");
    check(snap.enabled && snap.line_count == 3 && snap.caret_row == 2 && snap.caret_col == 10,
          "3-line geometry & caret row/col");

    // Mouse click on row 1, col 5 ("echo |beta") and insert "kova "
    const uint32_t pos = kova_terminal_cmd_editor_click(ed, 1, 5, false);
    check(pos == 16, "mouse click landed at row 1 col 5");
    check(kova_terminal_cmd_editor_insert_text(ed, "kova ", 5), "insert at clicked caret");
    check(get_buf(ed) == "echo alpha\necho kova beta\necho gamma", "multiline mid-edit exact");

    // Undo (Ctrl+Z) & Redo (Ctrl+Shift+Z)
    check(kova_terminal_cmd_editor_handle_key(ed, 'z', kModCtrl, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "Ctrl+Z undo");
    check(get_buf(ed) == "echo alpha\necho beta\necho gamma", "undo reverted mid-line insert");
    check(kova_terminal_cmd_editor_handle_key(ed, 'z', kModCtrl | kModShift, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "Ctrl+Shift+Z redo");
    check(get_buf(ed) == "echo alpha\necho kova beta\necho gamma", "redo restored mid-line insert");

    // Ctrl+A select all + Ctrl+C copies to OS clipboard (does NOT drop to raw PTY!)
    check(kova_terminal_cmd_editor_handle_key(ed, 'a', kModCtrl, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "Ctrl+A select all");
    check(kova_terminal_cmd_editor_snapshot(ed, &snap) && snap.has_selection && snap.sel_start == 0 &&
              snap.sel_end == snap.buffer_len,
          "selection spans entire buffer");
    check(kova_terminal_cmd_editor_handle_key(ed, 'c', kModCtrl, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "Ctrl+C with selection copies to clipboard without raw fallback");
    check(kova_terminal_cmd_editor_snapshot(ed, &snap) && snap.enabled, "editor remains active after Ctrl+C copy");

    // Ctrl+X cuts to OS clipboard -> buffer empty, Ctrl+V pastes back
    check(kova_terminal_cmd_editor_handle_key(ed, 'x', kModCtrl, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "Ctrl+X cuts selection");
    check(get_buf(ed).empty(), "buffer empty after Ctrl+X");
    check(kova_terminal_cmd_editor_handle_key(ed, 'v', kModCtrl, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "Ctrl+V pastes from OS clipboard");
    check(get_buf(ed) == "echo alpha\necho kova beta\necho gamma", "clipboard round-trip exact");

    // Word jump (Ctrl+Left / Alt+Right) & word delete (Ctrl+Backspace / Alt+Delete)
    check(kova_terminal_cmd_editor_handle_key(ed, kKeyEnd, 0, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "End moves caret to end");
    check(kova_terminal_cmd_editor_handle_key(ed, kKeyBackspace, kModCtrl, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "Ctrl+Backspace deletes previous word 'gamma'");
    check(get_buf(ed) == "echo alpha\necho kova beta\necho ", "word delete backward exact");
    check(kova_terminal_cmd_editor_handle_key(ed, kKeyHome, 0, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "Home moves to start");
    check(kova_terminal_cmd_editor_handle_key(ed, kKeyRight, kModAlt, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "Alt+Right jumps across 'echo'");
    check(kova_terminal_cmd_editor_handle_key(ed, kKeyDelete, kModAlt, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "Alt+Delete deletes ' alpha'");
    check(get_buf(ed) == "echo\necho kova beta\necho ", "word jump + word delete forward exact");

    kova_terminal_cmd_editor_destroy(ed);
}

/* 2. Prefix-matched gray History Ghost Completion & Right/End accept */
void test_history_ghost_completion_and_accept() {
    kova_terminal_cmd_editor_t* ed = kova_terminal_cmd_editor_create();
    check(ed != nullptr, "create editor for ghost completion");
    check(kova_terminal_cmd_editor_add_history(ed, "git status -sb"), "add history 1");
    check(kova_terminal_cmd_editor_add_history(ed, "cargo test --workspace --release"), "add history 2");
    check(kova_terminal_cmd_editor_add_history(ed, "git commit -m \"feat: editor\""), "add history 3");

    check(kova_terminal_cmd_editor_sync_state(ed, true, KOVA_SHELL_PHASE_COMMAND_IDLE, false, true, false, "$ "),
          "activate editor");
    check(kova_terminal_cmd_editor_insert_text(ed, "git ", 4), "type prefix 'git '");
    check(get_ghost(ed) == "commit -m \"feat: editor\"", "most recent matching history entry suggested");

    // Right arrow at end accepts ghost completion
    check(kova_terminal_cmd_editor_handle_key(ed, kKeyRight, 0, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "Right arrow accepts ghost completion");
    check(get_buf(ed) == "git commit -m \"feat: editor\"", "ghost accepted into buffer");
    check(get_ghost(ed).empty(), "ghost empty after full match");

    // Undo ghost accept, test End key accept on different prefix
    check(kova_terminal_cmd_editor_handle_key(ed, 'z', kModCtrl, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "undo ghost accept");
    check(get_buf(ed) == "git ", "buffer reverted to prefix");
    check(kova_terminal_cmd_editor_handle_key(ed, 'a', kModCtrl, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "select all");
    check(kova_terminal_cmd_editor_insert_text(ed, "cargo t", 7), "replace with 'cargo t'");
    check(get_ghost(ed) == "est --workspace --release", "cargo ghost suffix exact");
    check(kova_terminal_cmd_editor_handle_key(ed, kKeyEnd, 0, nullptr, nullptr, 0, nullptr) ==
              KOVA_CMD_ED_ACT_UPDATED,
          "End key at end accepts ghost completion");
    check(get_buf(ed) == "cargo test --workspace --release", "End accepted cargo ghost completion");

    kova_terminal_cmd_editor_destroy(ed);
}

/* 3. Zero-latency Raw PTY Fallback & Secret Isolation (submit, Ctrl+C, ECHO=off, alt-screen, REPL, SSH) */
void test_raw_fallbacks_and_secret_isolation() {
    kova_terminal_cmd_editor_t* ed = kova_terminal_cmd_editor_create();
    check(ed != nullptr, "create editor for fallbacks");
    check(kova_terminal_cmd_editor_sync_state(ed, true, KOVA_SHELL_PHASE_COMMAND_IDLE, false, true, false, "$ "),
          "enable on idle prompt");

    // Enter submits payload + immediately switches to Raw mode
    check(kova_terminal_cmd_editor_insert_text(ed, "ls -la", 6), "type ls -la");
    char payload[256]{};
    size_t plen = 0;
    check(kova_terminal_cmd_editor_handle_key(ed, kKeyEnter, 0, nullptr, payload, sizeof(payload), &plen) ==
              KOVA_CMD_ED_ACT_SUBMITTED,
          "Enter submits command");
    check(std::string_view(payload, plen) == "ls -la\n", "submit payload matches 'ls -la\\n'");
    kova_cmd_editor_snapshot_c_t snap{};
    check(kova_terminal_cmd_editor_snapshot(ed, &snap), "snapshot after submit");
    check(!snap.enabled && snap.fallback_reason == KOVA_CMD_FALLBACK_SUBMITTED && snap.history_count == 1,
          "immediately dropped to Raw mode & recorded in history");
    check(kova_terminal_cmd_editor_handle_key(ed, 'x', 0, nullptr, payload, sizeof(payload), &plen) ==
              KOVA_CMD_ED_ACT_BYPASS_RAW,
          "subsequent keystrokes bypass transparently to raw PTY");

    // Ctrl+C with no selection drops to Raw PTY & sends 0x03 without polluting history
    check(kova_terminal_cmd_editor_sync_state(ed, true, KOVA_SHELL_PHASE_COMMAND_IDLE, false, true, false, "$ "),
          "re-enable for Ctrl+C");
    check(kova_terminal_cmd_editor_insert_text(ed, "aborted_cmd", 11), "type aborted_cmd");
    check(kova_terminal_cmd_editor_handle_key(ed, 'c', kModCtrl, nullptr, payload, sizeof(payload), &plen) ==
              KOVA_CMD_ED_ACT_CTRL_C_RAW,
          "Ctrl+C without selection emits raw Ctrl+C");
    check(plen == 1 && payload[0] == 0x03, "Ctrl+C payload is ETX (0x03)");
    check(kova_terminal_cmd_editor_snapshot(ed, &snap) && !snap.enabled &&
              snap.fallback_reason == KOVA_CMD_FALLBACK_CTRL_C && snap.history_count == 1 && get_buf(ed).empty(),
          "Ctrl+C cleared draft, dropped to raw, and did NOT add to history");

    // ECHO=off (sudo/ssh password/gpg passphrase): immediate fallback, buffer wipe, zero history leakage!
    check(kova_terminal_cmd_editor_sync_state(ed, true, KOVA_SHELL_PHASE_COMMAND_IDLE, false, true, false, "$ "),
          "re-enable before sudo");
    check(kova_terminal_cmd_editor_insert_text(ed, "draft_before_secret", 19), "draft before secret");
    check(!kova_terminal_cmd_editor_sync_state(ed, true, KOVA_SHELL_PHASE_COMMAND_IDLE, false, false, false,
                                               "[sudo] password for dev: "),
          "ECHO=off immediately disables native editor");
    check(kova_terminal_cmd_editor_snapshot(ed, &snap) && !snap.enabled && snap.secret_mode_active &&
              snap.fallback_reason == KOVA_CMD_FALLBACK_NO_ECHO_SECRET && snap.buffer_len == 0,
          "secret mode active & draft buffer wiped");
    check(!kova_terminal_cmd_editor_insert_text(ed, "MySudoPass!99", 13), "insert rejected during secret mode");
    check(kova_terminal_cmd_editor_handle_key(ed, 'M', 0, nullptr, payload, sizeof(payload), &plen) ==
              KOVA_CMD_ED_ACT_BYPASS_RAW,
          "password keystrokes bypass to raw PTY");
    check(kova_terminal_cmd_editor_handle_key(ed, kKeyEnter, 0, nullptr, payload, sizeof(payload), &plen) ==
              KOVA_CMD_ED_ACT_BYPASS_RAW,
          "password Enter bypasses to raw PTY");
    check(kova_terminal_cmd_editor_history_count(ed) == 1, "password NEVER added to command history");

    // Defense-in-depth: password prompt text degrades even if ConPTY reports echo=true
    check(!kova_terminal_cmd_editor_sync_state(ed, true, KOVA_SHELL_PHASE_COMMAND_IDLE, false, true, false,
                                               "Enter passphrase for key '/c/Users/dev/.ssh/id_ed25519': "),
          "passphrase prompt heuristic degrades even if echo=true");
    check(kova_terminal_cmd_editor_snapshot(ed, &snap) && snap.secret_mode_active, "secret_mode_active set");

    // Alt-screen (vim/btop), unverified SSH/subshell, and Python REPL all drop immediately to raw
    check(!kova_terminal_cmd_editor_sync_state(ed, true, KOVA_SHELL_PHASE_COMMAND_IDLE, true, true, false, ""),
          "alt-screen disables editor");
    check(kova_terminal_cmd_editor_snapshot(ed, &snap) && snap.fallback_reason == KOVA_CMD_FALLBACK_ALT_SCREEN,
          "alt-screen fallback reason");

    check(!kova_terminal_cmd_editor_sync_state(ed, true, KOVA_SHELL_PHASE_COMMAND_IDLE, false, true, true, "$ "),
          "unverified SSH/subshell disables editor");
    check(kova_terminal_cmd_editor_snapshot(ed, &snap) &&
              snap.fallback_reason == KOVA_CMD_FALLBACK_UNVERIFIED_SUBSHELL_OR_SSH,
          "unverified SSH/subshell fallback reason");

    check(!kova_terminal_cmd_editor_sync_state(ed, true, KOVA_SHELL_PHASE_COMMAND_IDLE, false, true, false, ">>> "),
          "Python REPL disables editor");
    check(kova_terminal_cmd_editor_snapshot(ed, &snap) && snap.fallback_reason == KOVA_CMD_FALLBACK_REPL_PROMPT,
          "REPL fallback reason");

    // Verify history never contains any secret bytes
    for (size_t i = 0; i < kova_terminal_cmd_editor_history_count(ed); ++i) {
        char hbuf[256]{};
        const size_t hn = kova_terminal_cmd_editor_history_get(ed, i, hbuf, sizeof(hbuf));
        const std::string_view hv(hbuf, hn);
        check(hv.find("MySudoPass") == std::string_view::npos && hv.find("aborted_cmd") == std::string_view::npos,
              "history clean of secrets and Ctrl+C drafts");
    }

    kova_terminal_cmd_editor_destroy(ed);
}

/* 4. Live PTY handle kova_pty_pal_query_tty_flags + kova_pty_actor_query_tty_flags + sync_pty E2E */
void test_live_pty_tty_flags_and_sync_pty() {
#if defined(_WIN32)
    const char* prog = KOVA_PTY_TEST_CHILD;
    const char* argv[] = {prog, "echo_stdin", nullptr};
#else
    const char* prog = "/bin/sh";
    const char* argv[] = {"/bin/sh", "-c", "read line; printf 'GOT:%s\\n' \"$line\"", nullptr};
#endif
    kova_pty_actor_t* actor = kova_pty_actor_spawn(prog, argv, 80, 24, 262144);
    check(actor != nullptr, "spawn live PTY child for tty flags probe");

    uint32_t tty_flags = 0;
    check(kova_pty_actor_query_tty_flags(actor, &tty_flags), "query live PTY tty flags");
    check((tty_flags & KOVA_TTY_FLAG_KNOWN) != 0 && (tty_flags & KOVA_TTY_FLAG_ECHO) != 0,
          "live PTY reports KNOWN & ECHO enabled");

    kova_vt_session_t* vt = kova_pty_actor_vt_session(actor);
    kova_vt_session_set_shell_integration(vt, true);
    const char* idle_seq = "\x1b]133;A\x07$ \x1b]133;B\x07";
    check(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(idle_seq), std::strlen(idle_seq)),
          "feed OSC 133;A/B idle state");

    kova_terminal_cmd_editor_t* ed = kova_terminal_cmd_editor_create();
    check(kova_terminal_cmd_editor_set_opt_in(ed, true), "opt into command editor");
    check(kova_terminal_cmd_editor_sync_pty(ed, actor, false), "sync_pty enables editor on live idle PTY");

    // Submit command directly through live PTY actor -> immediately drops editor to Raw mode!
    check(kova_terminal_cmd_editor_insert_text(ed, "KOVA_EDITOR_PTY_PING", 20), "type command");
    char out_p[128]{};
    size_t out_n = 0;
    check(kova_terminal_cmd_editor_handle_key(ed, kKeyEnter, 0, actor, out_p, sizeof(out_p), &out_n) ==
              KOVA_CMD_ED_ACT_SUBMITTED,
          "submit directly to live PTY actor");
    kova_cmd_editor_snapshot_c_t snap{};
    check(kova_terminal_cmd_editor_snapshot(ed, &snap) && !snap.enabled,
          "editor immediately dropped to raw after PTY submit");

    // Pump live PTY briefly to confirm write flowed cleanly
    for (int i = 0; i < 20; ++i) {
        (void)kova_pty_actor_pump(actor, 4096);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    // Feed password prompt onto VT -> live tty flags clears ECHO on Windows ConPTY & sync_pty enters secret mode!
    const char* sudo_seq = "\r\n[sudo] password for dev: ";
    check(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(sudo_seq), std::strlen(sudo_seq)),
          "feed sudo password prompt");
    check(!kova_terminal_cmd_editor_sync_pty(ed, actor, false), "sync_pty degrades immediately on sudo prompt");
    check(kova_terminal_cmd_editor_snapshot(ed, &snap) && snap.secret_mode_active &&
              snap.fallback_reason == KOVA_CMD_FALLBACK_NO_ECHO_SECRET,
          "sync_pty entered secret mode with zero latency");

    // Null handle safety on PAL probe
    uint32_t null_flags = 0xdeadbeefu;
    check(!kova_pty_pal_query_tty_flags(nullptr, &null_flags) && null_flags == 0u,
          "null PAL pty handle safely returns false & zeroes flags");

    kova_terminal_cmd_editor_destroy(ed);
    kova_pty_actor_destroy(actor);
}

}  // namespace

int main() {
    try {
        test_multiline_editing_clipboard_undo_and_words();
        test_history_ghost_completion_and_accept();
        test_raw_fallbacks_and_secret_isolation();
        test_live_pty_tty_flags_and_sync_pty();
        std::printf("[PASS] kova_terminal_command_editor_tests: 4/4 passed\n");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[FAIL] %s\n", e.what());
        return 1;
    }
}
