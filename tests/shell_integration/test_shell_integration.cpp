#include "kova/ffi/kova_terminal_abi.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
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
        throw std::runtime_error(std::string("terminal_shell_integration check failed: ") + msg);
    }
}

void feed_str(kova_vt_session_t* vt, std::string_view s) {
    check(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(s.data()), s.size()),
          "vt_session_feed succeeded");
}

std::string read_file_text(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    check(in.good(), ("asset file readable: " + path).c_str());
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/* 1. Verify all 4 versioned shell integration script bundles exist, honor opt-out & preserve user config */
void test_shell_integration_script_assets() {
    const std::string root = std::string(KOVA_TERMINAL_SOURCE_DIR) + "/assets/shell-integration";

    const std::string bash = read_file_text(root + "/bash/kova-bash.sh");
    check(bash.find("kova-shell-integration v1") != std::string::npos, "bash version header");
    check(bash.find("KOVA_SHELL_INTEGRATION") != std::string::npos, "bash opt-out guard");
    check(bash.find(".bashrc") != std::string::npos, "bash preserves user .bashrc");
    check(bash.find("133;A") != std::string::npos && bash.find("133;B") != std::string::npos &&
              bash.find("133;C") != std::string::npos && bash.find("133;D") != std::string::npos &&
              bash.find("7;file://") != std::string::npos,
          "bash emits OSC 7 & 133;A/B/C/D");

    const std::string zshenv = read_file_text(root + "/zsh/.zshenv");
    const std::string zshrc = read_file_text(root + "/zsh/.zshrc");
    check(zshenv.find("KOVA_ORIGINAL_ZDOTDIR") != std::string::npos, "zshenv transparent proxy");
    check(zshrc.find("export ZDOTDIR=\"${KOVA_ORIGINAL_ZDOTDIR}\"") != std::string::npos &&
              zshrc.find("unset ZDOTDIR") != std::string::npos,
          "zshrc restores user ZDOTDIR cleanly");
    check(zshrc.find("133;A") != std::string::npos && zshrc.find("133;B") != std::string::npos &&
              zshrc.find("133;C") != std::string::npos && zshrc.find("133;D") != std::string::npos &&
              zshrc.find("7;file://") != std::string::npos,
          "zsh emits OSC 7 & 133;A/B/C/D");

    const std::string fish = read_file_text(root + "/fish/vendor_conf.d/kova-shell-integration.fish");
    check(fish.find("kova-shell-integration v1") != std::string::npos, "fish version header");
    check(fish.find("fish_preexec") != std::string::npos && fish.find("fish_postexec") != std::string::npos &&
              fish.find("fish_prompt") != std::string::npos,
          "fish vendor_conf.d hooks");

    const std::string pwsh = read_file_text(root + "/pwsh/kova-pwsh.ps1");
    check(pwsh.find("kova-shell-integration v1") != std::string::npos, "pwsh version header");
    check(pwsh.find("__KovaOrigPrompt") != std::string::npos, "pwsh preserves existing prompt function");
    check(pwsh.find("KOVA_SHELL_INTEGRATION") != std::string::npos, "pwsh opt-out guard");
    check(pwsh.find("133;A") != std::string::npos && pwsh.find("133;B") != std::string::npos &&
              pwsh.find("133;C") != std::string::npos && pwsh.find("133;D") != std::string::npos &&
              pwsh.find("7;$osc7") != std::string::npos && pwsh.find("file://") != std::string::npos,
          "pwsh emits OSC 7 & 133;A/B/C/D");
}

/* 2. Sticky Command Header + GPU overlay render + click-to-jump + alt-screen auto-hide */
void test_sticky_header_render_click_and_alt_hide() {
    kova_vt_session_t* vt = kova_vt_session_create(80, 10);
    check(vt != nullptr, "create vt session");
    kova_vt_session_set_shell_integration(vt, true);

    // Block #1: quick command (fits entirely in 10-row viewport -> sticky header must be hidden)
    kova_vt_session_set_clock_ms(vt, 100);
    feed_str(vt, "\x1b]7;file://devhost/workspace/app\x07\x1b]133;A\x07$ \x1b]133;B\x07" "echo first\x1b]633;E;echo first\x07\x1b]133;C\x07\r\n");
    feed_str(vt, "FIRST_OUT\r\n");
    kova_vt_session_set_clock_ms(vt, 125);
    feed_str(vt, "\x1b]133;D;0\x07");

    kova_terminal_sticky_header_c_t sh{};
    char cmd_buf[128]{};
    check(kova_vt_session_sticky_header_state(vt, &sh, cmd_buf, sizeof(cmd_buf)), "query sticky after short block");
    check(!sh.visible, "sticky header hidden when block prompt is visible in viewport");

    // Block #2: long command with 35 lines of output
    kova_vt_session_set_clock_ms(vt, 1000);
    feed_str(vt, "\x1b]133;A\x07$ \x1b]133;B\x07" "cargo test --workspace\x1b]633;E;cargo test --workspace\x07\x1b]133;C\x07\r\n");
    for (int i = 0; i < 35; ++i) {
        char line[64];
        std::snprintf(line, sizeof(line), "TEST_LINE_%02d ok\r\n", i);
        feed_str(vt, line);
    }
    kova_vt_session_set_clock_ms(vt, 1250);
    feed_str(vt, "\x1b]133;D;0\x07");

    // Block #3: failing command (exit 2)
    kova_vt_session_set_clock_ms(vt, 2000);
    feed_str(vt, "\x1b]133;A\x07$ \x1b]133;B\x07make lint\x1b]633;E;make lint\x07\x1b]133;C\x07\r\n");
    feed_str(vt, "lint error 1\r\nlint error 2\r\n");
    kova_vt_session_set_clock_ms(vt, 2090);
    feed_str(vt, "\x1b]133;D;2\x07");

    // Prompt #4 (active empty prompt at bottom)
    feed_str(vt, "\x1b]133;A\x07$ \x1b]133;B\x07");

    check(kova_vt_session_block_count(vt) == 4, "4 blocks indexed");

    // At live bottom (offset=0), Block #2's tail still covers row 0 -> sticky header pins Block #2!
    check(kova_vt_session_sticky_header_state(vt, &sh, cmd_buf, sizeof(cmd_buf)), "query sticky at bottom");
    check(sh.visible && sh.block_id == 2, "sticky header pins block #2 while its output still covers row 0");

    // Scroll up 20 lines into middle of Block #2's long output!
    const uint32_t scrolled = kova_vt_session_set_scroll_offset(vt, 20);
    check(scrolled == 20, "scrolled up 20 lines");
    check(kova_vt_session_sticky_header_state(vt, &sh, cmd_buf, sizeof(cmd_buf)), "query sticky inside block 2");
    check(sh.visible && sh.block_id == 2, "sticky header shows block #2");
    check(std::string_view(cmd_buf) == "cargo test --workspace", "sticky command text matches");
    check(sh.finished && sh.exit_code == 0 && sh.duration_ms == 250, "sticky badge exit=0 dur=250ms");

    // Render GPU frame with sticky header active and verify row 0 paints elevated bar
    kova_ui_host_t* host = kova_ui_host_create(720.0f, 240.0f);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(512, 512);
    kova_gpu_texture_handle_c_t tex{};
    check(kova_gpu_texture_create(dev, 720, 240, &tex), "create gpu texture");
    kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();

    kova_terminal_render_opts_c_t opts{};
    opts.cell_width_px = 8.5f;
    opts.cell_height_px = 20.0f;
    opts.font_size_px = 14.0f;
    opts.padding_px = 6.0f;
    opts.sel_start_col = -1;
    opts.sel_start_row = -1;
    opts.sel_end_col = -1;
    opts.sel_end_row = -1;

    kova_terminal_render_v2_stats_c_t rst{};
    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex, atlas, vt, &opts, 3000, 50, 1, 2, &rst),
          "render frame with sticky header");
    check(!rst.skipped_idle && rst.dirty_rows_painted > 0, "sticky header frame painted");

    std::vector<uint8_t> rgba_sticky(720u * 240u * 4u);
    check(kova_gpu_texture_readback_rgba(dev, tex, rgba_sticky.data(), rgba_sticky.size()), "readback sticky");
    // Sample elevated header surface background at row 0 (x=400, y=10 -> inside row 0 padding+cell_h)
    const size_t px_off = (10u * 720u + 400u) * 4u;
    check(rgba_sticky[px_off + 0] > 0x0d && rgba_sticky[px_off + 2] > 0x17,
          "row 0 shows elevated sticky header background surface");

    // Clicking sticky header jumps directly to Block #2's prompt row -> sticky header auto-hides!
    const uint64_t clicked_id = kova_vt_session_click_sticky_header(vt);
    check(clicked_id == 2, "click sticky header returns block 2");
    check(kova_vt_session_sticky_header_state(vt, &sh, cmd_buf, sizeof(cmd_buf)), "query sticky after click");
    check(!sh.visible, "sticky header hides once jumped back to block #2 prompt start");

    // Alternate screen (?1049h) must ALWAYS auto-hide sticky header!
    check(kova_vt_session_set_scroll_offset(vt, 20) == 20, "re-scroll into block 2");
    feed_str(vt, "\x1b[?1049hVIM_ALT_SCREEN");
    check(kova_vt_session_sticky_header_state(vt, &sh, cmd_buf, sizeof(cmd_buf)), "query sticky in alt screen");
    check(!sh.visible, "sticky header auto-hides in alternate screen");
    feed_str(vt, "\x1b[?1049l");

    // Verify Cmd/Ctrl + Up / Down prompt navigation jumps cleanly across blocks 4 -> 3 -> 2 -> 1 -> 2 -> 3
    check(kova_vt_session_snap_to_bottom(vt) || kova_vt_session_scroll_offset(vt) == 0, "start at bottom");
    const uint64_t j1 = kova_vt_session_jump_prompt(vt, -1);
    check(j1 == 3 || j1 == 2, "Ctrl+Up jumps to previous prompt above viewport");
    uint64_t prev_j = j1;
    uint64_t oldest_j = j1;
    for (int step = 0; step < 6; ++step) {
        uint64_t nxt = kova_vt_session_jump_prompt(vt, -1);
        if (nxt == 0) break;
        check(nxt < prev_j, "Ctrl+Up monotonically navigates to older prompts");
        prev_j = nxt;
        oldest_j = nxt;
    }
    check(oldest_j == 1, "Ctrl+Up reached oldest block #1");
    const uint64_t down1 = kova_vt_session_jump_prompt(vt, 1);
    check(down1 > oldest_j, "Ctrl+Down navigates forward to newer prompt");

    // Verify Block Copy: pure output (excluding prompt) vs command + output + collapse/expand
    char out_pure[4096]{};
    const size_t pure_len = kova_vt_session_copy_block_output(vt, 2, false, out_pure, sizeof(out_pure));
    check(pure_len > 100, "block #2 pure output extracted");
    const std::string_view pure_sv(out_pure, pure_len);
    check(pure_sv.find("TEST_LINE_00 ok") != std::string_view::npos &&
              pure_sv.find("TEST_LINE_34 ok") != std::string_view::npos,
          "pure output includes first & last output lines spanning scrollback+primary");
    check(pure_sv.find("cargo test --workspace") == std::string_view::npos &&
              pure_sv.find("$ ") == std::string_view::npos,
          "pure output excludes prompt and command line");

    char out_full[4096]{};
    const size_t full_len = kova_vt_session_copy_block_output(vt, 2, true, out_full, sizeof(out_full));
    const std::string_view full_sv(out_full, full_len);
    check(full_sv.rfind("cargo test --workspace\nTEST_LINE_00 ok", 0) == 0,
          "copy command+output prepends command line cleanly");

    // Block collapse/expand toggle
    check(kova_vt_session_toggle_block_collapsed(vt, 2) == true, "collapse block 2");
    check(kova_vt_session_toggle_block_collapsed(vt, 2) == false, "expand block 2");

    // Save/restore OS clipboard around copy_block_to_clipboard test
    std::vector<uint8_t> saved_cb;
    const int64_t prev_cb_len = kova_terminal_clipboard_get_utf8(nullptr, 0);
    if (prev_cb_len > 0 && prev_cb_len < 65536) {
        saved_cb.resize(static_cast<size_t>(prev_cb_len));
        (void)kova_terminal_clipboard_get_utf8(saved_cb.data(), saved_cb.size());
    }
    check(kova_vt_session_copy_block_to_clipboard(vt, 1, false), "copy block 1 output to clipboard");
    uint8_t got_cb[256]{};
    const int64_t got_n = kova_terminal_clipboard_get_utf8(got_cb, sizeof(got_cb));
    check(got_n > 0 && std::string_view(reinterpret_cast<const char*>(got_cb), static_cast<size_t>(got_n)) == "FIRST_OUT",
          "clipboard received pure block #1 output");
    if (!saved_cb.empty()) {
        (void)kova_terminal_clipboard_set_utf8(saved_cb.data(), saved_cb.size());
    }

    kova_terminal_renderer_v2_destroy(r2);
    kova_gpu_texture_release(dev, tex);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
    kova_vt_session_destroy(vt);
}

