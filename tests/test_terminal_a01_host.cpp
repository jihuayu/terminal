#include "kova/ffi/kova_terminal_abi.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

void check(bool cond, const char* msg) {
    if (!cond) {
        throw std::runtime_error(std::string("terminal_a01_host check failed: ") + msg);
    }
}

std::string dump_screen_text(const kova_vt_session_t* vt) {
    kova_vt_state_snapshot_c_t st{};
    if (!kova_vt_session_snapshot_state(vt, &st)) return {};
    std::vector<kova_vt_cell_c_t> row(st.cols);
    std::string out;
    for (uint32_t r = 0; r < st.rows; ++r) {
        if (!kova_vt_session_read_row(vt, r, row.data(), row.size())) continue;
        for (uint32_t c = 0; c < st.cols; ++c) {
            uint32_t cp = row[c].codepoint;
            if (cp >= 32 && cp < 127) {
                out.push_back(static_cast<char>(cp));
            } else if (cp == 0) {
                out.push_back(' ');
            }
        }
        out.push_back('\n');
    }
    return out;
}

bool wait_for_screen_substring(kova_pty_actor_t* actor,
                               std::string_view needle,
                               int timeout_ms = 8000) {
    kova_vt_session_t* vt = kova_pty_actor_vt_session(actor);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        (void)kova_pty_actor_pump(actor, 65536);
        if (dump_screen_text(vt).find(needle) != std::string::npos) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return dump_screen_text(vt).find(needle) != std::string::npos;
}

bool wait_for_exit_and_drain(kova_pty_actor_t* actor, int* out_code, int timeout_ms = 8000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        (void)kova_pty_actor_pump(actor, 65536);
        if (kova_pty_actor_has_exited(actor, out_code)) {
            for (int i = 0; i < 32; ++i) {
                if (kova_pty_actor_pump(actor, 65536) == 0) break;
            }
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return kova_pty_actor_has_exited(actor, out_code);
}

/* 1. WorkbenchV3 send_input_to_owner writes to bound PTY actor (not directly into VT screen!) */
void test_workbench_v3_routes_input_to_bound_pty() {
#if defined(_WIN32)
    const char* argv[] = {KOVA_PTY_TEST_CHILD, "hello", nullptr};
    kova_pty_actor_t* actor = kova_pty_actor_spawn(KOVA_PTY_TEST_CHILD, argv, 80, 24, 65536);
    const std::string_view input = "workbench_pty_ok\r";
#else
    const char* argv[] = {"/bin/sh", "-c",
                          "printf 'PTY_HELLO\\n'; read line; printf 'GOT:%s\\n' \"$line\"",
                          nullptr};
    kova_pty_actor_t* actor = kova_pty_actor_spawn("/bin/sh", argv, 80, 24, 65536);
    const std::string_view input = "workbench_pty_ok\n";
#endif
    check(actor != nullptr, "spawn PTY child for workbench routing test");
    check(wait_for_screen_substring(actor, "PTY_HELLO"), "initial child prompt visible");

    kova_vt_session_t* vt = kova_pty_actor_vt_session(actor);
    kova_terminal_workbench_v3_t* wb = kova_terminal_workbench_v3_create();
    check(wb != nullptr, "create workbench v3");
    check(kova_terminal_workbench_v3_open_pane(wb, 1, 1, vt, 0), "open pane 1");
    check(kova_terminal_workbench_v3_bind_pane_pty(wb, 1, actor), "bind pane 1 to real PTY actor");

    // Input must travel through PTY master -> child process -> child stdout -> VT!
    check(kova_terminal_workbench_v3_send_input_to_owner(
              wb, reinterpret_cast<const uint8_t*>(input.data()), input.size()),
          "send_input_to_owner writes to bound PTY actor");

    check(wait_for_screen_substring(actor, "GOT:workbench_pty_ok"),
          "child received workbench input over PTY and echoed GOT:workbench_pty_ok");

    int exit_code = -1;
    check(wait_for_exit_and_drain(actor, &exit_code), "child exited cleanly");
    check(exit_code == 0, "child exit code 0");

    kova_terminal_workbench_v3_destroy(wb);
    kova_pty_actor_destroy(actor);
}

/* 2. DSR (\x1b[5n, \x1b[6n) and DA (\x1b[c) replies flush back into PTY master */
void test_dsr_and_da_replies_flush_to_pty_master() {
#if defined(_WIN32)
    const char* argv[] = {KOVA_PTY_TEST_CHILD, "hello", nullptr};
    kova_pty_actor_t* actor = kova_pty_actor_spawn(KOVA_PTY_TEST_CHILD, argv, 80, 24, 65536);
#else
    const char* argv[] = {"/bin/sh", "-c", "printf 'PTY_HELLO\\n'; read line", nullptr};
    kova_pty_actor_t* actor = kova_pty_actor_spawn("/bin/sh", argv, 80, 24, 65536);
#endif
    check(actor != nullptr, "spawn PTY child for DSR/DA reply flush test");
    check(wait_for_screen_substring(actor, "PTY_HELLO"), "child started");

    kova_vt_session_t* vt = kova_pty_actor_vt_session(actor);
    const std::string queries = "\x1b[5n\x1b[6n\x1b[c";
    check(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(queries.data()), queries.size()),
          "feed DSR/CPR/DA queries");

    // Verify kova_pty_actor_flush_vt_replies flushes replies to PTY master and clears reply queue
    const size_t flushed = kova_pty_actor_flush_vt_replies(actor);
    check(flushed >= 10, "DSR + CPR + DA reply bytes flushed to PTY master");

    uint8_t leftover[64]{};
    check(kova_vt_session_drain_pty_reply(vt, leftover, sizeof(leftover)) == 0,
          "reply queue emptied after flush_vt_replies");

    // Verify kova_pty_actor_pump ALSO flushes pending replies even when rx_ring has 0 new bytes
    const std::string da_only = "\x1b[c";
    check(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(da_only.data()), da_only.size()),
          "feed DA query");
    (void)kova_pty_actor_pump(actor, 4096);
    check(kova_vt_session_drain_pty_reply(vt, leftover, sizeof(leftover)) == 0,
          "kova_pty_actor_pump flushed pending DA reply even with 0 rx bytes");

    kova_pty_actor_destroy(actor);
}

