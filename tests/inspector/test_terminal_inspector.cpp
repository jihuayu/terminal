#include "kova/ffi/kova_terminal_abi.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

namespace {

int g_checks = 0;

void check_impl(bool cond, const char* expr, const char* msg, int line) {
    ++g_checks;
    if (!cond) {
        std::fprintf(stderr, "[FAIL] test_terminal_inspector.cpp:%d: %s (%s)\n", line, msg, expr);
        std::exit(1);
    }
}

#define CHECK(cond, msg) check_impl((cond), #cond, (msg), __LINE__)

void feed_str(kova_vt_session_t* s, std::string_view sv) {
    CHECK(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(sv.data()), sv.size()), "feed vt stream");
}

void test_inspector_five_panels_and_secret_masking() {
    kova_vt_session_t* s = kova_vt_session_create(100, 24);
    CHECK(s != nullptr, "create vt session");

    // Feed styled wide CJK char + OSC 8 hyperlink + compiler error coordinate
    feed_str(s, "\x1b[1;38;2;255;128;64;48;2;16;32;48m\xe4\xbd\xa0\x1b[0m "
                "\x1b]8;;https://kova.dev/inspector\x07" "DOCS\x1b]8;;\x07 "
                "x/terminal/core/vt_engine.kova:128:15\r\n");

    // Panel 1: Hover Cell Inspector (wide CJK cell, wide continuation, OSC 8 link, compiler error link)
    kova_inspector_cell_info_c_t cell{};
    char link[256]{};
    CHECK(kova_terminal_inspector_inspect_cell(s, 0, 0, &cell, link, sizeof(link)), "inspect wide CJK cell");
    CHECK(cell.codepoint == 0x4F60 && cell.display_width == 2 && !cell.is_wide_cont,
          "wide CJK U+4F60 display_width=2");
    CHECK(cell.fg_rgb == 0xFF8040 && cell.bg_rgb == 0x102030 && (cell.attrs & KOVA_VT_ATTR_BOLD) != 0,
          "SGR TrueColor fg/bg + Bold attr extracted accurately");

    CHECK(kova_terminal_inspector_inspect_cell(s, 1, 0, &cell, link, sizeof(link)), "inspect wide cont cell");
    CHECK(cell.is_wide_cont && cell.display_width == 0, "wide continuation cell flagged accurately");

    CHECK(kova_terminal_inspector_inspect_cell(s, 4, 0, &cell, link, sizeof(link)), "inspect OSC 8 cell");
    CHECK(cell.hyperlink_kind == KOVA_HOVER_TARGET_EXPLICIT_OSC8_URL &&
              std::string_view(link) == "https://kova.dev/inspector",
          "OSC 8 hyperlink surfaced in cell inspector");

    CHECK(kova_terminal_inspector_inspect_cell(s, 14, 0, &cell, link, sizeof(link)), "inspect compiler error cell");
    CHECK(cell.hyperlink_kind == KOVA_HOVER_TARGET_FILE_LINE_COL &&
              std::string_view(link) == "x/terminal/core/vt_engine.kova" &&
              cell.hyperlink_line == 128 && cell.hyperlink_col == 15,
          "compiler error coordinate surfaced in cell inspector");

    // Panel 2: Live VT Modes & DECSTBM Margins
    feed_str(s, "\x1b[?1h\x1b[?2004h\x1b[?1004h\x1b[?1006h\x1b[?2026h\x1b[3;20r");
    kova_inspector_modes_c_t modes{};
    CHECK(kova_terminal_inspector_snapshot_modes(s, 0x0B, &modes), "snapshot modes");
    CHECK(modes.cols == 100 && modes.rows == 24, "cols/rows match");
    CHECK(modes.app_cursor_keys && modes.bracketed_paste && modes.focus_reporting &&
              modes.mouse_sgr_1006 && modes.sync_output_2026 && !modes.alternate_screen,
          "all active DEC private modes reflected accurately");
    CHECK(modes.scroll_top == 2 && modes.scroll_bottom == 19 && modes.kitty_kbd_flags == 0x0B,
          "DECSTBM margins (3..20 -> 0-based 2..19) & Kitty kbd flags reflected");
    CHECK(modes.auto_wrap && !modes.origin_mode, "DECAWM default true, DECOM default false");

    // Verify live DECAWM (?7) & DECOM (?6) mode transitions (wired from VtSessionObj)
    feed_str(s, "\x1b[?7l\x1b[?6h");
    CHECK(kova_terminal_inspector_snapshot_modes(s, 0x0B, &modes), "snapshot after DECAWM off + DECOM on");
    CHECK(!modes.auto_wrap && modes.origin_mode, "DECAWM=false and DECOM=true reflected live");
    feed_str(s, "\x1b[?7h\x1b[?6l");
    CHECK(kova_terminal_inspector_snapshot_modes(s, 0x0B, &modes), "snapshot after DECAWM on + DECOM off");
    CHECK(modes.auto_wrap && !modes.origin_mode, "DECAWM=true and DECOM=false restored live");

    // Panel 3: TX/RX VT Escape Sequence Decoder (zero overhead when closed, pause/filter, auto secret masking)
    kova_terminal_inspector_t* ins = kova_terminal_inspector_create(8);
    CHECK(ins != nullptr && !kova_terminal_inspector_is_open(ins), "inspector starts closed");

    const std::string_view csi_chunk = "\x1b[38;2;88;166;255m";
    const std::string_view osc_chunk = "\x1b]7;file://host/repo\x07";
    const std::string_view tx_plain = "ls -la\r";
    const std::string_view tx_secret = "MyTopSecretPass123!\r";

    // Zero overhead when closed: 1000 calls return false & store 0 traces!
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000; ++i) {
        CHECK(!kova_terminal_inspector_record_trace(
                  ins, s, KOVA_TRACE_DIR_RX, reinterpret_cast<const uint8_t*>(csi_chunk.data()),
                  csi_chunk.size(), 1000 + static_cast<uint64_t>(i), true),
              "closed inspector records 0 traces");
    }
    const double closed_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(kova_terminal_inspector_trace_count(ins) == 0 && closed_ms < 5.0,
          "closed inspector has zero trace retention & near-zero overhead");

    // Open inspector and verify decoding, pause/resume, direction/category filtering, and secret masking
    kova_terminal_inspector_set_open(ins, true);
    CHECK(kova_terminal_inspector_is_open(ins), "inspector opened");
    CHECK(kova_terminal_inspector_record_trace(
              ins, s, KOVA_TRACE_DIR_RX, reinterpret_cast<const uint8_t*>(csi_chunk.data()),
              csi_chunk.size(), 2000, true),
          "record RX CSI");
    CHECK(kova_terminal_inspector_record_trace(
              ins, s, KOVA_TRACE_DIR_RX, reinterpret_cast<const uint8_t*>(osc_chunk.data()),
              osc_chunk.size(), 2001, true),
          "record RX OSC");
    CHECK(kova_terminal_inspector_record_trace(
              ins, s, KOVA_TRACE_DIR_TX, reinterpret_cast<const uint8_t*>(tx_plain.data()),
              tx_plain.size(), 2002, true),
          "record normal TX");

    // Pause drops incoming traces cleanly
    kova_terminal_inspector_set_trace_paused(ins, true);
    CHECK(!kova_terminal_inspector_record_trace(
              ins, s, KOVA_TRACE_DIR_RX, reinterpret_cast<const uint8_t*>(csi_chunk.data()),
              csi_chunk.size(), 2003, true),
          "paused inspector drops trace");
    kova_terminal_inspector_set_trace_paused(ins, false);

    // Automatic secret masking when PTY echo is off!
    CHECK(kova_terminal_inspector_record_trace(
              ins, s, KOVA_TRACE_DIR_TX, reinterpret_cast<const uint8_t*>(tx_secret.data()),
              tx_secret.size(), 2004, false),
          "record echo-off TX masked");

    // Automatic secret masking when live session cursor row shows "Password: " even if echo flag was stale!
    kova_vt_session_t* pw_s = kova_vt_session_create(80, 10);
    feed_str(pw_s, "sudo Password: ");
    CHECK(kova_terminal_inspector_record_trace(
              ins, pw_s, KOVA_TRACE_DIR_TX, reinterpret_cast<const uint8_t*>(tx_secret.data()),
              tx_secret.size(), 2005, true),
          "record prompt-heuristic secret TX masked");

    CHECK(kova_terminal_inspector_trace_count(ins) == 5, "5 trace entries recorded");
    kova_inspector_trace_entry_c_t te{};
    char dec[128]{};
    CHECK(kova_terminal_inspector_get_trace(ins, 0, &te, dec, sizeof(dec)) &&
              te.category == KOVA_TRACE_CAT_CSI && !te.masked &&
              std::string_view(dec).find("CSI 38;2;88;166;255m") == 0,
          "entry 0 decoded CSI");
    CHECK(kova_terminal_inspector_get_trace(ins, 1, &te, dec, sizeof(dec)) &&
              te.category == KOVA_TRACE_CAT_OSC && !te.masked &&
              std::string_view(dec).find("OSC 7;file://host/repo") == 0,
          "entry 1 decoded OSC");
    CHECK(kova_terminal_inspector_get_trace(ins, 3, &te, dec, sizeof(dec)) &&
              te.masked && std::string_view(dec) == "[MASKED:SENSITIVE_INPUT]",
          "echo-off secret TX auto-masked with zero plaintext leakage");
    CHECK(kova_terminal_inspector_get_trace(ins, 4, &te, dec, sizeof(dec)) &&
              te.masked && std::string_view(dec) == "[MASKED:SENSITIVE_INPUT]",
          "password-prompt heuristic secret TX auto-masked with zero plaintext leakage");

    // Direction & category filtering (RX + CSI only)
    kova_terminal_inspector_set_trace_filter(ins, KOVA_TRACE_DIR_RX, KOVA_TRACE_CAT_CSI);
    CHECK(!kova_terminal_inspector_record_trace(
              ins, s, KOVA_TRACE_DIR_TX, reinterpret_cast<const uint8_t*>(tx_plain.data()),
              tx_plain.size(), 2006, true),
          "TX filtered out under RX-only filter");
    CHECK(!kova_terminal_inspector_record_trace(
              ins, s, KOVA_TRACE_DIR_RX, reinterpret_cast<const uint8_t*>(osc_chunk.data()),
              osc_chunk.size(), 2007, true),
          "OSC filtered out under CSI-only filter");
    CHECK(kova_terminal_inspector_record_trace(
              ins, s, KOVA_TRACE_DIR_RX, reinterpret_cast<const uint8_t*>(csi_chunk.data()),
              csi_chunk.size(), 2008, true),
          "RX CSI passes filter");

    // Ring cap check (max=8)
    for (int i = 0; i < 20; ++i) {
        (void)kova_terminal_inspector_record_trace(
            ins, s, KOVA_TRACE_DIR_RX, reinterpret_cast<const uint8_t*>(csi_chunk.data()),
            csi_chunk.size(), 3000 + static_cast<uint64_t>(i), true);
    }
    CHECK(kova_terminal_inspector_trace_count(ins) == 8, "trace ring strictly bounded at max_traces=8");

    // Panel 4: Perf & Memory Ledger (live Scrollback Arena byte ledger)
    kova_vt_session_t* sb_s = kova_vt_session_create(80, 10);
    for (int i = 0; i < 40; ++i) {
        feed_str(sb_s, "scrollback_perf_ledger_line_0123456789\r\n");
    }
    CHECK(kova_terminal_inspector_record_perf(ins, sb_s, 3, 240, 950, 50, 120, 310), "record perf ledger");
    kova_inspector_perf_ledger_c_t perf{};
    CHECK(kova_terminal_inspector_get_perf(ins, &perf), "get perf ledger");
    CHECK(perf.dirty_rows_last_frame == 3 && perf.glyph_draws_last_frame == 240 &&
              perf.atlas_hit_rate_permille == 950 && perf.parse_us == 120 && perf.render_us == 310 &&
              perf.scrollback_active_lines >= 30 && perf.scrollback_active_bytes > 0,
          "perf & scrollback Arena memory ledger accurately populated");

    // Panel 5: Read-Only Agent Protocol Telemetry (OSC 7501 / OSC 7577 / 3-tier)
    const std::string_view osc7501 = "agent=claude-code;status=running;task=termina-22";
    CHECK(kova_terminal_inspector_record_osc7501(ins, osc7501.data(), osc7501.size(), 5000), "record OSC 7501");
    CHECK(kova_terminal_inspector_record_osc7577(ins, KOVA_OSC7577_SIG_VERIFIED, "ed25519:kova-key-1"),
          "record OSC 7577 verified sig");
    kova_inspector_agent_telemetry_c_t tmeta{};
    char ag[64]{}, st[64]{}, sg[64]{};
    CHECK(kova_terminal_inspector_get_agent_telemetry(ins, &tmeta, ag, sizeof(ag), st, sizeof(st), sg, sizeof(sg)),
          "read agent telemetry");
    CHECK(std::string_view(ag) == "claude-code" && std::string_view(st) == "running" &&
              std::string_view(sg) == "ed25519:kova-key-1" &&
              tmeta.osc7577_resume_present && tmeta.osc7577_sig_state == KOVA_OSC7577_SIG_VERIFIED &&
              tmeta.detection_tier == 1 && tmeta.osc7501_updated_ms == 5000,
          "OSC 7501 + OSC 7577 + Tier 1 telemetry accurate");

    kova_terminal_inspector_destroy(ins);
    kova_vt_session_destroy(sb_s);
    kova_vt_session_destroy(pw_s);
    kova_vt_session_destroy(s);
}