/* 3. Real live shell-integration OSC 7 + OSC 133 smoke test over ConPTY / PTY */
void test_live_shell_integration_osc_smoke() {
#if defined(_WIN32)
    char found[MAX_PATH]{};
    const char* shell = nullptr;
    if (SearchPathA(nullptr, "pwsh.exe", nullptr, MAX_PATH, found, nullptr) > 0) {
        shell = "pwsh.exe";
    } else if (SearchPathA(nullptr, "powershell.exe", nullptr, MAX_PATH, found, nullptr) > 0) {
        shell = "powershell.exe";
    } else {
        return;  // Neither pwsh nor powershell available
    }

    const std::string script = std::string(KOVA_TERMINAL_SOURCE_DIR) + "/assets/shell-integration/pwsh/kova-pwsh.ps1";
    const std::string ps_cmd =
        "$env:KOVA_SHELL_INTEGRATION='1'; "
        ". '" + script + "'; "
        "[Console]::Write((prompt)); "
        "Invoke-KovaPreexec 'Write-Output KOVA_SI_PWSH_OK'; "
        "Write-Output 'KOVA_SI_PWSH_OK'; "
        "[Console]::Write((prompt)); "
        "exit 0";
    const char* argv[] = {shell, "-NoLogo", "-NoProfile", "-Command", ps_cmd.c_str(), nullptr};
    kova_pty_actor_t* actor = kova_pty_actor_spawn(shell, argv, 100, 24, 262144);
    check(actor != nullptr, "spawn real pwsh with kova-pwsh.ps1");
#else
    const std::string script = std::string(KOVA_TERMINAL_SOURCE_DIR) + "/assets/shell-integration/bash/kova-bash.sh";
    const std::string sh_cmd =
        "export KOVA_SHELL_INTEGRATION=1; source '" + script + "'; "
        "__kova_precmd; printf '\\033]133;B\\007'; "
        "printf '\\033]633;E;echo KOVA_SI_BASH_OK\\007\\033]133;C\\007\\r\\n'; "
        "echo KOVA_SI_BASH_OK; __KOVA_CMD_RUNNING=1; __kova_precmd; exit 0";
    const char* argv[] = {"/bin/bash", "-c", sh_cmd.c_str(), nullptr};
    kova_pty_actor_t* actor = kova_pty_actor_spawn("/bin/bash", argv, 100, 24, 262144);
    check(actor != nullptr, "spawn real bash with kova-bash.sh");
#endif

    kova_vt_session_t* vt = kova_pty_actor_vt_session(actor);
    kova_vt_session_set_shell_integration(vt, true);

    int exit_code = -1;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
    while (std::chrono::steady_clock::now() < deadline) {
        (void)kova_pty_actor_pump(actor, 65536);
        if (kova_pty_actor_has_exited(actor, &exit_code)) {
            for (int i = 0; i < 32; ++i) {
                if (kova_pty_actor_pump(actor, 65536) == 0) break;
            }
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(exit_code == 0, "live shell integration script exited with 0");

    char cwd_buf[256]{};
    const size_t cwd_len = kova_vt_session_current_cwd(vt, cwd_buf, sizeof(cwd_buf));
    check(cwd_len > 1, "live shell emitted OSC 7 CWD");

    const size_t blk_count = kova_vt_session_block_count(vt);
    check(blk_count >= 1, "live shell emitted OSC 133 command block");
    kova_command_block_c_t b0{};
    check(kova_vt_session_get_block(vt, 0, &b0), "read live block 0");
    check(b0.finished && b0.exit_code == 0, "live block 0 finished cleanly with exit_code=0");
    check(std::string_view(b0.command_line).find("KOVA_SI_") != std::string_view::npos,
          "live block 0 captured explicit OSC 633;E command line");

    kova_pty_actor_destroy(actor);
}

}  // namespace

int main() {
    try {
        test_shell_integration_script_assets();
        test_sticky_header_render_click_and_alt_hide();
        test_live_shell_integration_osc_smoke();
        std::printf("[PASS] kova_terminal_shell_integration_tests: 3/3 passed\n");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[FAIL] %s\n", e.what());
        return 1;
    }
}