/* 3. Real OS Shell spawn with TERM=xterm-256color, COLORTERM=truecolor, resize & graceful exit */
void test_real_shell_env_resize_and_graceful_exit() {
#if defined(_WIN32)
    SetEnvironmentVariableA("TERM", "xterm-256color");
    SetEnvironmentVariableA("COLORTERM", "truecolor");

    char found[MAX_PATH]{};
    const char* shell = "cmd.exe";
    const char* argv_pwsh[] = {"pwsh.exe", "-NoLogo", "-NoProfile", "-Command",
                               "Write-Output \"SHELL_ENV:$($env:TERM)|$($env:COLORTERM)\"; exit 0",
                               nullptr};
    const char* argv_ps[] = {"powershell.exe", "-NoLogo", "-NoProfile", "-Command",
                             "Write-Output \"SHELL_ENV:$($env:TERM)|$($env:COLORTERM)\"; exit 0",
                             nullptr};
    const char* argv_cmd[] = {"cmd.exe", "/C", "echo SHELL_ENV:%TERM%|%COLORTERM%", nullptr};
    const char* const* argv = argv_cmd;
    if (SearchPathA(nullptr, "pwsh.exe", nullptr, MAX_PATH, found, nullptr) > 0) {
        shell = "pwsh.exe";
        argv = argv_pwsh;
    } else if (SearchPathA(nullptr, "powershell.exe", nullptr, MAX_PATH, found, nullptr) > 0) {
        shell = "powershell.exe";
        argv = argv_ps;
    }
#else
    setenv("TERM", "xterm-256color", 1);
    setenv("COLORTERM", "truecolor", 1);
    const char* shell = "/bin/sh";
    const char* argv[] = {"/bin/sh", "-c", "printf 'SHELL_ENV:%s|%s\\n' \"$TERM\" \"$COLORTERM\"", nullptr};
#endif

    kova_pty_actor_t* actor = kova_pty_actor_spawn(shell, argv, 90, 28, 262144);
    check(actor != nullptr, "spawn real OS shell");

    // Exercise live PTY + VT resize
    check(kova_pty_actor_resize(actor, 110, 34), "resize PTY + VT session to 110x34");
    kova_vt_state_snapshot_c_t st{};
    check(kova_vt_session_snapshot_state(kova_pty_actor_vt_session(actor), &st), "snapshot VT state");
    check(st.cols == 110 && st.rows == 34, "VT grid resized cleanly to 110x34");

    int exit_code = -1;
    check(wait_for_exit_and_drain(actor, &exit_code, 12000), "real shell exited gracefully");
    check(exit_code == 0, "real shell exit code 0");

    const std::string screen = dump_screen_text(kova_pty_actor_vt_session(actor));
    check(screen.find("SHELL_ENV:xterm-256color|truecolor") != std::string::npos,
          "real shell inherited TERM=xterm-256color and COLORTERM=truecolor");

    kova_pty_actor_destroy(actor);
}

