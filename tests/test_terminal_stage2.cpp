#include "kova/ffi/kova_terminal_abi.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

void check(bool cond, const char* msg) {
    if (!cond) {
        throw std::runtime_error(std::string("terminal_stage2 check failed: ") + msg);
    }
}

/* KOV-1004: Real PTY DSR (\x1b[6n) single-reply roundtrip + SGR 1006 mouse/focus/paste/key encoders */
void test_pty_dsr_reply_and_owner_encoders() {
    const uint32_t backend = kova_pty_platform_backend_kind();
    check(backend == KOVA_PTY_BACKEND_LINUX_OPENPTY ||
              backend == KOVA_PTY_BACKEND_MACOS_OPENPTY ||
              backend == KOVA_PTY_BACKEND_WINDOWS_CONPTY,
          "recognized cross-platform PTY backend");

    // 1. Mode-bound encoders on VtSession
    kova_vt_session_t* s = kova_vt_session_create(80, 24);
    uint8_t buf[128]{};
    // Before enabling ?1006h / ?1004h, mouse and focus encoders emit 0 bytes
    check(kova_vt_session_encode_mouse_sgr(s, 0, KOVA_MOUSE_ACT_PRESS, 9, 4, 0, buf, sizeof(buf)) == 0,
          "mouse SGR silent when ?1006l");
    check(kova_vt_session_encode_focus(s, true, buf, sizeof(buf)) == 0,
          "focus report silent when ?1004l");

    const std::string_view modes_on = "\x1b[?1006h\x1b[?1004h\x1b[?2004h\x1b[?1h";
    check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(modes_on.data()), modes_on.size()),
          "enable SGR mouse, focus, bracketed paste & DECCKM");

    const size_t m_len =
        kova_vt_session_encode_mouse_sgr(s, 0, KOVA_MOUSE_ACT_PRESS, 9, 4, 0, buf, sizeof(buf));
    check(std::string_view(reinterpret_cast<char*>(buf), m_len) == "\x1b[<0;10;5M",
          "SGR 1006 press 1-based encoding");
    const size_t rel_len =
        kova_vt_session_encode_mouse_sgr(s, 0, KOVA_MOUSE_ACT_RELEASE, 9, 4, 0, buf, sizeof(buf));
    check(std::string_view(reinterpret_cast<char*>(buf), rel_len) == "\x1b[<0;10;5m",
          "SGR 1006 release encoding");
    const size_t wh_len =
        kova_vt_session_encode_mouse_sgr(s, 0, KOVA_MOUSE_ACT_WHEEL_UP, 3, 2, 0, buf, sizeof(buf));
    check(std::string_view(reinterpret_cast<char*>(buf), wh_len) == "\x1b[<64;4;3M",
          "SGR 1006 wheel up encoding");

    check(kova_vt_session_encode_focus(s, true, buf, sizeof(buf)) == 3 &&
              std::memcmp(buf, "\x1b[I", 3) == 0,
          "focus-in encoded");
    const size_t k_len = kova_vt_session_encode_key(s, 0x11000bu, 0x02u, buf, sizeof(buf));
    check(std::string_view(reinterpret_cast<char*>(buf), k_len) == "\x1b[1;5C",
          "Ctrl+ArrowRight xterm modifier encoding");

    const std::string_view unsafe_paste = "你好\x1b[201~;rm";
    const size_t p_len =
        kova_vt_session_encode_paste(s, unsafe_paste.data(), unsafe_paste.size(), buf, sizeof(buf));
    check(std::string_view(reinterpret_cast<char*>(buf), p_len) == "\x1b[200~你好[201~;rm\x1b[201~",
          "UTF-8 bracketed paste strips embedded ESC breakout");
    kova_vt_session_destroy(s);

    // 2. Real PTY subprocess querying DSR (\x1b[6n) cursor coordinates and receiving exact reply
#if defined(_WIN32)
    const char* argv[] = {KOVA_PTY_TEST_CHILD, "dsr", nullptr};
    kova_pty_actor_t* actor = kova_pty_actor_spawn(KOVA_PTY_TEST_CHILD, argv, 80, 24, 4096);
#else
    const char* argv[] = {
        "/bin/sh",
        "-c",
        "stty -echo raw; printf 'HI\\033[6n'; "
        "dd bs=1 count=6 2>/dev/null | tr '\\033' '^'; printf '\\r\\n'",
        nullptr};
    kova_pty_actor_t* actor = kova_pty_actor_spawn("/bin/sh", argv, 80, 24, 4096);
#endif
    check(actor != nullptr, "spawn real PTY for DSR query roundtrip");

    int exit_code = -1;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        (void)kova_pty_actor_pump(actor, 64);
        if (kova_pty_actor_has_exited(actor, &exit_code)) {
            for (int i = 0; i < 4; ++i) (void)kova_pty_actor_pump(actor, 512);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(exit_code == 0, "DSR child exited cleanly with 0");
    char row0_txt[128]{};
    (void)kova_terminal_project_a11y_row(kova_pty_actor_vt_session(actor), 0, row0_txt, sizeof(row0_txt));
    check(std::string_view(row0_txt) == "HI^[1;3R",
          "PTY received single exact DSR cursor position reply \\x1b[1;3R without duplicate");
    kova_pty_actor_destroy(actor);
}