void test_controlled_agent_cdp_bridge_security_and_takeover() {
    kova_vt_session_t* s = kova_vt_session_create(80, 6);
    kova_vt_session_set_shell_integration(s, true);
    // Create a verified OSC 133/633 command block #1
    feed_str(s, "\x1b]7;file://host/workspace/terminal\x07"
                "\x1b]133;A\x07$ \x1b]133;B\x07"
                "\x1b]633;E;cargo test\x07\x1b]133;C\x07"
                "running 12 tests ... ok\r\n"
                "\x1b]133;D;0\x07");

    kova_terminal_agent_bridge_t* br = kova_terminal_agent_bridge_create();
    CHECK(br != nullptr, "create agent bridge");

    // 1. Prompt-Injection / Output-to-Privilege Isolation: terminal output CANNOT register tokens!
    CHECK(kova_terminal_agent_bridge_register_token(
              br, 99, "evil_tok", KOVA_AGENT_CAP_ALL, 999999, true, 1000) ==
              KOVA_AGENT_ERR_UNTRUSTED_OUTPUT_BLOCKED,
          "terminal output cannot register capability token");

    // Register legitimate host tokens:
    // Token 1: full caps, expires at 10000
    // Token 2: read-only viewport cap
    CHECK(kova_terminal_agent_bridge_register_token(
              br, 1, "secret-alpha-1", KOVA_AGENT_CAP_ALL, 10000, false, 1000) == KOVA_AGENT_OK,
          "host registers full-cap token 1");
    CHECK(kova_terminal_agent_bridge_register_token(
              br, 2, "secret-ro-2", KOVA_AGENT_CAP_READ_VIEWPORT, 10000, false, 1001) == KOVA_AGENT_OK,
          "host registers read-only token 2");

    // 2. Unauthorized Negative Matrix: unknown token, wrong secret, insufficient cap, expired token, untrusted output submit
    uint64_t op_id = 0;
    const std::string_view cmd = "echo hi\n";
    CHECK(kova_terminal_agent_bridge_submit_command(
              br, s, nullptr, 0, "", reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size(), 1, false, 2000, &op_id) ==
              KOVA_AGENT_ERR_UNAUTHORIZED,
          "missing token rejected");
    CHECK(kova_terminal_agent_bridge_submit_command(
              br, s, nullptr, 1, "wrong-secret", reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size(), 1, false, 2000, &op_id) ==
              KOVA_AGENT_ERR_UNAUTHORIZED,
          "wrong secret rejected");
    CHECK(kova_terminal_agent_bridge_submit_command(
              br, s, nullptr, 2, "secret-ro-2", reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size(), 1, false, 2000, &op_id) ==
              KOVA_AGENT_ERR_UNAUTHORIZED,
          "read-only token cannot submit command");
    CHECK(kova_terminal_agent_bridge_submit_command(
              br, s, nullptr, 1, "secret-alpha-1", reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size(), 1, false, 20000, &op_id) ==
              KOVA_AGENT_ERR_UNAUTHORIZED,
          "expired token rejected");
    CHECK(kova_terminal_agent_bridge_submit_command(
              br, s, nullptr, 1, "secret-alpha-1", reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size(), 1, true, 2000, &op_id) ==
              KOVA_AGENT_ERR_UNTRUSTED_OUTPUT_BLOCKED,
          "untrusted terminal output cannot submit command even with valid token");

    // 3. Authorized CDP Semantic Viewport Read & Block Output Read
    char cdp_json[2048]{};
    size_t cdp_len = 0;
    CHECK(kova_terminal_agent_bridge_read_viewport_cdp_json(
              br, s, 2, "secret-ro-2", 2000, cdp_json, sizeof(cdp_json), &cdp_len) == KOVA_AGENT_OK,
          "authorized read-only token reads CDP semantic viewport");
    CHECK(cdp_len > 0 &&
              std::string_view(cdp_json).find("\"schema\":\"kova.terminal.cdp_viewport.v1\"") != std::string_view::npos &&
              std::string_view(cdp_json).find("running 12 tests ... ok") != std::string_view::npos,
          "CDP viewport JSON contains schema and visible terminal text");

    kova_command_block_c_t blk{};
    CHECK(kova_terminal_agent_bridge_read_block_output(br, s, 1, "secret-alpha-1", 1, 2000, &blk) == KOVA_AGENT_OK &&
              blk.block_id == 1 && std::string_view(blk.command_line) == "cargo test" && blk.exit_code == 0,
          "authorized token reads OSC 133 block output by ID");

    // 4. Password / Echo-Off Privacy Lock: hard-blocks ALL Agent reads and submissions!
    kova_terminal_agent_bridge_set_privacy_state(br, false, false);
    CHECK(kova_terminal_agent_bridge_read_viewport_cdp_json(
              br, s, 1, "secret-alpha-1", 2100, cdp_json, sizeof(cdp_json), &cdp_len) == KOVA_AGENT_ERR_SENSITIVE_MODE &&
              cdp_len == 0 && cdp_json[0] == '\0',
          "echo-off privacy lock hard-blocks CDP viewport read with zero leakage");
    CHECK(kova_terminal_agent_bridge_read_block_output(br, s, 1, "secret-alpha-1", 1, 2101, &blk) ==
              KOVA_AGENT_ERR_SENSITIVE_MODE,
          "echo-off privacy lock hard-blocks block output read");
    CHECK(kova_terminal_agent_bridge_submit_command(
              br, s, nullptr, 1, "secret-alpha-1", reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size(), 1, false, 2102, &op_id) ==
              KOVA_AGENT_ERR_SENSITIVE_MODE,
          "echo-off privacy lock hard-blocks command submission");

    // Also verify automatic live Password: prompt detection on VtSessionObj even when echo flag is true!
    kova_terminal_agent_bridge_set_privacy_state(br, true, false);
    kova_vt_session_t* pw_s = kova_vt_session_create(80, 6);
    feed_str(pw_s, "Enter passphrase for key: ");
    CHECK(kova_terminal_agent_bridge_read_viewport_cdp_json(
              br, pw_s, 1, "secret-alpha-1", 2105, cdp_json, sizeof(cdp_json), &cdp_len) ==
              KOVA_AGENT_ERR_SENSITIVE_MODE,
          "live passphrase prompt triggers automatic Agent CDP privacy lock");

    // 5. Authorized Submit + Await + One-Click Human Takeover & Concurrent Cancellation + Audit Trail
    const std::string_view long_cmd = "make test-all\n";
    CHECK(kova_terminal_agent_bridge_submit_command(
              br, s, nullptr, 1, "secret-alpha-1", reinterpret_cast<const uint8_t*>(long_cmd.data()),
              long_cmd.size(), 2, false, 2200, &op_id) == KOVA_AGENT_OK &&
              op_id == 1,
          "authorized Agent submits command and receives op_id=1");
    uint32_t op_state = 99;
    int32_t exit_code = -1;
    CHECK(kova_terminal_agent_bridge_await_block_exit(br, 1, "secret-alpha-1", op_id, 2201, &op_state, &exit_code) ==
              KOVA_AGENT_OK &&
              op_state == KOVA_AGENT_OP_RUNNING,
          "op initially running");

    // One-Click Human Takeover immediately cancels running op and blocks further Agent submissions!
    CHECK(kova_terminal_agent_bridge_human_takeover(br, nullptr, 2250) == 1,
          "human takeover cancels 1 in-flight Agent operation");
    CHECK(kova_terminal_agent_bridge_await_block_exit(br, 1, "secret-alpha-1", op_id, 2251, &op_state, &exit_code) ==
              KOVA_AGENT_ERR_CANCELED &&
              op_state == KOVA_AGENT_OP_CANCELED_HUMAN,
          "await_block_exit observes immediate Human Takeover cancellation");
    CHECK(kova_terminal_agent_bridge_submit_command(
              br, s, nullptr, 1, "secret-alpha-1", reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size(), 3, false, 2252, &op_id) ==
              KOVA_AGENT_ERR_HUMAN_TAKEOVER_ACTIVE,
          "subsequent Agent submission blocked while human takeover active");

    // Resume after human takeover, submit second op, mark exited, then revoke token
    kova_terminal_agent_bridge_resume_agent(br, 2300);
    uint64_t op2 = 0;
    CHECK(kova_terminal_agent_bridge_submit_command(
              br, s, nullptr, 1, "secret-alpha-1", reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size(), 3, false, 2301, &op2) ==
              KOVA_AGENT_OK &&
              op2 == 2,
          "Agent resumes after human releases takeover");
    CHECK(kova_terminal_agent_bridge_mark_op_exited(br, op2, 42), "mark op2 exited with code 42");
    CHECK(kova_terminal_agent_bridge_await_block_exit(br, 1, "secret-alpha-1", op2, 2302, &op_state, &exit_code) ==
              KOVA_AGENT_OK &&
              op_state == KOVA_AGENT_OP_EXITED && exit_code == 42,
          "await_block_exit returns exact exit code 42");

    // Revoke token -> immediate rejection
    CHECK(kova_terminal_agent_bridge_revoke_token(br, 1, 2400), "revoke token 1");
    CHECK(kova_terminal_agent_bridge_send_interrupt(br, nullptr, 1, "secret-alpha-1", 2401) ==
              KOVA_AGENT_ERR_UNAUTHORIZED,
          "revoked token immediately rejected");

    // Verify immutable UI Audit Trail contains Agent, UntrustedOutput, and Human takeover records
    const size_t audit_n = kova_terminal_agent_bridge_audit_count(br);
    CHECK(audit_n >= 10, "immutable audit trail recorded all security and lifecycle events");
    bool saw_agent_submit = false;
    bool saw_human_takeover = false;
    bool saw_untrusted_block = false;
    for (size_t i = 0; i < audit_n; ++i) {
        kova_agent_audit_entry_c_t ae{};
        char actor[64]{}, action[64]{}, detail[128]{};
        CHECK(kova_terminal_agent_bridge_get_audit(
                  br, i, &ae, actor, sizeof(actor), action, sizeof(action), detail, sizeof(detail)),
              "read audit entry");
        if (std::string_view(actor) == "Agent" && std::string_view(action) == "submit_command" &&
            ae.outcome == KOVA_AGENT_OK && std::string_view(detail) == "make test-all\n") {
            saw_agent_submit = true;
        }
        if (std::string_view(actor) == "Human" && std::string_view(action) == "human_takeover_interrupt") {
            saw_human_takeover = true;
        }
        if (std::string_view(actor) == "UntrustedOutput" && ae.outcome == KOVA_AGENT_ERR_UNTRUSTED_OUTPUT_BLOCKED) {
            saw_untrusted_block = true;
        }
    }
    CHECK(saw_agent_submit && saw_human_takeover && saw_untrusted_block,
          "UI audit trail contains Agent badge, Human takeover, and UntrustedOutput block entries");

    kova_terminal_agent_bridge_destroy(br);
    kova_vt_session_destroy(pw_s);
    kova_vt_session_destroy(s);
}

} // namespace

int main() {
    test_inspector_five_panels_and_secret_masking();
    test_controlled_agent_cdp_bridge_security_and_takeover();
    std::printf("[PASS] kova_terminal_inspector_tests (%d checks passed)\n", g_checks);
    return 0;
}