/* 4. DEC 2026 synchronized output hold + timeout fallback + zero redraw when idle */
void test_dec_2026_sync_hold_and_idle_skip() {
    kova_ui_host_t* host = kova_ui_host_create(640.0f, 360.0f);
    check(host != nullptr, "create ui host");
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    check(dev != nullptr, "create gpu device");
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(512, 512);
    check(atlas != nullptr, "create glyph atlas");
    kova_gpu_texture_handle_c_t tex{};
    check(kova_gpu_texture_create(dev, 640, 360, &tex), "create gpu texture");
    kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();
    check(r2 != nullptr, "create renderer v2");
    kova_vt_session_t* vt = kova_vt_session_create(60, 16);
    check(vt != nullptr, "create vt session");

    kova_terminal_render_opts_c_t opts{};
    opts.cell_width_px = 9.0f;
    opts.cell_height_px = 18.0f;
    opts.font_size_px = 14.0f;
    opts.padding_px = 8.0f;
    opts.sel_start_col = -1;
    opts.sel_start_row = -1;
    opts.sel_end_col = -1;
    opts.sel_end_row = -1;

    kova_vt_session_set_clock_ms(vt, 100);
    const std::string sync_begin = "\x1b[?2026hSynchronized Frame";
    check(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(sync_begin.data()), sync_begin.size()),
          "feed DEC 2026 start");

    kova_terminal_render_v2_stats_c_t st1{};
    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex, atlas, vt, &opts, 120, 50, 1, 2, &st1),
          "render during DEC 2026 hold");
    check(st1.held_by_sync_2026 && st1.dirty_rows_painted == 0,
          "DEC 2026 holds presentation before timeout");

    // Past 50ms timeout fallback -> must paint!
    kova_terminal_render_v2_stats_c_t st2{};
    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex, atlas, vt, &opts, 175, 50, 1, 2, &st2),
          "render after DEC 2026 timeout");
    check(!st2.held_by_sync_2026 && !st2.skipped_idle && st2.dirty_rows_painted > 0,
          "DEC 2026 timeout fallback paints frame");

    // Idle frame with zero new VT mutations -> skipped_idle == true
    kova_terminal_render_v2_stats_c_t st3{};
    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex, atlas, vt, &opts, 190, 50, 2, 3, &st3),
          "render idle frame");
    check(st3.skipped_idle && st3.dirty_rows_painted == 0,
          "idle frame skipped with zero dirty rows painted");

    kova_vt_session_destroy(vt);
    kova_terminal_renderer_v2_destroy(r2);
    kova_gpu_texture_release(dev, tex);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
}

}  // namespace

int main() {
    test_workbench_v3_routes_input_to_bound_pty();
    test_dsr_and_da_replies_flush_to_pty_master();
    test_real_shell_env_resize_and_graceful_exit();
    test_dec_2026_sync_hold_and_idle_skip();
    std::printf("[PASS] kova_terminal_a01_host_tests: 4/4 passed\n");
    return 0;
}