/* KOV-1008: Dual-budget scrollback, idle compression, column-reflow selection, cancelable search & OSC fuzz */
void test_scrollback_reflow_search_and_osc_security() {
    kova_vt_session_t* s = kova_vt_session_create(40, 5);
    // 40 cells * 16 bytes = 640 bytes/row -> max_bytes = 6400 caps at 10 rows even though max_lines = 50!
    check(kova_vt_session_set_scrollback_budget(s, 50, 6400), "set dual scrollback budget");

    for (int i = 0; i < 30; ++i) {
        char line[64]{};
        const int n = std::snprintf(line, sizeof(line), "LOG_%02d_ target_你好\r\n", i);
        check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(line), static_cast<size_t>(n)),
              "feed scrollback line");
    }

    kova_scrollback_stats_c_t sb_stats{};
    check(kova_vt_session_scrollback_stats(s, &sb_stats), "read scrollback stats");
    check(sb_stats.active_lines == 10 && sb_stats.active_bytes <= 6400 && sb_stats.evicted_lines >= 15,
          "byte budget strictly enforced alongside line budget");

    const uint64_t saved = kova_vt_session_idle_compress_scrollback(s);
    check(saved > 1000, "idle RLE compression significantly reduced scrollback RAM");
    check(kova_vt_session_scrollback_stats(s, &sb_stats) && sb_stats.compressed_lines == 10,
          "all 10 scrollback lines compressed");

    std::vector<kova_vt_cell_c_t> sb_row(40);
    check(kova_vt_session_read_scrollback_row(s, 0, sb_row.data(), 40) &&
              sb_row[0].codepoint == 'L' && sb_row[1].codepoint == 'O' && sb_row[2].codepoint == 'G',
          "compressed scrollback row materializes losslessly");

    // Cancelable incremental search + full search over compressed scrollback + primary rows
    kova_vt_search_t* canceled_q = kova_vt_search_create(s, "你好", std::strlen("你好"));
    check(canceled_q != nullptr, "create incremental search");
    check(kova_vt_search_tick(canceled_q, 3) == KOVA_SEARCH_RUNNING, "chunked search yields RUNNING");
    kova_vt_search_cancel(canceled_q);
    check(kova_vt_search_status(canceled_q) == KOVA_SEARCH_CANCELED, "search canceled cleanly mid-scan");
    kova_vt_search_destroy(canceled_q);

    kova_vt_search_t* full_q = kova_vt_search_create(s, "你好", std::strlen("你好"));
    while (kova_vt_search_tick(full_q, 4) == KOVA_SEARCH_RUNNING) {}
    check(kova_vt_search_status(full_q) == KOVA_SEARCH_COMPLETED &&
              kova_vt_search_match_count(full_q) >= 14,
          "incremental search matched UTF-8 CJK across compressed scrollback & viewport");
    kova_vt_search_destroy(full_q);
    kova_vt_session_destroy(s);

    // Tracked selection across 80 -> 40 -> 80 column reflow!
    kova_vt_session_t* rf = kova_vt_session_create(80, 8);
    const std::string long_line =
        "01234567890123456789012345678901234567890123456789TOKEN_HERE";
    check(kova_vt_session_feed(rf, reinterpret_cast<const uint8_t*>(long_line.data()), long_line.size()),
          "feed 60-col logical line into 80-col terminal");
    // Select "TOKEN_HERE" at row 0, cols [50..60)
    check(kova_vt_session_set_tracked_selection(rf, 0, 50, 0, 60), "track selection on cols 50..60");

    // Shrink width to 40 cols -> logical cols 50..60 wrap onto row 1, cols 10..20!
    check(kova_vt_session_resize(rf, 40, 8), "resize terminal down to 40 cols");
    uint32_t sr = 99, sc = 99, er = 99, ec = 99;
    check(kova_vt_session_get_tracked_selection(rf, &sr, &sc, &er, &ec), "get reflowed selection");
    check(sr == 1 && sc == 10 && er == 1 && ec == 20,
          "selection accurately reflowed onto wrapped row 1 cols 10..20");

    // Expand width back to 80 cols -> selection unwraps back to row 0, cols 50..60!
    check(kova_vt_session_resize(rf, 80, 8), "resize terminal back to 80 cols");
    check(kova_vt_session_get_tracked_selection(rf, &sr, &sc, &er, &ec) &&
              sr == 0 && sc == 50 && er == 0 && ec == 60,
          "selection unwrapped back to row 0 cols 50..60");

    // OSC 52 / OSC 8 default fail-closed security policy & 100 KB oversized OSC fuzz guard
    const std::string osc_attacks =
        "\x1b]52;c;SGVsbG8=\x07"
        "\x1b]52;c;?\x07"
        "\x1b]8;;javascript:alert(1)\x07XSS\x1b]8;;\x07 "
        "\x1b]8;;https://kova.dev/docs\x07" "DOCS\x1b]8;;\x07";
    check(kova_vt_session_feed(rf, reinterpret_cast<const uint8_t*>(osc_attacks.data()), osc_attacks.size()),
          "feed OSC 52 and OSC 8 test stream");

    std::string giant_osc = "\x1b]999;";
    giant_osc.append(100000, 'A');
    giant_osc.push_back('\x07');
    check(kova_vt_session_feed(rf, reinterpret_cast<const uint8_t*>(giant_osc.data()), giant_osc.size()),
          "feed 100 KB malicious OSC payload");

    char clip[32]{};
    check(kova_vt_session_last_authorized_clipboard(rf, clip, sizeof(clip)) == 0,
          "OSC 52 clipboard write rejected by default");
    check(kova_vt_session_blocked_effects_count(rf) == 4,
          "OSC 52 write, OSC 52 read, javascript: OSC 8 & 100 KB oversized OSC all counted & blocked");

    char link[64]{};
    // "DOCS" starts at col 64 on row 0 ("...TOKEN_HERE" = 60, "XSS " = 4 -> col 64)
    check(kova_vt_session_cell_hyperlink(rf, 64, 0, link, sizeof(link)) > 0 &&
              std::string_view(link) == "https://kova.dev/docs",
          "whitelisted https:// OSC 8 hyperlink preserved on target cell");
    kova_vt_session_destroy(rf);
}

