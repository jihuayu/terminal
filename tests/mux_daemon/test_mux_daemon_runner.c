/* Minimal C11 Out-of-Process Child Launcher for Pure-Kova `kova-terminal-mux` E2E CTest
 * (TERMINA-20). Spawns real `kova-terminal-mux` daemon & `--attach-stdio` processes while
 * 100% of KMUX v1 framing, hydration, 100k scrollback, alt-screen & SSH assertions run in Pure Kova. */
#if defined(_WIN32) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#if !defined(_WIN32) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include "kova/ffi/kova_terminal_abi.h"
#include "kova/pal/kova_mux_ipc_pal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef HANDLE proc_handle_t;
#else
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
typedef pid_t proc_handle_t;
#endif

static void must(bool cond, const char* msg, int line) {
    if (cond) return;
    fprintf(stderr, "[MUX-E2E FAIL] line %d: %s\n", line, msg);
    fflush(stderr);
    exit(1);
}
#define CHECK(c, m) must((c), (m), __LINE__)

#if !defined(_WIN32)
static char endpoint_dir[] = "/tmp/kova-mux-e03-XXXXXX";

static void remove_endpoint_dir(void) {
    (void)rmdir(endpoint_dir);
}
#endif

static void make_ep(const char* tag, char out[256]) {
#if defined(_WIN32)
    unsigned pid = (unsigned)kova_pal_mux_current_pid();
    unsigned tick = (unsigned)(kova_pal_mux_monotonic_ms() & 0xFFFFFFu);
    snprintf(out, 256, "\\\\.\\pipe\\kova-mux-e03-%s-%u-%x", tag, pid, tick);
#else
    snprintf(out, 256, "%s/%s.sock", endpoint_dir, tag);
#endif
}

static proc_handle_t spawn_daemon(const char* ep, const char* tok, uint32_t idle_ms, bool ephemeral) {
    char idle_s[32];
    snprintf(idle_s, sizeof(idle_s), "%u", (unsigned)idle_ms);
#if defined(_WIN32)
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "\"%s\" --daemon --endpoint \"%s\" --token %s --idle-ms %s%s",
             KOVA_MUX_DAEMON_BIN, ep, tok, idle_s, ephemeral ? " --ephemeral" : "");
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    CHECK(CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi) != 0,
          "CreateProcessA daemon");
    CloseHandle(pi.hThread);
    return pi.hProcess;
#else
    pid_t pid = fork();
    CHECK(pid >= 0, "fork daemon");
    if (pid == 0) {
        if (ephemeral) {
            execl(KOVA_MUX_DAEMON_BIN, KOVA_MUX_DAEMON_BIN, "--daemon", "--endpoint", ep,
                  "--token", tok, "--idle-ms", idle_s, "--ephemeral", (char*)NULL);
        } else {
            execl(KOVA_MUX_DAEMON_BIN, KOVA_MUX_DAEMON_BIN, "--daemon", "--endpoint", ep,
                  "--token", tok, "--idle-ms", idle_s, (char*)NULL);
        }
        _exit(127);
    }
    return pid;
#endif
}

static bool wait_child(proc_handle_t h, uint32_t timeout_ms, int* out_ec) {
#if defined(_WIN32)
    if (WaitForSingleObject(h, timeout_ms) != WAIT_OBJECT_0) {
        TerminateProcess(h, 99);
        CloseHandle(h);
        return false;
    }
    DWORD ec = 1;
    GetExitCodeProcess(h, &ec);
    CloseHandle(h);
    *out_ec = (int)ec;
    return true;
#else
    for (uint32_t w = 0;; w += 5u) {
        int st = 0;
        if (waitpid(h, &st, WNOHANG) == h) {
            *out_ec = WIFEXITED(st) ? WEXITSTATUS(st) : 128;
            return true;
        }
        if (w >= timeout_ms) { kill(h, SIGKILL); (void)waitpid(h, &st, 0); return false; }
        kova_pal_mux_sleep_ms(5u);
    }
#endif
}

static proc_handle_t spawn_stdio_proxy(const char* ep, kova_mux_ipc_conn_t** out_conn) {
#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE in_rd = NULL, in_wr = NULL, out_rd = NULL, out_wr = NULL;
    CHECK(CreatePipe(&in_rd, &in_wr, &sa, 0) && SetHandleInformation(in_wr, HANDLE_FLAG_INHERIT, 0), "stdin pipe");
    CHECK(CreatePipe(&out_rd, &out_wr, &sa, 0) && SetHandleInformation(out_rd, HANDLE_FLAG_INHERIT, 0), "stdout pipe");
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "\"%s\" --attach-stdio --workspace e03 --endpoint \"%s\"", KOVA_MUX_DAEMON_BIN, ep);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si)); memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_rd; si.hStdOutput = out_wr; si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(in_rd); CloseHandle(out_wr);
    CHECK(ok != 0, "CreateProcessA --attach-stdio");
    CloseHandle(pi.hThread);
    *out_conn = kova_pal_mux_wrap_os_pipes((uintptr_t)out_rd, (uintptr_t)in_wr);
    return pi.hProcess;
