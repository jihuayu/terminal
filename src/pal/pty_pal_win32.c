#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>
#include "kova/pal/kova_pty_pal.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define KOVA_WIN32_PTY_SPSC_CAP 262144u
void kova_pal_mono_font_destroy_stub(void* f) { (void)f; }
void kova_pal_graphics_free_stub(void* p) { free(p); }
bool kova_pal_read_sandboxed_transfer_stub(uint8_t medium, const void* path_or_name, size_t name_len,
                                           size_t max_bytes, void* out_buf, size_t* out_len) {
    (void)medium; (void)path_or_name; (void)name_len; (void)max_bytes; (void)out_buf;
    if (out_len) *out_len = 0u;
    return false;
}
bool kova_pty_wake_noop_stub(void* win) { (void)win; return false; }
extern bool kova_win_wake(void* win);
#pragma comment(linker, "/alternatename:kova_pal_mono_font_destroy=kova_pal_mono_font_destroy_stub")
#pragma comment(linker, "/alternatename:kova_pal_graphics_free=kova_pal_graphics_free_stub")
#pragma comment(linker, "/alternatename:kova_pal_read_sandboxed_transfer=kova_pal_read_sandboxed_transfer_stub")
#pragma comment(linker, "/alternatename:kova_win_wake=kova_pty_wake_noop_stub")
static _Atomic uintptr_t g_pty_wake_win = 0;
static HANDLE g_watch_thread = NULL;
static HANDLE g_watch_stop_event = NULL;
static wchar_t g_watch_dir[MAX_PATH];
static void pty_notify_wake_window(void) {
    uintptr_t w = atomic_load_explicit(&g_pty_wake_win, memory_order_acquire);
    if (w != 0) kova_win_wake((void*)w);
}
typedef HRESULT(WINAPI* pfn_CreatePC)(COORD, HANDLE, HANDLE, DWORD, HPCON*);
typedef HRESULT(WINAPI* pfn_ResizePC)(HPCON, COORD);
typedef void(WINAPI* pfn_ClosePC)(HPCON);
typedef BOOL(WINAPI* pfn_WaitAddr)(volatile VOID*, PVOID, SIZE_T, DWORD);
typedef void(WINAPI* pfn_WakeAddr)(PVOID);
static INIT_ONCE g_pty_once = INIT_ONCE_STATIC_INIT;
static struct { pfn_CreatePC create_fn; pfn_ResizePC resize_fn; pfn_ClosePC close_fn; pfn_WaitAddr wait_fn; pfn_WakeAddr wake_fn; } g_pty;
static BOOL CALLBACK init_pty_once(PINIT_ONCE o, PVOID p, PVOID* c) {
    (void)o; (void)p; (void)c;
    HMODULE m = LoadLibraryExW(L"conpty.dll", NULL, LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
    if (!m) m = GetModuleHandleW(L"kernel32.dll");
    if (m) {
        g_pty.create_fn = (pfn_CreatePC)(void*)GetProcAddress(m, "CreatePseudoConsole");
        g_pty.resize_fn = (pfn_ResizePC)(void*)GetProcAddress(m, "ResizePseudoConsole");
        g_pty.close_fn = (pfn_ClosePC)(void*)GetProcAddress(m, "ClosePseudoConsole");
    }
    HMODULE syn = GetModuleHandleW(L"kernelbase.dll");
    if (!syn) syn = LoadLibraryExW(L"api-ms-win-core-synch-l1-2-0.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (syn) {
        g_pty.wait_fn = (pfn_WaitAddr)(void*)GetProcAddress(syn, "WaitOnAddress");
        g_pty.wake_fn = (pfn_WakeAddr)(void*)GetProcAddress(syn, "WakeByAddressSingle");
    }
    return TRUE;
}
struct kova_pal_pty {
    HPCON hpc;
    HANDLE pipe_in_write, pipe_out_read, child_proc, reader_thread;
    DWORD child_pid;
    _Atomic uint32_t rx_head, rx_tail;
    _Atomic bool rx_eof, stop_flag;
    bool child_done, exited;
    int32_t exit_code;
    uint8_t rx_ring[KOVA_WIN32_PTY_SPSC_CAP];
};
static DWORD WINAPI conpty_reader_main(LPVOID arg) {
    kova_pal_pty_t* p = (kova_pal_pty_t*)arg;
    uint8_t chunk[65536];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(p->pipe_out_read, chunk, sizeof(chunk), &got, NULL) || got == 0) {
            atomic_store_explicit(&p->rx_eof, true, memory_order_release);
            pty_notify_wake_window();
            break;
        }
        if (atomic_load_explicit(&p->stop_flag, memory_order_acquire)) continue;
        for (uint32_t off = 0; off < got && !atomic_load_explicit(&p->stop_flag, memory_order_acquire);) {
            uint32_t head = atomic_load_explicit(&p->rx_head, memory_order_relaxed);
            uint32_t tail = atomic_load_explicit(&p->rx_tail, memory_order_acquire);
            uint32_t used = head - tail;
            if (used >= KOVA_WIN32_PTY_SPSC_CAP) {
                if (g_pty.wait_fn) g_pty.wait_fn((void*)(uintptr_t)&p->rx_tail, &tail, sizeof(tail), 10); else Sleep(1);
                continue;
            }
            uint32_t free_sp = KOVA_WIN32_PTY_SPSC_CAP - used;
            uint32_t take = (got - off < free_sp) ? (got - off) : free_sp;
            uint32_t idx = head & (KOVA_WIN32_PTY_SPSC_CAP - 1u);
            uint32_t first = KOVA_WIN32_PTY_SPSC_CAP - idx;
            if (first > take) first = take;
            memcpy(p->rx_ring + idx, chunk + off, first);
            if (take > first) memcpy(p->rx_ring, chunk + off + first, take - first);
            atomic_store_explicit(&p->rx_head, head + take, memory_order_release);
            pty_notify_wake_window();
            off += take;
        }
    }
    return 0;
}
static size_t wlen(const wchar_t* s) { size_t n = 0; while (s[n]) ++n; return n; }
static wchar_t wlower_ascii(wchar_t c) { return (c >= L'A' && c <= L'Z') ? (wchar_t)(c + 32) : c; }
static bool env_key_eq_ci(const wchar_t* entry, const wchar_t* key) {
    size_t i = 0;
    while (key[i]) {
        if (!entry[i] || wlower_ascii(entry[i]) != wlower_ascii(key[i])) return false;
        ++i;
    }
    return entry[i] == L'=';
}
static char alower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static bool str_eq_ci(const char* a, const char* b) {
    size_t i = 0;
    while (a[i] && b[i]) {
        if (alower(a[i]) != alower(b[i])) return false;
        ++i;
    }
    return a[i] == '\0' && b[i] == '\0';
}
static bool shell_is_powershell(const char* prog) {
    if (!prog || !*prog) return false;
    const char* base = prog;
    for (const char* p = prog; *p; ++p) if (*p == '\\' || *p == '/') base = p + 1;
    return str_eq_ci(base, "pwsh") || str_eq_ci(base, "pwsh.exe") ||
           str_eq_ci(base, "powershell") || str_eq_ci(base, "powershell.exe");
}
static bool env_integration_disabled(void) {
    wchar_t buf[16];
    DWORD n = GetEnvironmentVariableW(L"KOVA_SHELL_INTEGRATION", buf, 16);
    return n == 1 && buf[0] == L'0';
}
static wchar_t* utf8_to_wide(const char* s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t* w = (n > 0) ? (wchar_t*)calloc((size_t)n, sizeof(wchar_t)) : NULL;
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}
static bool build_pwsh_script_cmd(const char* integration_dir, char* out, size_t cap) {
    if (!integration_dir || !*integration_dir || env_integration_disabled()) return false;
    char script[4096];
    int n = snprintf(script, sizeof(script), "%s\\pwsh\\kova-pwsh.ps1", integration_dir);
    if (n <= 0 || (size_t)n >= sizeof(script)) return false;
    for (char* p = script; *p; ++p) if (*p == '/') *p = '\\';
    wchar_t* wscript = utf8_to_wide(script);
    if (!wscript) return false;
    DWORD attrs = GetFileAttributesW(wscript);
    free(wscript);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) return false;
    char escaped[4096];
    size_t elen = 0;
    for (size_t i = 0; script[i]; ++i) {
        if (script[i] == '\'') {
            if (elen + 2 >= sizeof(escaped)) return false;
            escaped[elen++] = '\''; escaped[elen++] = '\'';
        } else {
            if (elen + 1 >= sizeof(escaped)) return false;
            escaped[elen++] = script[i];
        }
    }
    escaped[elen] = '\0';
    int cn = snprintf(out, cap, "try { . '%s' } catch {}", escaped);
    return cn > 0 && (size_t)cn < cap;
}
static void append_quoted_w(wchar_t** buf, size_t* len, size_t* cap, const wchar_t* arg) {
    size_t alen = wlen(arg), need = *len + alen * 2 + 8;
    if (need > *cap) {
        size_t ncap = (*cap == 0) ? 256 : *cap;
        while (ncap < need) ncap *= 2;
        wchar_t* nb = (wchar_t*)realloc(*buf, ncap * sizeof(wchar_t));
        if (!nb) return;
        *buf = nb; *cap = ncap;
    }
    if (*len > 0) (*buf)[(*len)++] = L' ';
    bool quote = (alen == 0);
    for (size_t i = 0; !quote && i < alen; ++i)
        if (arg[i] == L' ' || arg[i] == L'\t' || arg[i] == L'\n' || arg[i] == L'\v' || arg[i] == L'"') quote = true;
    if (!quote) { memcpy(*buf + *len, arg, alen * sizeof(wchar_t)); *len += alen; (*buf)[*len] = 0; return; }
    (*buf)[(*len)++] = L'"';
    size_t bs = 0;
    for (size_t i = 0; i < alen; ++i) {
        if (arg[i] == L'\\') { ++bs; continue; }
        for (size_t k = 0; k < (arg[i] == L'"' ? bs * 2 + 1 : bs); ++k) (*buf)[(*len)++] = L'\\';
        bs = 0; (*buf)[(*len)++] = arg[i];
    }
    for (size_t k = 0; k < bs * 2; ++k) (*buf)[(*len)++] = L'\\';
    (*buf)[(*len)++] = L'"'; (*buf)[*len] = 0;
}
static wchar_t* build_env_with_term(void) {
    LPWCH env = GetEnvironmentStringsW();
    const wchar_t* term = L"TERM=xterm-256color";
    const wchar_t* colorterm = L"COLORTERM=truecolor";
    bool keep_disabled = false;
    size_t total = 0, pos = 0;
    if (env) {
        for (const wchar_t* p = env; *p; p += wlen(p) + 1) {
            if (env_key_eq_ci(p, L"KOVA_SHELL_INTEGRATION") && p[23] == L'0' && p[24] == L'\0')
                keep_disabled = true;
            if (env_key_eq_ci(p, L"TERM") || env_key_eq_ci(p, L"COLORTERM") ||
                env_key_eq_ci(p, L"KOVA_SHELL_INTEGRATION"))
                continue;
            total += wlen(p) + 1;
        }
    }
    const wchar_t* ksi = keep_disabled ? L"KOVA_SHELL_INTEGRATION=0" : L"KOVA_SHELL_INTEGRATION=1";
    size_t tlen = wlen(term) + 1, clen = wlen(colorterm) + 1, klen = wlen(ksi) + 1;
    wchar_t* out = (wchar_t*)calloc(total + tlen + clen + klen + 2, sizeof(wchar_t));
    if (out) {
        if (env) {
            for (const wchar_t* p = env; *p; p += wlen(p) + 1) {
                if (env_key_eq_ci(p, L"TERM") || env_key_eq_ci(p, L"COLORTERM") ||
                    env_key_eq_ci(p, L"KOVA_SHELL_INTEGRATION"))
                    continue;
                size_t l = wlen(p) + 1;
                memcpy(out + pos, p, l * sizeof(wchar_t));
                pos += l;
            }
        }
        memcpy(out + pos, term, tlen * sizeof(wchar_t)); pos += tlen;
        memcpy(out + pos, colorterm, clen * sizeof(wchar_t)); pos += clen;
        memcpy(out + pos, ksi, klen * sizeof(wchar_t));
    }
    if (env) FreeEnvironmentStringsW(env);
    return out;
}
static void close_conpty_and_join(kova_pal_pty_t* p, bool discard) {
    if (discard) { atomic_store_explicit(&p->stop_flag, true, memory_order_release); if (g_pty.wake_fn) g_pty.wake_fn((void*)(uintptr_t)&p->rx_tail); }
    if (p->pipe_in_write) { CloseHandle(p->pipe_in_write); p->pipe_in_write = NULL; }
    if (p->hpc && g_pty.close_fn) { g_pty.close_fn(p->hpc); p->hpc = NULL; }
    if (p->reader_thread) { WaitForSingleObject(p->reader_thread, discard ? 1000 : 2000); CloseHandle(p->reader_thread); p->reader_thread = NULL; }
    if (p->pipe_out_read) { CloseHandle(p->pipe_out_read); p->pipe_out_read = NULL; }
}
void* kova_pty_pal_calloc(size_t n, size_t s) { return calloc(n, s); }
void kova_pty_pal_free(void* p) { free(p); }
uint32_t kova_pal_pty_backend_kind(void) { return 3u; }
static kova_pal_pty_t* spawn_at(const wchar_t* cwd, const char* prog, const char* const* argv, uint16_t cols, uint16_t rows) {
    InitOnceExecuteOnce(&g_pty_once, init_pty_once, NULL, NULL);
    if (!prog || cols == 0 || rows == 0 || !g_pty.create_fn) return NULL;
    HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL;
    if (!CreatePipe(&in_r, &in_w, NULL, 65536) || !CreatePipe(&out_r, &out_w, NULL, 65536)) {
        if (in_r) CloseHandle(in_r); if (in_w) CloseHandle(in_w); return NULL;
    }
    COORD sz = {(SHORT)cols, (SHORT)rows}; HPCON hpc = NULL;
    HRESULT hr = g_pty.create_fn(sz, in_r, out_w, 0, &hpc);
    CloseHandle(in_r); CloseHandle(out_w);
    if (FAILED(hr) || !hpc) { CloseHandle(in_w); CloseHandle(out_r); return NULL; }
    SIZE_T attr_sz = 0; InitializeProcThreadAttributeList(NULL, 1, 0, &attr_sz);
    LPPROC_THREAD_ATTRIBUTE_LIST attr = (LPPROC_THREAD_ATTRIBUTE_LIST)calloc(1, attr_sz);
    STARTUPINFOEXW si; memset(&si, 0, sizeof(si));
    si.StartupInfo.cb = sizeof(si); si.StartupInfo.dwFlags = STARTF_USESTDHANDLES; si.lpAttributeList = attr;
    bool attr_ok = attr && InitializeProcThreadAttributeList(attr, 1, 0, &attr_sz);
    if (!attr_ok || !UpdateProcThreadAttribute(attr, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, hpc, sizeof(hpc), NULL, NULL)) {
        if (attr_ok) DeleteProcThreadAttributeList(attr);
        free(attr); g_pty.close_fn(hpc); CloseHandle(in_w); CloseHandle(out_r); return NULL;
    }
    wchar_t *cmd_w = NULL, *prog_w = utf8_to_wide(prog); size_t cmd_len = 0, cmd_cap = 0;
    if (prog_w) { append_quoted_w(&cmd_w, &cmd_len, &cmd_cap, prog_w); free(prog_w); }
    if (argv && argv[0]) for (size_t i = 1; argv[i]; ++i) {
        wchar_t* aw = utf8_to_wide(argv[i]);
        if (aw) { append_quoted_w(&cmd_w, &cmd_len, &cmd_cap, aw); free(aw); }
    }
    wchar_t* env_w = build_env_with_term();
    PROCESS_INFORMATION pi; memset(&pi, 0, sizeof(pi));
    BOOL ok = cmd_w && CreateProcessW(NULL, cmd_w, NULL, NULL, FALSE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, env_w, cwd, &si.StartupInfo, &pi);
    free(env_w); free(cmd_w); DeleteProcThreadAttributeList(attr); free(attr);
    if (!ok) { g_pty.close_fn(hpc); CloseHandle(in_w); CloseHandle(out_r); return NULL; }
    CloseHandle(pi.hThread);
    kova_pal_pty_t* p = (kova_pal_pty_t*)calloc(1, sizeof(kova_pal_pty_t));
    p->hpc = hpc; p->pipe_in_write = in_w; p->pipe_out_read = out_r; p->child_proc = pi.hProcess; p->child_pid = pi.dwProcessId;
    p->reader_thread = CreateThread(NULL, 0, conpty_reader_main, p, 0, NULL);
    return p;
}
kova_pal_pty_t* kova_pal_pty_spawn(const char* prog, const char* const* argv, uint16_t cols, uint16_t rows) {
    return spawn_at(NULL, prog, argv, cols, rows);
}
void kova_pal_pty_destroy(kova_pal_pty_t* pty) {
    if (!pty) return;
    // Explicit pane disposal may race shell initialization. Do not synchronously
    // close the console while its client is still waiting for startup input.
    if (pty->child_proc && WaitForSingleObject(pty->child_proc, 0) == WAIT_TIMEOUT) {
        if (pty->pipe_in_write) {
            CloseHandle(pty->pipe_in_write);
            pty->pipe_in_write = NULL;
        }
        if (WaitForSingleObject(pty->child_proc, 100) == WAIT_TIMEOUT) {
            TerminateProcess(pty->child_proc, 1);
            WaitForSingleObject(pty->child_proc, 1000);
        }
    }
    close_conpty_and_join(pty, true);
    if (pty->child_proc) {
        CloseHandle(pty->child_proc);
    }
    free(pty);
}
int64_t kova_pal_pty_read(kova_pal_pty_t* pty, uint8_t* out_buf, size_t max_len) {
    if (!pty || !out_buf || max_len == 0) return -1;
    uint32_t tail = atomic_load_explicit(&pty->rx_tail, memory_order_relaxed);
    uint32_t head = atomic_load_explicit(&pty->rx_head, memory_order_acquire);
    uint32_t avail = head - tail;
    if (avail == 0) return atomic_load_explicit(&pty->rx_eof, memory_order_acquire) ? -1 : 0;
    uint32_t take = (max_len < avail) ? (uint32_t)max_len : avail;
    uint32_t idx = tail & (KOVA_WIN32_PTY_SPSC_CAP - 1u), first = KOVA_WIN32_PTY_SPSC_CAP - idx;
    if (first > take) first = take;
    memcpy(out_buf, pty->rx_ring + idx, first);
    if (take > first) memcpy(out_buf + first, pty->rx_ring, take - first);
    atomic_store_explicit(&pty->rx_tail, tail + take, memory_order_release);
    if (avail >= (KOVA_WIN32_PTY_SPSC_CAP - 65536u) && g_pty.wake_fn) g_pty.wake_fn((void*)(uintptr_t)&pty->rx_tail);
    return (int64_t)take;
}
int64_t kova_pal_pty_write(kova_pal_pty_t* pty, const uint8_t* buf, size_t len) {
    if (!pty || !pty->pipe_in_write || (!buf && len > 0)) return -1;
    DWORD written = 0;
    return (len == 0) ? 0 : (WriteFile(pty->pipe_in_write, buf, (DWORD)len, &written, NULL) ? (int64_t)written : -1);
}
bool kova_pal_pty_resize(kova_pal_pty_t* pty, uint16_t cols, uint16_t rows) {
    if (!pty || !pty->hpc || !g_pty.resize_fn || cols == 0 || rows == 0) return false;
    COORD sz = {(SHORT)cols, (SHORT)rows};
    return SUCCEEDED(g_pty.resize_fn(pty->hpc, sz));
}
bool kova_pal_pty_poll_exit(kova_pal_pty_t* pty, int32_t* out_exit_code) {
    if (!pty) return true;
    if (!pty->child_done && pty->child_proc && WaitForSingleObject(pty->child_proc, 0) == WAIT_OBJECT_0) {
        DWORD code = 0; GetExitCodeProcess(pty->child_proc, &code); pty->exit_code = (int32_t)code; pty->child_done = true;
    }
    if (pty->child_done && !pty->exited) {
        uint32_t used = atomic_load_explicit(&pty->rx_head, memory_order_acquire) - atomic_load_explicit(&pty->rx_tail, memory_order_relaxed);
        if (used < (KOVA_WIN32_PTY_SPSC_CAP / 2u)) { close_conpty_and_join(pty, false); pty->exited = true; }
    }
    if (pty->exited && out_exit_code) *out_exit_code = pty->exit_code;
    return pty->exited;
}
bool kova_pty_pal_query_tty_flags(const kova_pal_pty_t* pty, uint32_t* flags_out) {
    if (flags_out) *flags_out = 0u;
    if (!pty || !pty->child_proc || pty->exited) return false;
    DWORD st = WaitForSingleObject(pty->child_proc, 0);
    if (st != WAIT_TIMEOUT) {
        if (flags_out) *flags_out = KOVA_TTY_FLAG_KNOWN;
        return true;
    }
    if (flags_out) *flags_out = KOVA_TTY_FLAG_KNOWN | KOVA_TTY_FLAG_ECHO | KOVA_TTY_FLAG_ICANON;
    return true;
}
bool kova_pal_pty_is_echo_enabled(const kova_pal_pty_t* pty) {
    uint32_t flags = 0u;
    return kova_pty_pal_query_tty_flags(pty, &flags) && ((flags & KOVA_TTY_FLAG_ECHO) != 0u);
}
kova_pal_pty_t* kova_pal_pty_spawn_shell_integrated(const char* shell_prog,
                                                    const char* cwd,
                                                    const char* integration_dir,
                                                    uint16_t cols,
                                                    uint16_t rows) {
    wchar_t* dir = cwd && *cwd ? utf8_to_wide(cwd) : NULL;
    if (cwd && *cwd && !dir) return NULL;
    char pwsh_cmd[4200];
    bool has_pwsh_hook = build_pwsh_script_cmd(integration_dir, pwsh_cmd, sizeof(pwsh_cmd));
    kova_pal_pty_t* child = NULL;
    if (shell_prog && *shell_prog) {
        if (strncmp(shell_prog, "ssh ", 4) == 0) {
            const char* argv[] = {"ssh.exe", "--", shell_prog + 4, NULL};
            child = spawn_at(dir, argv[0], argv, cols, rows);
        } else if (has_pwsh_hook && shell_is_powershell(shell_prog)) {
            const char* argv[] = {shell_prog, "-NoLogo", "-NoExit", "-Command", pwsh_cmd, NULL};
            child = spawn_at(dir, shell_prog, argv, cols, rows);
        } else {
            child = spawn_at(dir, shell_prog, NULL, cols, rows);
        }
    } else {
        const char* cands[] = {"pwsh.exe", "powershell.exe", "cmd.exe"};
        for (int i = 0; i < 3 && !child; ++i) {
            if (has_pwsh_hook && i < 2) {
                const char* argv[] = {cands[i], "-NoLogo", "-NoExit", "-Command", pwsh_cmd, NULL};
                child = spawn_at(dir, cands[i], argv, cols, rows);
            } else {
                child = spawn_at(dir, cands[i], NULL, cols, rows);
            }
        }
    }
    free(dir);
    return child;
}
static bool is_conhost_exe(const wchar_t* name) {
    if (!name || !*name) return false;
    const wchar_t* a = L"conhost.exe";
    const wchar_t* b = L"openconsole.exe";
    bool ma = true, mb = true;
    for (size_t i = 0; name[i] || a[i]; ++i) {
        if (wlower_ascii(name[i]) != a[i]) { ma = false; break; }
        if (!name[i] || !a[i]) { ma = (name[i] == a[i]); break; }
    }
    if (ma) return true;
    for (size_t i = 0; name[i] || b[i]; ++i) {
        if (wlower_ascii(name[i]) != b[i]) { mb = false; break; }
        if (!name[i] || !b[i]) { mb = (name[i] == b[i]); break; }
    }
    return mb;
}
size_t kova_pal_pty_foreground_process(const kova_pal_pty_t* pty, char* out_buf, size_t cap) {
    if (!out_buf || cap == 0) return 0u;
    out_buf[0] = '\0';
    if (!pty || pty->child_pid == 0 || pty->exited) return 0u;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0u;
    enum { MAX_PROCS = 256 };
    DWORD pids[MAX_PROCS];
    DWORD ppids[MAX_PROCS];
    wchar_t names[MAX_PROCS][MAX_PATH];
    size_t count = 0;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (count < MAX_PROCS) {
                pids[count] = pe.th32ProcessID;
                ppids[count] = pe.th32ParentProcessID;
                wcsncpy_s(names[count], MAX_PATH, pe.szExeFile, _TRUNCATE);
                ++count;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    int root_idx = -1;
    for (size_t i = 0; i < count; ++i) {
        if (pids[i] == pty->child_pid) { root_idx = (int)i; break; }
    }
    if (root_idx < 0) return 0u;
    int q_idx[MAX_PROCS];
    int q_depth[MAX_PROCS];
    bool visited[MAX_PROCS];
    memset(visited, 0, sizeof(visited));
    size_t qh = 0, qt = 0;
    q_idx[qt] = root_idx; q_depth[qt] = 0; ++qt;
    visited[root_idx] = true;
    int best_idx = -1;
    int best_depth = -1;
    while (qh < qt) {
        int cur = q_idx[qh];
        int cd = q_depth[qh];
        ++qh;
        if (!is_conhost_exe(names[cur]) && cd >= best_depth) {
            best_idx = cur;
            best_depth = cd;
        }
        for (size_t i = 0; i < count; ++i) {
            if (!visited[i] && ppids[i] == pids[cur] && qt < MAX_PROCS) {
                visited[i] = true;
                q_idx[qt] = (int)i;
                q_depth[qt] = cd + 1;
                ++qt;
            }
        }
    }
    int chosen = (best_idx >= 0) ? best_idx : root_idx;
    int need = WideCharToMultiByte(CP_UTF8, 0, names[chosen], -1, out_buf, (int)cap, NULL, NULL);
    if (need <= 1) {
        out_buf[0] = '\0';
        return 0u;
    }
    out_buf[cap - 1] = '\0';
    return strlen(out_buf);
}
static DWORD WINAPI settings_watcher_main(LPVOID arg) {
    (void)arg;
    HANDLE chg = FindFirstChangeNotificationW(
        g_watch_dir, FALSE,
        FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE);
    if (chg == INVALID_HANDLE_VALUE) return 0;
    HANDLE waits[2] = { g_watch_stop_event, chg };
    for (;;) {
        DWORD res = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (res == WAIT_OBJECT_0) break;
        if (res == WAIT_OBJECT_0 + 1) {
            pty_notify_wake_window();
            if (!FindNextChangeNotification(chg)) break;
        } else {
            break;
        }
    }
    FindCloseChangeNotification(chg);
    return 0;
}
void kova_pal_pty_set_wake_window(void* win_ptr) {
    atomic_store_explicit(&g_pty_wake_win, (uintptr_t)win_ptr, memory_order_release);
}
void kova_pal_pty_stop_settings_watcher(void) {
    if (g_watch_stop_event) SetEvent(g_watch_stop_event);
    if (g_watch_thread) {
        WaitForSingleObject(g_watch_thread, 250);
        CloseHandle(g_watch_thread);
        g_watch_thread = NULL;
    }
    if (g_watch_stop_event) {
        CloseHandle(g_watch_stop_event);
        g_watch_stop_event = NULL;
    }
}
bool kova_pal_pty_start_settings_watcher(const char* dir_path, void* win_ptr) {
    kova_pal_pty_stop_settings_watcher();
    if (!dir_path || !*dir_path || !win_ptr) return false;
    atomic_store_explicit(&g_pty_wake_win, (uintptr_t)win_ptr, memory_order_release);
    int n = MultiByteToWideChar(CP_UTF8, 0, dir_path, -1, g_watch_dir, MAX_PATH);
    if (n <= 0) return false;
    for (int i = 0; i < n; ++i) if (g_watch_dir[i] == L'/') g_watch_dir[i] = L'\\';
    DWORD attrs = GetFileAttributesW(g_watch_dir);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) return false;
    g_watch_stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_watch_stop_event) return false;
    g_watch_thread = CreateThread(NULL, 0, settings_watcher_main, NULL, 0, NULL);
    if (!g_watch_thread) {
        CloseHandle(g_watch_stop_event);
        g_watch_stop_event = NULL;
        return false;
    }
    return true;
}
#endif