/* KOV-1005: Dirty-row incremental GPU repaint pixel-identical to full repaint + DEC 2026 + staging ring */
void test_incremental_dirty_row_renderer_and_dec2026() {
    kova_ui_host_t* host = kova_ui_host_create(640.0f, 360.0f);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(512, 512);

    kova_gpu_texture_handle_c_t tex_inc{}, tex_full{};
    check(kova_gpu_texture_create(dev, 360, 220, &tex_inc), "create incremental texture");
    check(kova_gpu_texture_create(dev, 360, 220, &tex_full), "create reference texture");

    kova_vt_session_t* s = kova_vt_session_create(40, 10);
    const std::string_view init_text =
        "\x1b[44;97m KOVA V2 \x1b[0m\r\n"
        "row1 static\r\n"
        "row2 static\r\n"
        "row3 old";
    (void)kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(init_text.data()), init_text.size());

    kova_terminal_render_opts_c_t opts{8.0f, 20.0f, 12.0f, 6.0f, -1, -1, -1, -1};
    kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();
    kova_terminal_render_v2_stats_c_t st{};

    // Frame 1: initial full render
    check(kova_terminal_renderer_v2_render_incremental(
              r2, dev, tex_inc, atlas, s, &opts, 1000, 100, 0, 1, &st),
          "frame 1 initial render");
    check(st.dirty_rows_painted == 10 && !st.skipped_idle, "frame 1 painted all 10 rows");

    // Frame 2: idle -> 0 rows painted, skipped_idle = true!
    check(kova_terminal_renderer_v2_render_incremental(
              r2, dev, tex_inc, atlas, s, &opts, 1016, 100, 1, 2, &st),
          "frame 2 idle render");
    check(st.skipped_idle && st.dirty_rows_painted == 0 && st.glyph_draws == 0,
          "idle terminal performs zero GPU draws");

    // Frame 3: DEC 2026 synchronized output hold + partial row 4 update
    kova_vt_session_set_clock_ms(s, 2000);
    const std::string_view sync_partial = "\x1b[?2026h\x1b[4;1H\x1b[32mROW3_UPDATED_你好\x1b[0m\x1b[K";
    (void)kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(sync_partial.data()), sync_partial.size());
    check(kova_terminal_renderer_v2_render_incremental(
              r2, dev, tex_inc, atlas, s, &opts, 2040, 100, 2, 3, &st),
          "frame 3 during DEC 2026 hold");
    check(st.held_by_sync_2026 && st.dirty_rows_painted == 0,
          "DEC 2026 holds mid-update frame to prevent tearing");

    // Frame 4: 120ms elapsed (> 100ms timeout) -> auto-releases DEC 2026 and repaints ONLY dirty row 3!
    check(kova_terminal_renderer_v2_render_incremental(
              r2, dev, tex_inc, atlas, s, &opts, 2125, 100, 2, 3, &st),
          "frame 4 after DEC 2026 timeout");
    check(!st.held_by_sync_2026 && st.dirty_rows_painted == 1,
          "DEC 2026 timeout released hold and repainted strictly the 1 mutated row");

    // Frame 5: Cursor blink off then on -> repaints strictly the 1 cursor row!
    const std::string_view blink_off = "\x1b[?25l";
    (void)kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(blink_off.data()), blink_off.size());
    check(kova_terminal_renderer_v2_render_incremental(
              r2, dev, tex_inc, atlas, s, &opts, 2600, 100, 3, 4, &st) &&
              st.dirty_rows_painted == 1,
          "cursor blink off repaints only cursor row");
    const std::string_view blink_on = "\x1b[?25h";
    (void)kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(blink_on.data()), blink_on.size());
    check(kova_terminal_renderer_v2_render_incremental(
              r2, dev, tex_inc, atlas, s, &opts, 3100, 100, 4, 5, &st) &&
              st.dirty_rows_painted == 1,
          "cursor blink on repaints only cursor row");

    // Compare RGBA8 pixels of incremental texture against full-repaint reference texture: bit-identical!
    check(kova_terminal_render_to_texture(dev, tex_full, atlas, s, &opts, nullptr),
          "full reference render");
    std::vector<uint8_t> rgba_inc(360u * 220u * 4u), rgba_full(360u * 220u * 4u);
    check(kova_gpu_texture_readback_rgba(dev, tex_inc, rgba_inc.data(), rgba_inc.size()) &&
              kova_gpu_texture_readback_rgba(dev, tex_full, rgba_full.data(), rgba_full.size()),
          "readback both textures");
    check(rgba_inc == rgba_full,
          "incremental dirty-row texture is 100% pixel-for-pixel identical to full repaint!");

    kova_terminal_renderer_v2_destroy(r2);
    kova_vt_session_destroy(s);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
}