#else
    int ip[2], op[2];
    CHECK(pipe(ip) == 0 && pipe(op) == 0, "pipe");
    pid_t pid = fork();
    CHECK(pid >= 0, "fork stdio");
    if (pid == 0) {
        dup2(ip[0], STDIN_FILENO); dup2(op[1], STDOUT_FILENO);
        close(ip[0]); close(ip[1]); close(op[0]); close(op[1]);
        execl(KOVA_MUX_DAEMON_BIN, KOVA_MUX_DAEMON_BIN, "--attach-stdio", "--endpoint", ep, (char*)NULL);
        _exit(127);
    }
    close(ip[0]); close(op[1]);
    *out_conn = kova_pal_mux_wrap_os_pipes((uintptr_t)op[0], (uintptr_t)ip[1]);
    return pid;
#endif
}

int main(void) {
#if !defined(_WIN32)
    /* The daemon requires a user-owned, non-symlink socket directory. */
    CHECK(mkdtemp(endpoint_dir) != NULL, "create private socket directory");
    CHECK(atexit(remove_endpoint_dir) == 0, "register socket directory cleanup");
#endif
    char ep[256], tok[65];
    int ec = -1;

    /* 1. Version & Token Negative Security Matrix (Pure-Kova client vs out-of-process daemon) */
    make_ep("auth", ep);
    CHECK(kova_kmux_generate_token_hex(tok), "gen 256-bit token");
    proc_handle_t d_auth = spawn_daemon(ep, tok, 200u, true);
    CHECK(kova_kmux_e2e_verify_negative_auth(ep, tok), "Pure-Kova negative auth & clean shutdown");
    CHECK(wait_child(d_auth, 4000u, &ec) && ec == 0, "auth daemon exit 0");

    /* 2. Real Live OS PTY + 100k-Line Scrollback + ?1049h Alt-Screen TUI + Split Topology
     *    Survival Across Hard-Kill + < 200 ms Re-Attach + Concurrent Live PTY + --attach-stdio */
    make_ep("e2e", ep);
    CHECK(kova_kmux_generate_token_hex(tok), "gen e2e token");
    proc_handle_t d_e2e = spawn_daemon(ep, tok, 30000u, false);

    const char* pty_child =
#if defined(KOVA_PTY_TEST_CHILD)
        KOVA_PTY_TEST_CHILD;
#else
        "";
#endif
    uint64_t sid = 0, hydrate_ms = 0, hist_ms = 0;
    uint32_t hydrated_rows = 0;
    CHECK(kova_kmux_e2e_client1_populate_and_hardkill(ep, tok, pty_child, &sid),
          "Client #1 live PTY + 100k scrollback + ?1049h TUI + abrupt hard-kill");
    CHECK(kova_kmux_e2e_client2_reattach_verify(ep, tok, sid, &hydrate_ms, &hist_ms, &hydrated_rows),
          "Client #2 <200ms active hydrate + topology + alt-screen + 100k history + live PTY echo");
    printf("[TERMINA-20 BENCH] reconnect_active_hydrate=%llu ms (<200ms gate) | 100k_history+live_pty=%llu ms (%u rows)\n",
           (unsigned long long)hydrate_ms, (unsigned long long)hist_ms, (unsigned)hydrated_rows);

    kova_mux_ipc_conn_t* proxy_conn = NULL;
    proc_handle_t p_stdio = spawn_stdio_proxy(ep, &proxy_conn);
    CHECK(kova_kmux_e2e_verify_stdio_conn_and_shutdown(proxy_conn, tok, sid),
          "--attach-stdio 8-bit binary PING/PONG & SHUTDOWN");
    kova_pal_mux_conn_close(proxy_conn);
    CHECK(wait_child(p_stdio, 4000u, &ec) && ec == 0, "--attach-stdio exit 0");
    CHECK(wait_child(d_e2e, 4000u, &ec) && ec == 0, "e2e daemon exit 0 (0 orphan processes)");

    /* 3. Standard Non-Ephemeral Empty-Daemon Deterministic Idle Auto-Reap */
    make_ep("reap", ep);
    CHECK(kova_kmux_generate_token_hex(tok), "gen reap token");
    proc_handle_t d_reap = spawn_daemon(ep, tok, 120u, false);
    CHECK(kova_kmux_e2e_trigger_empty_daemon_autoreap(ep, tok), "close last pane & drop client");
    CHECK(wait_child(d_reap, 3000u, &ec) && ec == 0, "empty daemon auto-reaped exit 0");

    printf("[PASS] kova_terminal_mux_daemon_tests (Pure-Kova E2E + 0 orphan daemons)\n");
    return 0;
}
