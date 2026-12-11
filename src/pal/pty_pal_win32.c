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
    bool exited;
    int32_t exit_code;
    uint8_t rx_ring[KOVA_WIN32_PTY_SPSC_CAP];
};
static DWORD WINAPI conpty_reader_main(LPVOID arg) {
    kova_pal_pty_t* p = (kova_pal_pty_t*)arg;
    uint8_t chunk[65536];
    while (!atomic_load_explicit(&p->stop_flag, memory_order_relaxed)) {
        DWORD got = 0;
        if (!ReadFile(p->pipe_out_read, chunk, sizeof(chunk), &got, NULL) || got == 0) {
            atomic_store_explicit(&p->rx_eof, true, memory_order_release);
            break;
        }
        uint32_t off = 0;
        while (off < got && !atomic_load_explicit(&p->stop_flag, memory_order_relaxed)) {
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
    si.lpAttributeList = attr;
    if (!attr || !InitializeProcThreadAttributeList(attr, 1, 0, &attr_sz) ||
        !UpdateProcThreadAttribute(attr, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, hpc, sizeof(hpc), NULL, NULL)) {
        free(attr);
        g_conpty.close_fn(hpc);
        CloseHandle(in_w);
        CloseHandle(out_r);
        return NULL;
    }
    size_t cmd_cap = strlen(prog) + 64;
    if (argv) {
        for (size_t i = 0; argv[i]; ++i) cmd_cap += strlen(argv[i]) + 4;
    }
    char* cmd_utf8 = (char*)calloc(cmd_cap, 1);
    if (argv && argv[0]) {
        for (size_t i = 0; argv[i]; ++i) {
            if (i > 0) strcat(cmd_utf8, " ");
            strcat(cmd_utf8, "\"");
            strcat(cmd_utf8, argv[i]);
            strcat(cmd_utf8, "\"");
        }
    } else {
        strcpy(cmd_utf8, prog);
    }
    wchar_t* cmd_w = utf8_to_wide(cmd_utf8);
    free(cmd_utf8);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    BOOL ok = cmd_w && CreateProcessW(NULL, cmd_w, NULL, NULL, FALSE,
                                      EXTENDED_STARTUPINFO_PRESENT, NULL, NULL,
                                      &si.StartupInfo, &pi);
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
    atomic_store_explicit(&pty->stop_flag, true, memory_order_release);
    if (pty->hpc && g_conpty.close_fn) g_conpty.close_fn(pty->hpc);
    if (pty->pipe_in_write) CloseHandle(pty->pipe_in_write);
    if (pty->pipe_out_read) CloseHandle(pty->pipe_out_read);
    if (pty->reader_thread) {
        WaitForSingleObject(pty->reader_thread, 500);
        CloseHandle(pty->reader_thread);
    }
    if (pty->child_proc) {
        if (WaitForSingleObject(pty->child_proc, 50) == WAIT_TIMEOUT) TerminateProcess(pty->child_proc, 1);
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
    if (!pty->exited && pty->child_proc) {
        if (WaitForSingleObject(pty->child_proc, 0) == WAIT_OBJECT_0) {
            DWORD code = 0;
            GetExitCodeProcess(pty->child_proc, &code);
            pty->exit_code = (int32_t)code;
            pty->exited = true;
        }
    }
    if (pty->exited && out_exit_code) *out_exit_code = pty->exit_code;
    return pty->exited;
}
bool kova_pal_pty_is_echo_enabled(const kova_pal_pty_t* pty) { return pty != NULL; }
#endif