/* KOV-1009: Layout cell hit-test, URL detection, Chinese IME preedit & on-demand virtual a11y */
void test_layout_hit_test_url_ime_and_a11y() {
    uint32_t col = 0, row = 0;
    bool right_half = false;
    const kova_ui_rect_c_t bounds{20.0f, 40.0f, 400.0f, 300.0f};
    const kova_ui_rect_c_t clip{0.0f, 0.0f, 200.0f, 300.0f};
    check(kova_terminal_hit_test_cell(bounds, clip, 6.0f, 8.0f, 17.0f, 80, 24, 47.0f, 65.0f,
                                      &col, &row, &right_half),
          "hit-test inside clipped TerminalView");
    check(col == 2 && row == 1 && right_half, "accurate cell col/row/right-half mapping");
    check(!kova_terminal_hit_test_cell(bounds, clip, 6.0f, 8.0f, 17.0f, 80, 24, 240.0f, 65.0f,
                                       &col, &row, &right_half),
          "point clipped by ancestor scroll container rejected");

    kova_vt_session_t* s = kova_vt_session_create(60, 6);
    const std::string_view content = "See (https://github.com/kova-pl/ui/pull/193). 你好";
    (void)kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(content.data()), content.size());

    char url[128]{};
    check(kova_terminal_detect_url_at(s, 12, 0, url, sizeof(url)) > 0 &&
              std::string_view(url) == "https://github.com/kova-pl/ui/pull/193",
          "detected inline HTTPS URL while stripping surrounding parens and period");

    char a11y[128]{};
    check(kova_terminal_project_a11y_row(s, 0, a11y, sizeof(a11y)) > 0 &&
              std::string_view(a11y) == content,
          "on-demand virtual a11y projected exact UTF-8 + CJK visible row without wide dupes");

    check(kova_terminal_set_ime_preedit(s, "zhong'wen", 9), "set IME preedit");
    kova_ui_rect_c_t ime_rect{};
    check(kova_terminal_ime_anchor_rect(s, bounds, 6.0f, 8.0f, 17.0f, &ime_rect) &&
              ime_rect.x > bounds.x && ime_rect.y == 46.0f,
          "computed terminal IME candidate anchor from live cursor cell");
    kova_vt_session_destroy(s);
}

