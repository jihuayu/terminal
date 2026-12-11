#if defined(_WIN32) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "kova/ffi/kova_terminal_abi.h"
#include "kova/pal/kova_ssh_askpass_pal.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <source_location>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

static_assert(sizeof(kova_ssh_config_host_c_t) == 1028,
              "kova_ssh_config_host_c_t ABI layout must remain 1028 bytes");

namespace {

void check(bool cond,
           std::string_view msg = "check failed",
           std::source_location at = std::source_location::current()) {
    if (cond) return;
    std::cerr << at.file_name() << ':' << at.line() << ": " << msg << '\n';
    std::exit(EXIT_FAILURE);
}

std::string dump_vt_all_text(const kova_vt_session_t* vt) {
    kova_vt_state_snapshot_c_t st{};
    check(kova_vt_session_snapshot_state(vt, &st));
    std::string out;
    std::vector<kova_vt_cell_c_t> row(st.cols);

    kova_scrollback_stats_c_t sb{};
    if (kova_vt_session_scrollback_stats(vt, &sb)) {
        for (uint32_t i = 0; i < sb.active_lines; ++i) {
            if (kova_vt_session_read_scrollback_row(vt, i, row.data(), st.cols)) {
                for (uint32_t c = 0; c < st.cols; ++c) {
                    if (row[c].codepoint >= 32u && row[c].codepoint < 127u) {
                        out.push_back(static_cast<char>(row[c].codepoint));
                    }
                }
                out.push_back('\n');
            }
        }
    }
    for (uint32_t r = 0; r < st.rows; ++r) {
        if (kova_vt_session_read_row(vt, r, row.data(), st.cols)) {
            for (uint32_t c = 0; c < st.cols; ++c) {
                if (row[c].codepoint >= 32u && row[c].codepoint < 127u) {
                    out.push_back(static_cast<char>(row[c].codepoint));
                }
            }
            out.push_back('\n');
        }
    }
    return out;
}

void write_text_file(const std::filesystem::path& path, const std::string& content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    check(ofs.is_open(), "failed to create temp test file");
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    check(ofs.good(), "failed to write temp test file");
}

// 1. Read-only `~/.ssh/config` host discovery + cycle-safe `Include` expansion
void test_ssh_config_discovery_and_cycle_guard() {
    namespace fs = std::filesystem;
    const auto tmp_root = fs::temp_directory_path() / "kova_termina18_ssh_cfg_test";
    std::error_code ec;
    fs::remove_all(tmp_root, ec);

    const auto main_cfg = tmp_root / "config";
    const auto conf_a = tmp_root / "conf.d" / "01-prod.conf";
    const auto conf_b = tmp_root / "conf.d" / "02-cycle.conf";

    write_text_file(
        main_cfg,
        "# Top-level SSH config\n"
        "Include conf.d/*.conf\n"
        "Include conf.d/02-cycle.conf\n"
        "\n"
        "Host main-bastion *.wildcard !negated-host\n"
        "    HostName bastion.kova.dev\n"
        "    User ops\n"
        "    Port 2222\n"
        "    IdentityFile \"~/.ssh/id_ops ed25519\"\n"
        "\n"
        "Host *\n"
        "    User fallback-user\n"
        "    Port 2201\n");

    // 01-prod.conf includes 02-cycle.conf, and 02-cycle.conf includes BOTH config AND 01-prod.conf AND itself!
    write_text_file(
        conf_a,
        "Include 02-cycle.conf\n"
        "Host prod-web prod-api\n"
        "    HostName 10.10.0.5\n"
        "    ProxyJump ops@bastion.kova.dev\n"
        "    ForwardAgent yes\n");

    write_text_file(
        conf_b,
        "Include ../config\n"
        "Include 01-prod.conf\n"
        "Include 02-cycle.conf\n"
        "Host staging-box\n"
        "    HostName=10.10.0.99\n"
        "    User=stage\n"
        "    Port=2229\n");

    kova_ssh_config_host_c_t hosts[16]{};
    const std::string cfg_path_str = main_cfg.string();
    const size_t total = kova_ssh_config_discover_file(cfg_path_str.c_str(), hosts, 16);
    check(total == 4u, "expected 4 concrete hosts (skipping wildcards/negations & cycles)");

    auto find_host = [&](std::string_view alias) -> const kova_ssh_config_host_c_t* {
        for (size_t i = 0; i < total; ++i) {
            if (std::string_view(hosts[i].alias) == alias) return &hosts[i];
        }
        return nullptr;
    };

    const auto* bastion = find_host("main-bastion");
    check(bastion != nullptr);
    check(std::string_view(bastion->hostname) == "bastion.kova.dev");
    check(std::string_view(bastion->user) == "ops");
    check(bastion->port == 2222u);
    check(std::string_view(bastion->identity_file) == "~/.ssh/id_ops ed25519");

    const auto* web = find_host("prod-web");
    check(web != nullptr);
    check(std::string_view(web->hostname) == "10.10.0.5");
    check(std::string_view(web->user) == "fallback-user"); // inherited from Host *
    check(web->port == 2201u);                              // inherited from Host *
    check(std::string_view(web->proxy_jump) == "ops@bastion.kova.dev");
    check(web->forward_agent);

    const auto* api = find_host("prod-api");
    check(api != nullptr);
    check(std::string_view(api->hostname) == "10.10.0.5");

    const auto* staging = find_host("staging-box");
    check(staging != nullptr);
    check(std::string_view(staging->hostname) == "10.10.0.99");
    check(std::string_view(staging->user) == "stage");
    check(staging->port == 2229u);

    fs::remove_all(tmp_root, ec);
}

// 2. Interactive argv builder & injection rejection via C ABI
void test_interactive_ssh_command_cabi() {
    kova_ssh_launch_spec_c_t spec{};
    spec.host = "prod.kova.dev";
    spec.user = "deploy";
    spec.identity_file = "~/.ssh/id_ed25519";
    spec.proxy_jump = "jump.kova.dev";
    spec.port = 2222;
    spec.server_alive_interval_sec = 30;
    spec.connect_timeout_sec = 10;
    spec.strict_host_key_mode = 0; // accept-new
    spec.interactive_auth = true;
    spec.forward_agent = true;

    char buf[512]{};
    const size_t n = kova_ssh_format_interactive_command(&spec, buf, sizeof(buf));
    check(n > 0);
    const std::string cmd(buf);
    check(cmd.find("ssh -tt ") == 0);
    check(cmd.find("BatchMode=yes") == std::string::npos,
          "interactive SSH launch MUST NOT force BatchMode=yes");
    check(cmd.find("-o StrictHostKeyChecking=accept-new") != std::string::npos);
    check(cmd.find("-o ServerAliveInterval=30") != std::string::npos);
    check(cmd.find("-p 2222") != std::string::npos);
    check(cmd.find("-i ~/.ssh/id_ed25519") != std::string::npos);
    check(cmd.find("-J jump.kova.dev") != std::string::npos);
    check(cmd.find(" -- deploy@prod.kova.dev") != std::string::npos);

    // Injection attempt MUST fail with 0!
    kova_ssh_launch_spec_c_t bad = spec;
    bad.host = "-oProxyCommand=calc.exe";
    check(kova_ssh_format_interactive_command(&bad, buf, sizeof(buf)) == 0);

    bad = spec;
    bad.host = "prod.kova.dev;id";
    check(kova_ssh_format_interactive_command(&bad, buf, sizeof(buf)) == 0);
}

// 3. Real system OpenSSH binary probe + real PTY subprocess (`ssh -V`) + Raw VT fallback
void test_real_system_openssh_probe_and_pty_spawn() {
    char ver_buf[256]{};
    const bool has_ssh = kova_ssh_probe_system_version(nullptr, ver_buf, sizeof(ver_buf));
    check(has_ssh, "system OpenSSH `ssh -V` probe should succeed on host with ssh installed");
    const std::string ver(ver_buf);
    check(ver.find("OpenSSH") != std::string::npos || ver.find("SSH") != std::string::npos,
          "expected OpenSSH version banner");

    // Spawn real system `ssh -V` through interactive SSH PTY actor!
    const char* argv[] = {"ssh", "-V", nullptr};
    kova_pty_actor_t* actor =
        kova_ssh_pty_actor_spawn_interactive("ssh", argv, 80, 24, 65536, nullptr, nullptr, nullptr);
    check(actor != nullptr, "spawning real system ssh -V over PTY must succeed");

    int exit_code = -1;
    bool exited = false;
    for (int i = 0; i < 120; ++i) {
        (void)kova_pty_actor_pump(actor, 65536);
        if (kova_pty_actor_has_exited(actor, &exit_code)) {
            exited = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    (void)kova_pty_actor_pump(actor, 65536);
    check(exited && exit_code == 0, "real system ssh -V exited cleanly with code 0");

    kova_vt_session_t* vt = kova_pty_actor_vt_session(actor);
    check(vt != nullptr);
    // Remote SSH without OSC 133 shell markers automatically stays in Raw VT fallback!
    check(kova_vt_session_shell_phase(vt) == KOVA_SHELL_PHASE_RAW_FALLBACK);
    const std::string screen_txt = dump_vt_all_text(vt);
    check(screen_txt.find("OpenSSH") != std::string::npos,
          "VT screen must contain real system OpenSSH version banner");

    kova_pty_actor_destroy(actor);
}

struct AskpassTestState {
    uint32_t seen_first_time = 0;
    uint32_t seen_password = 0;
    uint32_t seen_passphrase = 0;
    uint32_t seen_otp = 0;
    uint32_t seen_tampering_in_cb = 0;
};

uint32_t test_askpass_callback(
    uint32_t prompt_kind,
    const char* /*prompt_utf8*/,
    size_t /*prompt_len*/,
    char* out_secret_buf,
    size_t out_secret_cap,
    size_t* out_secret_len,
    void* user_data) {
    auto* st = static_cast<AskpassTestState*>(user_data);
    const char* reply = nullptr;
    if (prompt_kind == KOVA_SSH_PROMPT_HOST_KEY_FIRST_TIME) {
        st->seen_first_time++;
        reply = "yes";
    } else if (prompt_kind == KOVA_SSH_PROMPT_HOST_KEY_TAMPERING) {
        // Even if a buggy callback returned ALLOW + "yes", the IPC bridge MUST hard-block it!
        st->seen_tampering_in_cb++;
        reply = "yes";
    } else if (prompt_kind == KOVA_SSH_PROMPT_PASSWORD) {
        st->seen_password++;
        reply = "KovaTopSecret#Pass99!";
    } else if (prompt_kind == KOVA_SSH_PROMPT_PASSPHRASE) {
        st->seen_passphrase++;
        reply = "KeyPassphrase#Ed25519!";
    } else if (prompt_kind == KOVA_SSH_PROMPT_OTP_2FA) {
        st->seen_otp++;
        reply = "739204";
    }
    if (!reply) return KOVA_SSH_ASKPASS_DECISION_DENY;
    const size_t n = std::strlen(reply);
    if (n >= out_secret_cap) return KOVA_SSH_ASKPASS_DECISION_DENY;
    std::memcpy(out_secret_buf, reply, n);
    out_secret_buf[n] = '\0';
    *out_secret_len = n;
    return KOVA_SSH_ASKPASS_DECISION_ALLOW;
}

// 4. Direct IPC security invariants (token auth, HostKey tampering hard-block, SecureZeroMemory)
void test_askpass_ipc_security_and_secret_zeroing() {
    AskpassTestState st{};
    kova_pal_ssh_askpass_server_t* srv = kova_pal_ssh_askpass_server_create(test_askpass_callback, &st);
    check(srv != nullptr);
    const char* ep = kova_pal_ssh_askpass_server_endpoint(srv);
    const char* tok = kova_pal_ssh_askpass_server_token(srv);
    check(ep && ep[0] != '\0' && tok && std::strlen(tok) >= 32u);

    char secret[256]{};
    size_t slen = 0;

    // A. Wrong IPC token MUST be rejected!
    const int32_t bad_auth = kova_pal_ssh_askpass_client_exchange(
        ep, "wrong-token-0000", "deploy@host's password:", 23, secret, sizeof(secret), &slen);
    check(bad_auth < 0 && slen == 0, "wrong IPC auth token must be rejected");
    check(kova_pal_ssh_askpass_server_rejected_token_count(srv) == 1u);

    // B. HostKey tampering warning MUST be hard-blocked BEFORE callback!
    const std::string tamper_msg =
        "WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED! Host key verification failed.";
    check(kova_ssh_classify_askpass_prompt(tamper_msg.c_str(), tamper_msg.size()) ==
          KOVA_SSH_ASKPASS_PROMPT_HOST_KEY_TAMPERING);
    check(kova_ssh_is_host_key_tampering_blocked(KOVA_SSH_ASKPASS_PROMPT_HOST_KEY_TAMPERING));

    const int32_t tamper_dec = kova_pal_ssh_askpass_client_exchange(
        ep, tok, tamper_msg.c_str(), tamper_msg.size(), secret, sizeof(secret), &slen);
    check(tamper_dec == static_cast<int32_t>(KOVA_SSH_ASKPASS_DECISION_HARD_BLOCKED));
    check(slen == 0 && secret[0] == '\0');
    check(st.seen_tampering_in_cb == 0u, "tampering must be blocked before invoking callback");
    check(kova_pal_ssh_askpass_server_hard_blocked_count(srv) == 1u);

    // C. Password delivery + immediate cryptographic wipe verification (`memcmp` all zeros!)
    const int32_t pw_dec = kova_pal_ssh_askpass_client_exchange(
        ep, tok, "deploy@prod's password:", 23, secret, sizeof(secret), &slen);
    check(pw_dec == static_cast<int32_t>(KOVA_SSH_ASKPASS_DECISION_ALLOW));
    check(std::string_view(secret, slen) == "KovaTopSecret#Pass99!");
    kova_ssh_secure_zero(secret, sizeof(secret));
    char zeros[256]{};
    check(std::memcmp(secret, zeros, sizeof(secret)) == 0,
          "secret buffer must be completely zeroed after delivery");
    for (int i = 0; i < 40 && kova_pal_ssh_askpass_server_secrets_zeroed_count(srv) < 3u; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(kova_pal_ssh_askpass_server_secrets_zeroed_count(srv) >= 3u);

    kova_pal_ssh_askpass_server_destroy(srv);
}

// 5. Full E2E: PTY child + SSH_ASKPASS_REQUIRE=force + kova-ssh-askpass helper over real IPC
//    + ZERO secret leakage in VT scrollback, KVTS snapshot, or opt-in event recorder!
void test_full_e2e_pty_askpass_bridge_and_zero_secret_leakage() {
    AskpassTestState st{};
    kova_pal_ssh_askpass_server_t* srv = kova_pal_ssh_askpass_server_create(test_askpass_callback, &st);
    check(srv != nullptr);

    const char* argv[] = {KOVA_SSH_MOCK_CHILD, nullptr};
    kova_pty_actor_t* actor = kova_ssh_pty_actor_spawn_interactive(
        KOVA_SSH_MOCK_CHILD,
        argv,
        80,
        24,
        65536,
        KOVA_SSH_ASKPASS_HELPER,
        kova_pal_ssh_askpass_server_endpoint(srv),
        kova_pal_ssh_askpass_server_token(srv));
    check(actor != nullptr, "spawning interactive SSH mock child over PTY must succeed");

    // Parent process environment MUST NOT retain SSH_ASKPASS or one-shot IPC token after spawn!
    check(std::getenv("KOVA_SSH_ASKPASS_TOKEN") == nullptr,
          "KOVA_SSH_ASKPASS_TOKEN must not leak into parent environment");
    check(std::getenv("KOVA_SSH_ASKPASS_ENDPOINT") == nullptr,
          "KOVA_SSH_ASKPASS_ENDPOINT must not leak into parent environment");

    int exit_code = -1;
    bool exited = false;
    for (int i = 0; i < 200; ++i) {
        (void)kova_pty_actor_pump(actor, 65536);
        if (kova_pty_actor_has_exited(actor, &exit_code)) {
            exited = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    (void)kova_pty_actor_pump(actor, 65536);
    check(exited && exit_code == 0, "E2E askpass PTY child must exit with 0");

    // Verify all 5 structured modal prompt types were handled properly!
    check(st.seen_first_time == 1u);
    check(st.seen_tampering_in_cb == 0u);
    check(st.seen_password == 1u);
    check(st.seen_passphrase == 1u);
    check(st.seen_otp == 1u);
    check(kova_pal_ssh_askpass_server_handled_count(srv) == 5u);
    check(kova_pal_ssh_askpass_server_hard_blocked_count(srv) == 1u);
    check(kova_pal_ssh_askpass_server_secrets_zeroed_count(srv) >= 5u);

    kova_vt_session_t* vt = kova_pty_actor_vt_session(actor);
    check(vt != nullptr);
    check(kova_vt_session_shell_phase(vt) == KOVA_SHELL_PHASE_RAW_FALLBACK);

    const std::string vt_text = dump_vt_all_text(vt);
    check(vt_text.find("HOSTKEY_NEW_OK") != std::string::npos);
    check(vt_text.find("HOSTKEY_TAMPER_BLOCKED") != std::string::npos);
    check(vt_text.find("AUTH_PASSWORD_OK") != std::string::npos);
    check(vt_text.find("AUTH_PASSPHRASE_OK") != std::string::npos);
    check(vt_text.find("AUTH_OTP_OK") != std::string::npos);
    check(vt_text.find("ALL_SSH_ASKPASS_E2E_OK") != std::string::npos);

    // STRICT SECRET HYGIENE: ZERO secret bytes in VT screen/scrollback!
    check(vt_text.find("KovaTopSecret#Pass99!") == std::string::npos,
          "password MUST NEVER leak into VT screen or scrollback");
    check(vt_text.find("KeyPassphrase#Ed25519!") == std::string::npos,
          "passphrase MUST NEVER leak into VT screen or scrollback");
    check(vt_text.find("739204") == std::string::npos,
          "OTP code MUST NEVER leak into VT screen or scrollback");

    // STRICT SECRET HYGIENE: ZERO secret bytes in KVTS snapshot blob!
    const size_t snap_len = kova_vt_snapshot_serialize(vt, 1000u, nullptr, 0);
    check(snap_len > 64u);
    std::vector<uint8_t> snap(snap_len);
    check(kova_vt_snapshot_serialize(vt, 1000u, snap.data(), snap.size()) == snap_len);
    const std::string_view snap_sv(reinterpret_cast<const char*>(snap.data()), snap.size());
    check(snap_sv.find("KovaTopSecret#Pass99!") == std::string_view::npos);
    check(snap_sv.find("KeyPassphrase#Ed25519!") == std::string_view::npos);
    check(snap_sv.find("739204") == std::string_view::npos);

    // STRICT SECRET HYGIENE: ZERO secret bytes in opt-in recorder output!
    kova_vt_recorder_t* rec = kova_vt_recorder_create(4096);
    kova_vt_recorder_set_enabled(rec, true);
    (void)kova_vt_recorder_record(
        rec, 100, KOVA_REC_EVENT_PTY_OUTPUT,
        reinterpret_cast<const uint8_t*>(vt_text.data()), vt_text.size());
    char jsonl[4096]{};
    (void)kova_vt_recorder_export_jsonl(rec, jsonl, sizeof(jsonl));
    const std::string rec_str(jsonl);
    check(rec_str.find("KovaTopSecret#Pass99!") == std::string::npos);
    check(rec_str.find("KeyPassphrase#Ed25519!") == std::string::npos);
    check(rec_str.find("739204") == std::string::npos);
    kova_vt_recorder_destroy(rec);

    kova_pty_actor_destroy(actor);
    kova_pal_ssh_askpass_server_destroy(srv);
}

// 6. Real-time PTY resize + cancel/kill with zero orphan child process leak
void test_pty_resize_and_cancel_no_orphan_leak() {
    const char* argv[] = {KOVA_SSH_MOCK_CHILD, "--wait", nullptr};
    kova_pty_actor_t* actor = kova_ssh_pty_actor_spawn_interactive(
        KOVA_SSH_MOCK_CHILD, argv, 80, 24, 65536, nullptr, nullptr, nullptr);
    check(actor != nullptr);

    // Wait for child to print its PID and READY marker
    unsigned long child_pid = 0;
    for (int i = 0; i < 80; ++i) {
        (void)kova_pty_actor_pump(actor, 65536);
        const std::string txt = dump_vt_all_text(kova_pty_actor_vt_session(actor));
        const size_t pos = txt.find("PID=");
        if (pos != std::string::npos && txt.find("READY") != std::string::npos) {
            child_pid = std::strtoul(txt.c_str() + pos + 4, nullptr, 10);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    check(child_pid > 0, "wait child must report its PID before cancel");

    // Propagate real-time window resize
    check(kova_pty_actor_resize(actor, 132, 43));
    kova_vt_state_snapshot_c_t st{};
    check(kova_vt_session_snapshot_state(kova_pty_actor_vt_session(actor), &st));
    check(st.cols == 132u && st.rows == 43u);

    // Cancel & destroy -> child process MUST be terminated and reaped with zero orphan leak!
    kova_pty_actor_destroy(actor);

    bool still_alive = false;
#if defined(_WIN32)
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, static_cast<DWORD>(child_pid));
    if (h != NULL) {
        still_alive = (WaitForSingleObject(h, 500) == WAIT_TIMEOUT);
        CloseHandle(h);
    }
#else
    for (int i = 0; i < 20; ++i) {
        if (kill(static_cast<pid_t>(child_pid), 0) != 0) {
            still_alive = false;
            break;
        }
        still_alive = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
#endif
    check(!still_alive, "canceled SSH child process must not leak as an orphan");
}

} // namespace

int main() {
    test_ssh_config_discovery_and_cycle_guard();
    test_interactive_ssh_command_cabi();
    test_real_system_openssh_probe_and_pty_spawn();
    test_askpass_ipc_security_and_secret_zeroing();
    test_full_e2e_pty_askpass_bridge_and_zero_secret_leakage();
    test_pty_resize_and_cancel_no_orphan_leak();
    std::cout << "[PASS] TERMINA-18 Real OpenSSH Transport + SSH_ASKPASS IPC + ~/.ssh/config Discovery\n";
    return 0;
}
