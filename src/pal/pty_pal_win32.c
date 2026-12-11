#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "kova/pal/kova_pty_pal.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#define KOVA_WIN32_PTY_SPSC_CAP 262144u
/* Weak fallback for standalone CLI builds without render_pal (mirrors pty_pal_posix.c). */
void kova_pal_mono_font_destroy_stub(void* f) { (void)f; }
#pragma comment(linker, "/alternatename:kova_pal_mono_font_destroy=kova_pal_mono_font_destroy_stub")
typedef HRESULT(WINAPI* pfn_CreatePseudoConsole)(COORD, HANDLE, HANDLE, DWORD, HPCON*);
typedef HRESULT(WINAPI* pfn_ResizePseudoConsole)(HPCON, COORD);
typedef void(WINAPI* pfn_ClosePseudoConsole)(HPCON);
typedef struct {
    pfn_CreatePseudoConsole create_fn;
    pfn_ResizePseudoConsole resize_fn;
    pfn_ClosePseudoConsole close_fn;
} kova_conpty_vtbl_t;
static INIT_ONCE g_conpty_once = INIT_ONCE_STATIC_INIT;
static kova_conpty_vtbl_t g_conpty = {0};
static BOOL CALLBACK init_conpty_once(PINIT_ONCE once, PVOID param, PVOID* ctx) {
    (void)once; (void)param; (void)ctx;
    HMODULE mod = LoadLibraryExW(L"conpty.dll", NULL, LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
    if (!mod) mod = GetModuleHandleW(L"kernel32.dll");
    if (mod) {
        g_conpty.create_fn = (pfn_CreatePseudoConsole)(void*)GetProcAddress(mod, "CreatePseudoConsole");
        g_conpty.resize_fn = (pfn_ResizePseudoConsole)(void*)GetProcAddress(mod, "ResizePseudoConsole");
        g_conpty.close_fn = (pfn_ClosePseudoConsole)(void*)GetProcAddress(mod, "ClosePseudoConsole");
    }
    return TRUE;
}
struct kova_pal_pty {
    HPCON hpc;
    HANDLE pipe_in_write;
    HANDLE pipe_out_read;
    HANDLE child_proc;
    HANDLE reader_thread;
    _Atomic uint32_t rx_head;
    _Atomic uint32_t rx_tail;
    _Atomic bool rx_eof;
    _Atomic bool stop_flag;
    bool child_done;
    bool exited;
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
            break;
        }
        if (atomic_load_explicit(&p->stop_flag, memory_order_acquire)) {
            /* Keep draining pipe until ClosePseudoConsole closes the write end to avoid deadlock. */
            continue;
        }
        uint32_t off = 0;
        while (off < got && !atomic_load_explicit(&p->stop_flag, memory_order_acquire)) {
            uint32_t head = atomic_load_explicit(&p->rx_head, memory_order_relaxed);
            uint32_t tail = atomic_load_explicit(&p->rx_tail, memory_order_acquire);
            uint32_t used = head - tail;
            if (used >= KOVA_WIN32_PTY_SPSC_CAP) {
                Sleep(1);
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
            off += take;
        }
    }
    return 0;
}
static wchar_t* utf8_to_wide(const char* s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t* w = (wchar_t*)calloc((size_t)n, sizeof(wchar_t));
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}
static size_t wlen(const wchar_t* s) {
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}
static bool is_term_env_entry(const wchar_t* p) {
    return (p[0] == L'T' || p[0] == L't') && (p[1] == L'E' || p[1] == L'e') &&
           (p[2] == L'R' || p[2] == L'r') && (p[3] == L'M' || p[3] == L'm') && p[4] == L'=';
}
static void append_quoted_w(wchar_t** buf, size_t* len, size_t* cap, const wchar_t* arg) {
    size_t alen = wlen(arg);
    size_t need = *len + alen * 2 + 8;
    if (need > *cap) {
        size_t ncap = (*cap == 0) ? 256 : *cap;
        while (ncap < need) ncap *= 2;
        wchar_t* nb = (wchar_t*)realloc(*buf, ncap * sizeof(wchar_t));
        if (!nb) return;
        *buf = nb;
        *cap = ncap;
    }
    if (*len > 0) (*buf)[(*len)++] = L' ';
    bool quote = (alen == 0);
    for (size_t i = 0; !quote && i < alen; ++i) {
        wchar_t ch = arg[i];
        if (ch == L' ' || ch == L'\t' || ch == L'\n' || ch == L'\v' || ch == L'"') quote = true;
    }
    if (!quote) {
        memcpy(*buf + *len, arg, alen * sizeof(wchar_t));
        *len += alen;
        (*buf)[*len] = L'\0';
        return;
    }
    (*buf)[(*len)++] = L'"';
    size_t bs = 0;
    for (size_t i = 0; i < alen; ++i) {
        if (arg[i] == L'\\') { ++bs; continue; }
        if (arg[i] == L'"') {
            for (size_t k = 0; k < bs * 2 + 1; ++k) (*buf)[(*len)++] = L'\\';
        } else {
            for (size_t k = 0; k < bs; ++k) (*buf)[(*len)++] = L'\\';
        }
        bs = 0;
        (*buf)[(*len)++] = arg[i];
    }
    for (size_t k = 0; k < bs * 2; ++k) (*buf)[(*len)++] = L'\\';
    (*buf)[(*len)++] = L'"';
    (*buf)[*len] = L'\0';
}
static wchar_t* build_env_with_term(void) {
    LPWCH env = GetEnvironmentStringsW();
    size_t total = 0;
    if (env) {
        for (const wchar_t* p = env; *p; p += wlen(p) + 1) {
            if (is_term_env_entry(p)) continue;
            total += wlen(p) + 1;
        }
    }
    const wchar_t* term = L"TERM=xterm-256color";
    size_t tlen = wlen(term) + 1;
    wchar_t* out = (wchar_t*)calloc(total + tlen + 2, sizeof(wchar_t));
    if (out) {
        size_t pos = 0;
        if (env) {
            for (const wchar_t* p = env; *p; p += wlen(p) + 1) {
                if (is_term_env_entry(p)) continue;
                size_t l = wlen(p) + 1;
                memcpy(out + pos, p, l * sizeof(wchar_t));
                pos += l;
            }
        }
        memcpy(out + pos, term, tlen * sizeof(wchar_t));
        pos += tlen;
        out[pos] = L'\0';
    }
    if (env) FreeEnvironmentStringsW(env);
    return out;
}
static void close_conpty_and_join(kova_pal_pty_t* p, bool discard_remaining) {
    if (discard_remaining) atomic_store_explicit(&p->stop_flag, true, memory_order_release);
    if (p->pipe_in_write) { CloseHandle(p->pipe_in_write); p->pipe_in_write = NULL; }
    if (p->hpc && g_conpty.close_fn) { g_conpty.close_fn(p->hpc); p->hpc = NULL; }
    if (p->reader_thread) {
        WaitForSingleObject(p->reader_thread, discard_remaining ? 1000 : 2000);
        CloseHandle(p->reader_thread);
        p->reader_thread = NULL;
    }
    if (p->pipe_out_read) { CloseHandle(p->pipe_out_read); p->pipe_out_read = NULL; }
}
void* kova_pty_pal_calloc(size_t n, size_t s) { return calloc(n, s); }
void kova_pty_pal_free(void* p) { free(p); }
uint32_t kova_pal_pty_backend_kind(void) { return 3u; }
kova_pal_pty_t* kova_pal_pty_spawn(const char* prog, const char* const* argv, uint16_t cols, uint16_t rows) {
    InitOnceExecuteOnce(&g_conpty_once, init_conpty_once, NULL, NULL);
    if (!prog || cols == 0 || rows == 0 || !g_conpty.create_fn) return NULL;
    HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL;
    if (!CreatePipe(&in_r, &in_w, NULL, 65536) || !CreatePipe(&out_r, &out_w, NULL, 65536)) {
        if (in_r) CloseHandle(in_r);
        if (in_w) CloseHandle(in_w);
        return NULL;
    }
    COORD sz = {(SHORT)cols, (SHORT)rows};
    HPCON hpc = NULL;
    HRESULT hr = g_conpty.create_fn(sz, in_r, out_w, 0, &hpc);
    CloseHandle(in_r);
    CloseHandle(out_w);
    if (FAILED(hr) || !hpc) {
        CloseHandle(in_w);
        CloseHandle(out_r);
        return NULL;
    }
    SIZE_T attr_sz = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &attr_sz);
    LPPROC_THREAD_ATTRIBUTE_LIST attr = (LPPROC_THREAD_ATTRIBUTE_LIST)calloc(1, attr_sz);
    STARTUPINFOEXW si;
    memset(&si, 0, sizeof(si));
    si.StartupInfo.cb = sizeof(si);
    /* Explicit null std handles prevent redirected CI/CTest pipes from overriding ConPTY. */
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.lpAttributeList = attr;
    bool attr_init = attr && InitializeProcThreadAttributeList(attr, 1, 0, &attr_sz);
    if (!attr_init ||
        !UpdateProcThreadAttribute(attr, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, hpc, sizeof(hpc), NULL, NULL)) {
        if (attr_init) DeleteProcThreadAttributeList(attr);
        free(attr);
        g_conpty.close_fn(hpc);
        CloseHandle(in_w);
        CloseHandle(out_r);
        return NULL;
    }
    wchar_t* cmd_w = NULL;
    size_t cmd_len = 0, cmd_cap = 0;
    wchar_t* prog_w = utf8_to_wide(prog);
    if (prog_w) {
        append_quoted_w(&cmd_w, &cmd_len, &cmd_cap, prog_w);
        free(prog_w);
    }
    if (argv && argv[0]) {
        for (size_t i = 1; argv[i]; ++i) {
            wchar_t* aw = utf8_to_wide(argv[i]);
            if (aw) { append_quoted_w(&cmd_w, &cmd_len, &cmd_cap, aw); free(aw); }
        }
    }
    wchar_t* env_w = build_env_with_term();
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    BOOL ok = cmd_w && CreateProcessW(NULL, cmd_w, NULL, NULL, FALSE,
                                      EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                                      env_w, NULL, &si.StartupInfo, &pi);
    free(env_w);
    free(cmd_w);
    DeleteProcThreadAttributeList(attr);
    free(attr);
    if (!ok) {
        g_conpty.close_fn(hpc);
        CloseHandle(in_w);
        CloseHandle(out_r);
        return NULL;
    }
    CloseHandle(pi.hThread);
    kova_pal_pty_t* p = (kova_pal_pty_t*)calloc(1, sizeof(kova_pal_pty_t));
    p->hpc = hpc;
    p->pipe_in_write = in_w;
    p->pipe_out_read = out_r;
    p->child_proc = pi.hProcess;
    p->reader_thread = CreateThread(NULL, 0, conpty_reader_main, p, 0, NULL);
    return p;
}
void kova_pal_pty_destroy(kova_pal_pty_t* pty) {
    if (!pty) return;
    close_conpty_and_join(pty, true);
    if (pty->child_proc) {
        if (WaitForSingleObject(pty->child_proc, 100) == WAIT_TIMEOUT) {
            TerminateProcess(pty->child_proc, 1);
            WaitForSingleObject(pty->child_proc, 1000);
        }
        CloseHandle(pty->child_proc);
    }
    free(pty);
}
int64_t kova_pal_pty_read(kova_pal_pty_t* pty, uint8_t* out_buf, size_t max_len) {
    if (!pty || !out_buf || max_len == 0) return -1;
    uint32_t tail = atomic_load_explicit(&pty->rx_tail, memory_order_relaxed);
    uint32_t head = atomic_load_explicit(&pty->rx_head, memory_order_acquire);
    uint32_t avail = head - tail;
    if (avail == 0) {
        return atomic_load_explicit(&pty->rx_eof, memory_order_acquire) ? -1 : 0;
    }
    uint32_t take = (max_len < avail) ? (uint32_t)max_len : avail;
    uint32_t idx = tail & (KOVA_WIN32_PTY_SPSC_CAP - 1u);
    uint32_t first = KOVA_WIN32_PTY_SPSC_CAP - idx;
    if (first > take) first = take;
    memcpy(out_buf, pty->rx_ring + idx, first);
    if (take > first) memcpy(out_buf + first, pty->rx_ring, take - first);
    atomic_store_explicit(&pty->rx_tail, tail + take, memory_order_release);
    return (int64_t)take;
}
int64_t kova_pal_pty_write(kova_pal_pty_t* pty, const uint8_t* buf, size_t len) {
    if (!pty || !pty->pipe_in_write || (!buf && len > 0)) return -1;
    if (len == 0) return 0;
    DWORD written = 0;
    if (!WriteFile(pty->pipe_in_write, buf, (DWORD)len, &written, NULL)) return -1;
    return (int64_t)written;
}
bool kova_pal_pty_resize(kova_pal_pty_t* pty, uint16_t cols, uint16_t rows) {
    if (!pty || !pty->hpc || !g_conpty.resize_fn || cols == 0 || rows == 0) return false;
    COORD sz = {(SHORT)cols, (SHORT)rows};
    return SUCCEEDED(g_conpty.resize_fn(pty->hpc, sz));
}
bool kova_pal_pty_poll_exit(kova_pal_pty_t* pty, int32_t* out_exit_code) {
    if (!pty) return true;
    if (!pty->child_done && pty->child_proc) {
        if (WaitForSingleObject(pty->child_proc, 0) == WAIT_OBJECT_0) {
            DWORD code = 0;
            GetExitCodeProcess(pty->child_proc, &code);
            pty->exit_code = (int32_t)code;
            pty->child_done = true;
        }
    }
    if (pty->child_done && !pty->exited) {
        uint32_t used = atomic_load_explicit(&pty->rx_head, memory_order_acquire) -
                        atomic_load_explicit(&pty->rx_tail, memory_order_relaxed);
        /* Flush conhost's final rendered bytes once SPSC ring has headroom so callers draining after exit see all output. */
        if (used < (KOVA_WIN32_PTY_SPSC_CAP / 2u)) {
            close_conpty_and_join(pty, false);
            pty->exited = true;
        }
    }
    if (pty->exited && out_exit_code) *out_exit_code = pty->exit_code;
    return pty->exited;
}
bool kova_pal_pty_is_echo_enabled(const kova_pal_pty_t* pty) { return pty != NULL; }
#endif