/* KOV-1006 & KOV-1010: Real POSIX PTY shell integration blocks, password stty -echo disable & TUI fallback */
void test_real_pty_shell_integration_blocks_and_native_editor_gating() {
#if defined(_WIN32)
    const char* argv[] = {KOVA_PTY_TEST_CHILD, "shell", nullptr};
    kova_pty_actor_t* actor = kova_pty_actor_spawn(KOVA_PTY_TEST_CHILD, argv, 80, 24, 8192);
    check(actor != nullptr, "spawn real ConPTY console child for OSC 133/633 & native editor test");
    // Enter key as a terminal sends it (conhost cooked input terminates lines on CR).
    const std::string_view cmd1 = "kova build\r";
    const std::string_view pw = "secret\r";
    const std::string_view finish = "q\r";
#else
    const char* argv[] = {
        "/bin/sh",
        "-c",
        "printf '\\033]7;file://localhost/workspace/kova-ui\\007\\033]133;A\\007$ \\033]133;B\\007'; "
        "IFS= read -r cmd1; "
        "printf '\\033]633;E;%s\\007\\033]133;C\\007OUT:%s\\n\\033]133;D;0\\007' \"$cmd1\" \"$cmd1\"; "
        "stty -echo; "
        "printf '\\033]133;A\\007Password: \\033]133;B\\007'; "
        "IFS= read -r pw; "
        "stty echo; "
        "printf '\\033]133;C\\007\\033]133;D;42\\007\\033[?1049hTUI'; "
        "IFS= read -r done_line",
        nullptr};

    kova_pty_actor_t* actor = kova_pty_actor_spawn("/bin/sh", argv, 80, 24, 8192);
    check(actor != nullptr, "spawn real /bin/sh PTY for OSC 133/633 & native editor test");
    const std::string_view cmd1 = "kova build\n";
    const std::string_view pw = "secret\n";
    const std::string_view finish = "q\n";
#endif
    kova_vt_session_t* vt = kova_pty_actor_vt_session(actor);
    kova_vt_session_set_shell_integration(vt, true);
    kova_vt_session_set_clock_ms(vt, 5000);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        (void)kova_pty_actor_pump(actor, 256);
        if (kova_vt_session_shell_phase(vt) == KOVA_SHELL_PHASE_COMMAND_IDLE) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    // 1. Shell confirmed idle via OSC 133;B AND PTY kernel termios ECHO is ON -> Native Editor ENABLED!
    char cwd[128]{};
    (void)kova_vt_session_current_cwd(vt, cwd, sizeof(cwd));
    check(std::string_view(cwd) == "/workspace/kova-ui", "OSC 7 cwd parsed from live PTY");
    check(kova_pty_actor_is_echo_enabled(actor), "kernel PTY termios ECHO is enabled at normal prompt");
    check(kova_vt_session_can_use_native_editor(vt, kova_pty_actor_is_echo_enabled(actor)),
          "native command editor enabled when shell idle and ECHO on");

    // 2. Submit command from native editor -> executes in real shell -> enters password prompt (stty -echo)
    kova_vt_session_set_clock_ms(vt, 5050);
    check(kova_pty_actor_write(actor, reinterpret_cast<const uint8_t*>(cmd1.data()), cmd1.size()),
          "submit command 1 to PTY");

    while (std::chrono::steady_clock::now() < deadline) {
        kova_vt_session_set_clock_ms(vt, 5180);
        (void)kova_pty_actor_pump(actor, 256);
        if (kova_vt_session_block_count(vt) == 2 &&
            kova_vt_session_shell_phase(vt) == KOVA_SHELL_PHASE_COMMAND_IDLE) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    // Verify Block #1 metadata and confirm password prompt (stty -echo) DISABLES native editor!
    kova_command_block_c_t b0{};
    check(kova_vt_session_get_block(vt, 0, &b0) && b0.finished && b0.exit_code == 0,
          "Block #1 completed with exit code 0");
    check(std::string_view(b0.command_line) == "kova build" &&
              std::string_view(b0.cwd) == "/workspace/kova-ui",
          "Block #1 preserved verified OSC 633 command line & OSC 7 cwd");
    check(kova_vt_session_set_block_collapsed(vt, b0.block_id, true),
          "non-destructive block collapse succeeded");

    check(!kova_pty_actor_is_echo_enabled(actor),
          "kernel PTY termios detected stty -echo password prompt");
    check(!kova_vt_session_can_use_native_editor(vt, kova_pty_actor_is_echo_enabled(actor)),
          "native command editor strictly disabled during no-echo password prompt!");

    // 3. Send password -> command 2 fails with exit 42 -> enters ?1049h TUI -> auto raw fallback!
    (void)kova_pty_actor_write(actor, reinterpret_cast<const uint8_t*>(pw.data()), pw.size());
    kova_vt_state_snapshot_c_t snap{};
    while (std::chrono::steady_clock::now() < deadline) {
        kova_vt_session_set_clock_ms(vt, 5300);
        (void)kova_pty_actor_pump(actor, 256);
        if (kova_vt_session_snapshot_state(vt, &snap) && snap.alternate_screen) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    kova_command_block_c_t b1{};
    check(kova_vt_session_get_block(vt, 1, &b1) && b1.finished && b1.exit_code == 42,
          "Block #2 recorded failing exit code 42");
    check(kova_vt_session_shell_phase(vt) == KOVA_SHELL_PHASE_RAW_FALLBACK &&
              !kova_vt_session_can_use_native_editor(vt, true),
          "entering fullscreen TUI (?1049h) automatically falls back to raw terminal mode");

    (void)kova_pty_actor_write(actor, reinterpret_cast<const uint8_t*>(finish.data()), finish.size());
    int exit_code = -1;
    while (std::chrono::steady_clock::now() < deadline) {
        (void)kova_pty_actor_pump(actor, 256);
        if (kova_pty_actor_has_exited(actor, &exit_code)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(exit_code == 0, "shell integration PTY subprocess exited cleanly");
    kova_pty_actor_destroy(actor);
}

/* KOV-1468: O(1) ring-top scrolling, exact CJK search display columns, concurrent-feed search safety,
 * and viewport-first lazy resize reflow over large scrollback */
void test_kov1468_ring_scroll_cjk_search_concurrent_and_lazy_reflow() {
    // 1. Multi-wrap O(1) ring_top scrolling parity across read_row, a11y, URL detect, CSI K/J, and render
    {
        kova_vt_session_t* s = kova_vt_session_create(80, 12);
        for (int i = 0; i < 60; ++i) {
            char line[128]{};
            int n = std::snprintf(
                line, sizeof(line),
                "\x1b[38;2;255;128;64m\x1b[48;5;25mROW_%03d\x1b[0m https://kova.dev/r/%03d 你好\r\n",
                i, i);
            check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(line), static_cast<size_t>(n)),
                  "feed multi-wrap ring scroll line");
        }
        // Bottom row (row 11) is blank cursor row; row 10 has ROW_059, row 0 has ROW_049
        char a11y0[128]{};
        check(kova_terminal_project_a11y_row(s, 0, a11y0, sizeof(a11y0)) > 0 &&
                  std::string_view(a11y0) == "ROW_049 https://kova.dev/r/049 你好",
              "ring-wrapped logical row 0 projects exact a11y UTF-8 text");
        std::vector<kova_vt_cell_c_t> r10(80);
        check(kova_vt_session_read_row(s, 10, r10.data(), 80), "read ring-wrapped row 10");
        check(r10[0].codepoint == 'R' && r10[5].codepoint == '5' && r10[6].codepoint == '9' &&
                  r10[0].fg_rgb == 0x00ff8040u,
              "ring-wrapped row 10 preserves exact codepoints and 24-bit TrueColor fg_rgb");
        char url[128]{};
        check(kova_terminal_detect_url_at(s, 12, 10, url, sizeof(url)) > 0 &&
                  std::string_view(url) == "https://kova.dev/r/059",
              "URL detection maps through ring_top on scrolled row 10");

        // Erase from cursor on row 10 with CSI K after ring wrap
        const std::string_view csi_k = "\x1b[11;8H\x1b[K";
        check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(csi_k.data()), csi_k.size()),
              "CSI K after ring wrap");
        char a11y10[128]{};
        check(kova_terminal_project_a11y_row(s, 10, a11y10, sizeof(a11y10)) > 0 &&
                  std::string_view(a11y10) == "ROW_059",
              "CSI K clears right portion of logical row 10 after ring wrap");

        // Pixel-identical incremental vs full render on ring-wrapped plane
        kova_ui_host_t* host = kova_ui_host_create(640.0f, 320.0f);
        kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
        kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(512, 512);
        kova_gpu_texture_handle_c_t tex_inc{}, tex_full{};
        check(kova_gpu_texture_create(dev, 360, 220, &tex_inc), "create ring inc tex");
        check(kova_gpu_texture_create(dev, 360, 220, &tex_full), "create ring full tex");
        kova_terminal_render_opts_c_t opts{8.0f, 18.0f, 12.0f, 4.0f, -1, -1, -1, -1};
        kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();
        check(kova_terminal_renderer_v2_render_incremental(
                  r2, dev, tex_inc, atlas, s, &opts, 1000, 100, 0, 1, nullptr),
              "ring-wrapped incremental render");
        const std::string_view more = "\x1b[12;1HSCROLL_EXTRA_LINE\r\n";
        check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(more.data()), more.size()),
              "feed extra scroll line");
        check(kova_terminal_renderer_v2_render_incremental(
                  r2, dev, tex_inc, atlas, s, &opts, 1016, 100, 1, 2, nullptr),
              "ring-wrapped incremental render after another scroll");
        check(kova_terminal_render_to_texture(dev, tex_full, atlas, s, &opts, nullptr),
              "ring-wrapped full render");
        std::vector<uint8_t> px_inc(360u * 220u * 4u), px_full(360u * 220u * 4u);
        check(kova_gpu_texture_readback_rgba(dev, tex_inc, px_inc.data(), px_inc.size()) &&
                  kova_gpu_texture_readback_rgba(dev, tex_full, px_full.data(), px_full.size()) &&
                  px_inc == px_full,
              "ring-wrapped incremental render is pixel-identical to full render");
        kova_terminal_renderer_v2_destroy(r2);
        kova_glyph_atlas_destroy(atlas);
        kova_gpu_device_destroy(dev);
        kova_ui_host_destroy(host);
        kova_vt_session_destroy(s);
    }

    // 2. CJK search exact display-column col_start/col_end (primary + hot + compressed scrollback)
    {
        kova_vt_session_t* s = kova_vt_session_create(80, 6);
        // Prefix "ID=001 [日志] " has display width: 7 ("ID=001 ") + 1 ('[') + 4 ("日志") + 2 ("] ") = 14 cols!
        // Needle "中文_KEY_你好" has display width: 4 ("中文") + 5 ("_KEY_") + 4 ("你好") = 13 cols -> [14..27)!
        for (int i = 0; i < 80; ++i) {
            char line[128]{};
            int n = std::snprintf(line, sizeof(line), "ID=%03d [日志] 中文_KEY_你好 tail\r\n", i);
            check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(line), static_cast<size_t>(n)),
                  "feed CJK search line");
        }
        const std::string_view needle = "中文_KEY_你好";
        auto verify_all_matches = [&](const char* phase) {
            kova_vt_search_t* q = kova_vt_search_create(s, needle.data(), needle.size());
            check(q != nullptr, phase);
            while (kova_vt_search_tick(q, 16) == KOVA_SEARCH_RUNNING) {}
            check(kova_vt_search_status(q) == KOVA_SEARCH_COMPLETED, phase);
            const size_t mc = kova_vt_search_match_count(q);
            check(mc == 80u, phase);
            for (size_t i = 0; i < mc; ++i) {
                kova_vt_search_match_c_t m{};
                check(kova_vt_search_get_match(q, i, &m), phase);
                check(m.col_start == 14u && m.col_end == 27u,
                      "CJK search match must report exact display columns [14..27)");
            }
            kova_vt_search_destroy(q);
        };
        verify_all_matches("CJK search with hot + arena scrollback");
        (void)kova_vt_session_idle_compress_scrollback(s);
        verify_all_matches("CJK search after full idle compression");
        kova_vt_session_destroy(s);
    }

    // 3. Concurrent feed (slab eviction + ring growth) & concurrent resize during incremental search
    {
        kova_vt_session_t* s = kova_vt_session_create(40, 5);
        check(kova_vt_session_set_scrollback_budget(s, 80, 16384), "set tight budget for eviction test");
        for (int i = 0; i < 120; ++i) {
            char line[64]{};
            int n = std::snprintf(line, sizeof(line), "CONC_%03d NEEDLE_OK\r\n", i);
            check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(line), static_cast<size_t>(n)),
                  "seed concurrent search lines");
        }
        kova_vt_search_t* q1 = kova_vt_search_create(s, "NEEDLE_OK", 9);
        check(q1 != nullptr, "create concurrent search q1");
        check(kova_vt_search_tick(q1, 8) == KOVA_SEARCH_RUNNING, "initial partial tick");
        // Interleave heavy feeding (evicting slabs & rotating hot window) with ticks
        int feed_seq = 120;
        while (kova_vt_search_status(q1) == KOVA_SEARCH_RUNNING) {
            for (int k = 0; k < 25; ++k) {
                char line[64]{};
                int n = std::snprintf(line, sizeof(line), "LIVE_%03d NEEDLE_OK\r\n", feed_seq++);
                check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(line), static_cast<size_t>(n)),
                      "concurrent feed during active search");
            }
            (void)kova_vt_search_tick(q1, 12);
        }
        check(kova_vt_search_status(q1) == KOVA_SEARCH_COMPLETED &&
                  kova_vt_search_match_count(q1) > 0,
              "concurrent-feed incremental search completed safely without UAF");
        kova_vt_search_destroy(q1);

        // Concurrent resize cancels active search cleanly
        kova_vt_search_t* q2 = kova_vt_search_create(s, "NEEDLE_OK", 9);
        check(kova_vt_search_tick(q2, 4) == KOVA_SEARCH_RUNNING, "q2 running before resize");
        check(kova_vt_session_resize(s, 60, 8), "resize during active search");
        check(kova_vt_search_tick(q2, 8) == KOVA_SEARCH_CANCELED,
              "concurrent resize cancels active search cleanly");
        kova_vt_search_destroy(q2);
        kova_vt_session_destroy(s);
    }

    // 4. Viewport-first lazy resize reflow over large scrollback (20k lines)
    {
        kova_vt_session_t* s = kova_vt_session_create(100, 12);
        check(kova_vt_session_set_scrollback_budget(s, 25000, 64u * 1024u * 1024u),
              "set 25k scrollback budget");
        std::string batch;
        batch.reserve(256u * 1024u);
        for (int i = 0; i < 20000; ++i) {
            batch += "HIST_ROW_00000_ABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789\r\n";
            if (batch.size() >= 196608u) {
                check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(batch.data()), batch.size()),
                      "feed batch");
                batch.clear();
            }
        }
        if (!batch.empty()) {
            check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(batch.data()), batch.size()),
                  "feed final batch");
        }
        const std::string tail = "01234567890123456789012345678901234567890123456789SELECT_ME";
        check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(tail.data()), tail.size()),
              "feed tracked tail line");
        // Cursor is on bottom row 11, cols [50..59)
        check(kova_vt_session_set_tracked_selection(s, 11, 50, 11, 59), "set tracked selection on bottom row");
        check(kova_vt_session_resize(s, 40, 12), "lazy resize 100 -> 40 over 20k scrollback");
        uint32_t sr = 0, sc = 0, er = 0, ec = 0;
        check(kova_vt_session_get_tracked_selection(s, &sr, &sc, &er, &ec),
              "tracked selection preserved after lazy reflow");
        check(sc == 10u && ec == 19u && sr == er,
              "tracked selection wrapped accurately to cols [10..19)");
        check(kova_vt_session_resize(s, 100, 12), "lazy resize 40 -> 100");
        check(kova_vt_session_get_tracked_selection(s, &sr, &sc, &er, &ec) &&
                  sc == 50u && ec == 59u && sr == er,
              "tracked selection unwrapped accurately back to cols [50..59)");
        kova_scrollback_stats_c_t st{};
        check(kova_vt_session_scrollback_stats(s, &st) && st.active_lines >= 19900u,
              "lazy resize preserved untouched historical scrollback rows");
        std::vector<kova_vt_cell_c_t> old_row(100);
        check(kova_vt_session_read_scrollback_row(s, 0, old_row.data(), 100) &&
                  old_row[0].codepoint == 'H' && old_row[4].codepoint == '_',
              "oldest scrollback row remains readable after lazy resize");
        kova_vt_session_destroy(s);
    }

    // 5. Bulk plain-ASCII & styled TrueColor+UTF-8/CJK bypass exact cell-for-cell parity vs 32-byte chunked feed
    {
        auto assert_cell_eq = [](const kova_vt_cell_c_t& a, const kova_vt_cell_c_t& b, const char* msg) {
            check(a.codepoint == b.codepoint && a.fg_rgb == b.fg_rgb && a.bg_rgb == b.bg_rgb &&
                      a.width == b.width && a.attrs == b.attrs && a.reserved == b.reserved,
                  msg);
        };
        std::string styled_stream;
        styled_stream.reserve(16384);
        for (int i = 0; i < 80; ++i) {
            char head[64]{};
            int hn = std::snprintf(head, sizeof(head), "\x1b[38;2;88;166;255m[%03d:", i);
            styled_stream.append(head, static_cast<size_t>(hn));
            styled_stream.append("中文日志]\x1b[0m \x1b[48;2;22;27;34m\x1b[38;2;63;185;80m \xe2\x9c\x93 OK \x1b[0m ");
            styled_stream.append("\x1b[38;5;214m性能测试\x1b[0m \xe2\x86\x92 310\xc2\xb5s   \r\n");
        }
        // Prime both sessions to bottom row first so single-shot feed hits bulk styled bypass
        kova_vt_session_t* bulk_s = kova_vt_session_create(100, 10);
        kova_vt_session_t* ref_s = kova_vt_session_create(100, 10);
        for (int r = 0; r < 12; ++r) {
            std::string p = "PRIME_" + std::to_string(r) + "\r\n";
            check(kova_vt_session_feed(bulk_s, reinterpret_cast<const uint8_t*>(p.data()), p.size()), "prime bulk");
            check(kova_vt_session_feed(ref_s, reinterpret_cast<const uint8_t*>(p.data()), p.size()), "prime ref");
        }
        check(kova_vt_session_feed(bulk_s, reinterpret_cast<const uint8_t*>(styled_stream.data()), styled_stream.size()),
              "feed bulk styled stream");
        for (size_t off = 0; off < styled_stream.size(); off += 32u) {
            const size_t n = std::min<size_t>(32u, styled_stream.size() - off);
            check(kova_vt_session_feed(ref_s, reinterpret_cast<const uint8_t*>(styled_stream.data() + off), n),
                  "feed chunked ref stream");
        }
        kova_scrollback_stats_c_t st_b{}, st_r{};
        check(kova_vt_session_scrollback_stats(bulk_s, &st_b) && kova_vt_session_scrollback_stats(ref_s, &st_r),
              "stats parity");
        check(st_b.active_lines == st_r.active_lines && st_b.active_lines >= 80u,
              "bulk styled bypass scrollback line count matches chunked reference");
        std::vector<kova_vt_cell_c_t> row_b(100), row_r(100);
        for (uint32_t r = 0; r < 10; ++r) {
            check(kova_vt_session_read_row(bulk_s, r, row_b.data(), 100) &&
                      kova_vt_session_read_row(ref_s, r, row_r.data(), 100),
                  "read primary parity row");
            for (uint32_t c = 0; c < 100; ++c) {
                assert_cell_eq(row_b[c], row_r[c], "primary cell parity mismatch vs chunked reference");
            }
        }
        for (uint32_t sidx = 0; sidx < st_b.active_lines; ++sidx) {
            check(kova_vt_session_read_scrollback_row(bulk_s, sidx, row_b.data(), 100) &&
                      kova_vt_session_read_scrollback_row(ref_s, sidx, row_r.data(), 100),
                  "read scrollback parity row");
            for (uint32_t c = 0; c < 100; ++c) {
                assert_cell_eq(row_b[c], row_r[c], "scrollback cell parity mismatch vs chunked reference");
            }
        }
        kova_vt_session_destroy(bulk_s);
        kova_vt_session_destroy(ref_s);
    }
}

} // namespace

int main() {
    test_pty_dsr_reply_and_owner_encoders();
    test_scrollback_reflow_search_and_osc_security();
    test_incremental_dirty_row_renderer_and_dec2026();
    test_layout_hit_test_url_ime_and_a11y();
    test_real_pty_shell_integration_blocks_and_native_editor_gating();
    test_kov1468_ring_scroll_cjk_search_concurrent_and_lazy_reflow();
    std::puts("PASS: Kova Terminal Stage 2 (KOV-1004, 1005, 1006, 1008, 1009, 1010, 1468) all tests passed");
    return 0;
}
