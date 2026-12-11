#if defined(_WIN32)
#define _CRT_SECURE_NO_WARNINGS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#elif !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#endif
#include "kova/pal/kova_ssh_askpass_pal.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KOVA_AP_MAGIC 0x4B564150u
#define KOVA_AP_MAX_TOK 128u
#define KOVA_AP_MAX_PROMPT 4096u
#define KOVA_AP_MAX_SECRET 1024u
#define KOVA_AP_AUTH_ERR 0xFFFFFFFFu

typedef struct { uint32_t magic, a, b; } kova_ap_hdr_t;
typedef bool (*kova_ap_io_fn)(void* ctx, void* buf, size_t len, bool is_write);

/* Pure-Kova askpass policy evaluator (constant-time token + prompt classification + tampering hard-block). */
extern uint32_t kova_ssh_eval_askpass_policy(
    const char* et, size_t el, const char* rt, size_t rl, const char* pr, size_t pl, uint32_t* out_kind);
#if defined(_WIN32)
uint32_t kova_ssh_eval_askpass_policy_stub(const char* a, size_t b, const char* c, size_t d, const char* e, size_t f, uint32_t* g) {
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; if (g) *g = 0u; return 0u;
}
#pragma comment(linker, "/alternatename:kova_ssh_eval_askpass_policy=kova_ssh_eval_askpass_policy_stub")
#else
__attribute__((weak)) uint32_t kova_ssh_eval_askpass_policy(const char* a, size_t b, const char* c, size_t d, const char* e, size_t f, uint32_t* g) {
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; if (g) *g = 0u; return 0u;
}
#endif

void kova_pal_secure_zero(void* ptr, size_t len) {
    if (!ptr || len == 0) return;
#if defined(_WIN32)
    SecureZeroMemory(ptr, len);
#else
    volatile uint8_t* p = (volatile uint8_t*)ptr; while (len-- > 0) *p++ = 0u;
    __asm__ __volatile__("" : : "r"(ptr) : "memory");
#endif
}
void kova_pal_ssh_sleep_ms(uint32_t ms) {
#if defined(_WIN32)
    Sleep(ms);
#else
    struct timespec ts = {(time_t)(ms / 1000u), (long)((ms % 1000u) * 1000000u)}; nanosleep(&ts, NULL);
#endif
}
static void os_random_hex(char* out_hex, size_t nbytes) {
    static const char kHex[] = "0123456789abcdef";
    uint8_t rnd[32] = {0}; bool ok = false; if (nbytes > 32u) nbytes = 32u;
#if defined(_WIN32)
    typedef LONG(WINAPI* pfn_BCR_t)(void*, unsigned char*, unsigned long, unsigned long);
    HMODULE bc = LoadLibraryExW(L"bcrypt.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (bc) { pfn_BCR_t fn = (pfn_BCR_t)(void*)GetProcAddress(bc, "BCryptGenRandom"); ok = fn && fn(NULL, rnd, (unsigned long)nbytes, 2UL) == 0; FreeLibrary(bc); }
    LARGE_INTEGER pc; QueryPerformanceCounter(&pc);
    uint64_t s = (uint64_t)pc.QuadPart ^ ((uint64_t)GetCurrentProcessId() << 32) ^ (uint64_t)GetTickCount64();
#else
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) { size_t o = 0; for (ssize_t r; o < nbytes && (r = read(fd, rnd + o, nbytes - o)) > 0;) o += (size_t)r; close(fd); ok = (o == nbytes); }
    uint64_t s = (uint64_t)getpid() ^ ((uint64_t)time(NULL) << 21) ^ (uintptr_t)out_hex;
#endif
    if (!ok) for (size_t i = 0; i < nbytes; ++i) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; rnd[i] = (uint8_t)s; }
    for (size_t i = 0; i < nbytes; ++i) { out_hex[i * 2] = kHex[rnd[i] >> 4]; out_hex[i * 2 + 1] = kHex[rnd[i] & 0xFu]; }
    out_hex[nbytes * 2] = '\0'; kova_pal_secure_zero(rnd, sizeof(rnd));
}

#if defined(_WIN32)
static wchar_t* ssh_u8_to_w(const char* s) {
    int n = s ? MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0) : 0;
    wchar_t* w = (n > 0) ? (wchar_t*)calloc((size_t)n, sizeof(wchar_t)) : NULL;
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}
#endif

/* Thin OS filesystem syscalls powering Pure-Kova `~/.ssh/config` Include/glob/cycle expansion. */
size_t kova_pal_ssh_get_home_dir(char* out_buf, size_t buf_cap) {
#if defined(_WIN32)
    const char* h = getenv("USERPROFILE"); if (!h || !h[0]) h = getenv("HOME");
#else
    const char* h = getenv("HOME");
#endif
    size_t n = (h && h[0]) ? strlen(h) : 0;
    if (n > 0 && out_buf && buf_cap > 0) { size_t cp = n < buf_cap - 1 ? n : buf_cap - 1; memcpy(out_buf, h, cp); out_buf[cp] = '\0'; }
    return n;
}

bool kova_pal_ssh_canonical_path(const char* in_path, char* out_buf, size_t buf_cap) {
    if (!in_path || !in_path[0] || !out_buf || buf_cap < 2) return false;
#if defined(_WIN32)
    wchar_t *wp = ssh_u8_to_w(in_path), full[512];
    DWORD n = wp ? GetFullPathNameW(wp, 512, full, NULL) : 0; free(wp);
    if (n == 0 || n >= 512 || WideCharToMultiByte(CP_UTF8, 0, full, -1, out_buf, (int)buf_cap, NULL, NULL) <= 0) return false;
    for (size_t i = 0; out_buf[i]; ++i) {
        if (out_buf[i] >= 'A' && out_buf[i] <= 'Z') out_buf[i] = (char)(out_buf[i] + 32);
        if (out_buf[i] == '/') out_buf[i] = '\\';
    }
    return true;
#else
    char r[PATH_MAX]; snprintf(out_buf, buf_cap, "%s", realpath(in_path, r) ? r : in_path); return true;
#endif
}

int64_t kova_pal_ssh_read_file_ro(const char* path, char* out_buf, size_t buf_cap) {
    FILE* fp = (path && path[0]) ? fopen(path, "rb") : NULL; if (!fp) return -1;
    long sz = (fseek(fp, 0, SEEK_END) == 0) ? ftell(fp) : -1;
    if (sz < 0) { fclose(fp); return -1; }
    if (sz > 262144L) sz = 262144L;
    if (out_buf && buf_cap > 0) {
        rewind(fp); size_t want = (size_t)sz < buf_cap - 1 ? (size_t)sz : buf_cap - 1;
        out_buf[want > 0 ? fread(out_buf, 1, want, fp) : 0] = '\0';
    }
    fclose(fp); return (int64_t)sz;
}

int64_t kova_pal_ssh_list_dir(const char* dir_path, char* out_nl, size_t buf_cap) {
    if (!dir_path || !dir_path[0]) return -1;
    size_t pos = 0;
#if defined(_WIN32)
    char pat[520]; snprintf(pat, sizeof(pat), "%s\\*", dir_path);
    wchar_t* pw = ssh_u8_to_w(pat); WIN32_FIND_DATAW fd;
    HANDLE hf = pw ? FindFirstFileW(pw, &fd) : INVALID_HANDLE_VALUE; free(pw);
    if (hf == INVALID_HANDLE_VALUE) return -1;
    do {
        char u8[260];
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, u8, (int)sizeof(u8), NULL, NULL) > 0) {
            size_t l = strlen(u8);
            if (out_nl && pos + l + 1 < buf_cap) { memcpy(out_nl + pos, u8, l); out_nl[pos + l] = '\n'; }
            pos += l + 1;
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
#else
    DIR* d = opendir(dir_path); if (!d) return -1;
    for (struct dirent* e; (e = readdir(d)) != NULL;) {
        if (e->d_name[0] == '.') continue;
        size_t l = strlen(e->d_name);
        if (out_nl && pos + l + 1 < buf_cap) { memcpy(out_nl + pos, e->d_name, l); out_nl[pos + l] = '\n'; }
        pos += l + 1;
    }
    closedir(d);
#endif
    if (out_nl && buf_cap > 0) out_nl[pos < buf_cap ? pos : buf_cap - 1] = '\0';
    return (int64_t)pos;
}

/* Shared IPC framing over OS-agnostic read/write callback (Win32 Named Pipe / POSIX AF_UNIX 0600). */
struct kova_pal_ssh_askpass_server {
    kova_pal_ssh_askpass_cb_t cb; void* user_data;
    char endpoint[256], token[65]; size_t token_len;
    _Atomic bool stop_flag;
    _Atomic uint32_t handled_count, hard_blocked_count, secrets_zeroed_count, rejected_token_count;
#if defined(_WIN32)
    HANDLE thread_handle, stop_event; wchar_t endpoint_w[256];
#else
    pthread_t thread_id; bool thread_started; int listen_fd;
#endif
};
static _Atomic uint32_t g_ap_seq = 1u;

static void ap_serve_one(kova_pal_ssh_askpass_server_t* srv, kova_ap_io_fn io, void* ctx) {
    kova_ap_hdr_t rq;
    if (!io(ctx, &rq, sizeof(rq), false) || rq.magic != KOVA_AP_MAGIC ||
        rq.a > KOVA_AP_MAX_TOK || rq.b > KOVA_AP_MAX_PROMPT) return;
    char tok[KOVA_AP_MAX_TOK + 1] = {0}, pr[KOVA_AP_MAX_PROMPT + 1] = {0}, sec[KOVA_AP_MAX_SECRET + 1] = {0};
    if ((rq.a == 0 || io(ctx, tok, rq.a, false)) && (rq.b == 0 || io(ctx, pr, rq.b, false))) {
        uint32_t kind = 0u, dec = KOVA_SSH_ASKPASS_DECISION_DENY; size_t slen = 0;
        uint32_t pol = kova_ssh_eval_askpass_policy(srv->token, srv->token_len, tok, rq.a, pr, rq.b, &kind);
        if (pol == KOVA_AP_AUTH_ERR) { atomic_fetch_add_explicit(&srv->rejected_token_count, 1u, memory_order_relaxed); dec = KOVA_AP_AUTH_ERR; }
        else {
            atomic_fetch_add_explicit(&srv->handled_count, 1u, memory_order_relaxed);
            if (pol == KOVA_SSH_ASKPASS_DECISION_HARD_BLOCKED) { atomic_fetch_add_explicit(&srv->hard_blocked_count, 1u, memory_order_relaxed); dec = KOVA_SSH_ASKPASS_DECISION_HARD_BLOCKED; }
            else if (srv->cb && srv->cb(kind, pr, rq.b, sec, KOVA_AP_MAX_SECRET, &slen, srv->user_data) == KOVA_SSH_ASKPASS_DECISION_ALLOW && slen <= KOVA_AP_MAX_SECRET) dec = KOVA_SSH_ASKPASS_DECISION_ALLOW;
        }
        kova_ap_hdr_t rs = {KOVA_AP_MAGIC, dec, dec == KOVA_SSH_ASKPASS_DECISION_ALLOW ? (uint32_t)slen : 0u};
        if (io(ctx, &rs, sizeof(rs), true) && rs.b > 0) (void)io(ctx, sec, rs.b, true);
    }
    kova_pal_secure_zero(sec, sizeof(sec)); kova_pal_secure_zero(tok, sizeof(tok));
    atomic_fetch_add_explicit(&srv->secrets_zeroed_count, 1u, memory_order_release);
}

static int32_t ap_client_exchange(
    kova_ap_io_fn io, void* ctx, const char* token, size_t tlen,
    const char* prompt, size_t plen, char* out_sec, size_t scap, size_t* slen) {
    kova_ap_hdr_t rq = {KOVA_AP_MAGIC, (uint32_t)tlen, (uint32_t)plen}, rs = {0, 0, 0};
    if (!io(ctx, &rq, sizeof(rq), true) || (tlen > 0 && !io(ctx, (void*)(uintptr_t)token, tlen, true)) ||
        (plen > 0 && !io(ctx, (void*)(uintptr_t)prompt, plen, true)) ||
        !io(ctx, &rs, sizeof(rs), false) || rs.magic != KOVA_AP_MAGIC) return -1;
    if (rs.a == KOVA_AP_AUTH_ERR) return -2;
    if (rs.a == KOVA_SSH_ASKPASS_DECISION_ALLOW && rs.b > 0) {
        if (rs.b > KOVA_AP_MAX_SECRET || !out_sec || rs.b >= scap || !io(ctx, out_sec, rs.b, false)) {
            if (out_sec) kova_pal_secure_zero(out_sec, scap);
            return -1;
        }
        out_sec[rs.b] = '\0'; if (slen) *slen = rs.b;
    }
    return (int32_t)rs.a;
}

#if defined(_WIN32)
typedef HANDLE(WINAPI* pfn_CNP_t)(LPCWSTR, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, LPSECURITY_ATTRIBUTES);
typedef BOOL(WINAPI* pfn_ConnNP_t)(HANDLE, LPOVERLAPPED);
typedef BOOL(WINAPI* pfn_DiscNP_t)(HANDLE);
typedef BOOL(WINAPI* pfn_WaitNP_t)(LPCWSTR, DWORD);
typedef BOOL(WINAPI* pfn_GOR_t)(HANDLE, LPOVERLAPPED, LPDWORD, BOOL);
static INIT_ONCE g_np_once = INIT_ONCE_STATIC_INIT;
static struct { pfn_CNP_t create; pfn_ConnNP_t conn; pfn_DiscNP_t disc; pfn_WaitNP_t wait; pfn_GOR_t gor; bool ok; } g_np;
static BOOL CALLBACK init_np_once(PINIT_ONCE o, PVOID p, PVOID* c) {
    (void)o; (void)p; (void)c; HMODULE k = GetModuleHandleW(L"kernel32.dll");
    if (k) {
        g_np.create = (pfn_CNP_t)(void*)GetProcAddress(k, "CreateNamedPipeW"); g_np.conn = (pfn_ConnNP_t)(void*)GetProcAddress(k, "ConnectNamedPipe");
        g_np.disc = (pfn_DiscNP_t)(void*)GetProcAddress(k, "DisconnectNamedPipe"); g_np.wait = (pfn_WaitNP_t)(void*)GetProcAddress(k, "WaitNamedPipeW");
        g_np.gor = (pfn_GOR_t)(void*)GetProcAddress(k, "GetOverlappedResult");
        g_np.ok = g_np.create && g_np.conn && g_np.disc && g_np.wait && g_np.gor;
    }
    return TRUE;
}
typedef struct { HANDLE h, stop; } w32_io_t;
static bool w32_ov_io(void* vctx, void* buf, size_t len, bool is_write) {
    w32_io_t* c = (w32_io_t*)vctx; uint8_t* p = (uint8_t*)buf;
    for (size_t off = 0; off < len;) {
        OVERLAPPED ov; memset(&ov, 0, sizeof(ov));
        HANDLE ev = c->stop ? CreateEventW(NULL, TRUE, FALSE, NULL) : NULL; if (c->stop && !ev) return false;
        ov.hEvent = ev; DWORD n = 0;
        BOOL ok = is_write ? WriteFile(c->h, p + off, (DWORD)(len - off), &n, c->stop ? &ov : NULL)
                           : ReadFile(c->h, p + off, (DWORD)(len - off), &n, c->stop ? &ov : NULL);
        if (!ok) {
            HANDLE hs[2] = {ev, c->stop};
            if (!c->stop || GetLastError() != ERROR_IO_PENDING ||
                WaitForMultipleObjects(2u, hs, FALSE, 5000) != WAIT_OBJECT_0 || !g_np.gor(c->h, &ov, &n, FALSE)) {
                if (c->stop) CancelIoEx(c->h, &ov); if (ev) CloseHandle(ev); return false;
            }
        }
        if (ev) CloseHandle(ev); if (n == 0) return false; off += (size_t)n;
    }
    return true;
}
static DWORD WINAPI w32_srv_main(LPVOID arg) {
    kova_pal_ssh_askpass_server_t* srv = (kova_pal_ssh_askpass_server_t*)arg;
    const DWORD kMode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | 0x00000008u; /* PIPE_REJECT_REMOTE_CLIENTS */
    while (!atomic_load_explicit(&srv->stop_flag, memory_order_acquire)) {
        HANDLE hp = g_np.create(srv->endpoint_w, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, kMode, 4, 8192, 8192, 0, NULL);
        if (hp == INVALID_HANDLE_VALUE) { Sleep(5); continue; }
        OVERLAPPED ov; memset(&ov, 0, sizeof(ov)); HANDLE cev = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!cev) { CloseHandle(hp); break; }
        ov.hEvent = cev; BOOL conn = g_np.conn(hp, &ov);
        if (!conn && GetLastError() == ERROR_IO_PENDING) {
            HANDLE hs[2] = {cev, srv->stop_event}; DWORD d = 0;
            if (WaitForMultipleObjects(2u, hs, FALSE, INFINITE) == WAIT_OBJECT_0) conn = g_np.gor(hp, &ov, &d, FALSE);
            else { CancelIoEx(hp, &ov); CloseHandle(cev); CloseHandle(hp); break; }
        } else if (!conn && GetLastError() == ERROR_PIPE_CONNECTED) conn = TRUE;
        CloseHandle(cev);
        if (conn && !atomic_load_explicit(&srv->stop_flag, memory_order_acquire)) {
            w32_io_t ioctx = {hp, srv->stop_event}; ap_serve_one(srv, w32_ov_io, &ioctx);
            FlushFileBuffers(hp); g_np.disc(hp);
        }
        CloseHandle(hp);
    }
    return 0;
}
#else
static int px_open_uds(const char* path, bool server) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a; memset(&a, 0, sizeof(a)); a.sun_family = AF_UNIX;
    if (fd < 0 || strlen(path) >= sizeof(a.sun_path)) { if (fd >= 0) close(fd); return -1; }
    strcpy(a.sun_path, path);
    if (server) {
        unlink(path);
        if (bind(fd, (struct sockaddr*)&a, sizeof(a)) != 0 || chmod(path, 0600) != 0 || listen(fd, 8) != 0) {
            close(fd); unlink(path); return -1;
        }
    } else if (connect(fd, (struct sockaddr*)&a, sizeof(a)) != 0) { close(fd); return -1; }
    return fd;
}
static bool px_io(void* vctx, void* buf, size_t len, bool is_write) {
    int fd = *(int*)vctx; uint8_t* p = (uint8_t*)buf;
    for (size_t off = 0; off < len;) {
        ssize_t n = is_write ? write(fd, p + off, len - off) : read(fd, p + off, len - off);
        if (n < 0 && errno == EINTR) continue; if (n <= 0) return false; off += (size_t)n;
    }
    return true;
}
static void* px_srv_main(void* arg) {
    kova_pal_ssh_askpass_server_t* srv = (kova_pal_ssh_askpass_server_t*)arg;
    while (!atomic_load_explicit(&srv->stop_flag, memory_order_acquire)) {
        struct pollfd pfd = {srv->listen_fd, POLLIN, 0};
        if (poll(&pfd, 1, 50) <= 0) continue;
        int cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd >= 0) { ap_serve_one(srv, px_io, &cfd); close(cfd); }
    }
    return NULL;
}
#endif

kova_pal_ssh_askpass_server_t* kova_pal_ssh_askpass_server_create(kova_pal_ssh_askpass_cb_t cb, void* user_data) {
#if defined(_WIN32)
    InitOnceExecuteOnce(&g_np_once, init_np_once, NULL, NULL); if (!g_np.ok) return NULL;
#endif
    kova_pal_ssh_askpass_server_t* srv = (kova_pal_ssh_askpass_server_t*)calloc(1, sizeof(*srv)); if (!srv) return NULL;
    srv->cb = cb; srv->user_data = user_data; os_random_hex(srv->token, 24u); srv->token_len = strlen(srv->token);
    uint32_t seq = atomic_fetch_add_explicit(&g_ap_seq, 1u, memory_order_relaxed); char nonce[17]; os_random_hex(nonce, 8u);
#if defined(_WIN32)
    snprintf(srv->endpoint, sizeof(srv->endpoint), "\\\\.\\pipe\\kova-ssh-askpass-%lu-%u-%s", (unsigned long)GetCurrentProcessId(), seq, nonce);
    MultiByteToWideChar(CP_UTF8, 0, srv->endpoint, -1, srv->endpoint_w, 256);
    srv->stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    srv->thread_handle = srv->stop_event ? CreateThread(NULL, 0, w32_srv_main, srv, 0, NULL) : NULL;
    if (!srv->thread_handle) { kova_pal_ssh_askpass_server_destroy(srv); return NULL; }
    Sleep(5);
#else
    const char* tmp = getenv("TMPDIR");
    snprintf(srv->endpoint, sizeof(srv->endpoint), "%s/kova-ssh-ap-%ld-%u-%s.sock", (tmp && tmp[0]) ? tmp : "/tmp", (long)getpid(), seq, nonce);
    srv->listen_fd = px_open_uds(srv->endpoint, true);
    if (srv->listen_fd < 0 || pthread_create(&srv->thread_id, NULL, px_srv_main, srv) != 0) { kova_pal_ssh_askpass_server_destroy(srv); return NULL; }
    srv->thread_started = true;
#endif
    return srv;
}

void kova_pal_ssh_askpass_server_destroy(kova_pal_ssh_askpass_server_t* srv) {
    if (!srv) return; atomic_store_explicit(&srv->stop_flag, true, memory_order_release);
#if defined(_WIN32)
    if (srv->stop_event) SetEvent(srv->stop_event);
    if (srv->thread_handle) { WaitForSingleObject(srv->thread_handle, 3000); CloseHandle(srv->thread_handle); }
    if (srv->stop_event) CloseHandle(srv->stop_event);
#else
    if (srv->thread_started) pthread_join(srv->thread_id, NULL);
    if (srv->listen_fd >= 0) close(srv->listen_fd);
    if (srv->endpoint[0]) unlink(srv->endpoint);
#endif
    kova_pal_secure_zero(srv->token, sizeof(srv->token)); free(srv);
}

const char* kova_pal_ssh_askpass_server_endpoint(const kova_pal_ssh_askpass_server_t* s) { return s ? s->endpoint : ""; }
const char* kova_pal_ssh_askpass_server_token(const kova_pal_ssh_askpass_server_t* s) { return s ? s->token : ""; }
uint32_t kova_pal_ssh_askpass_server_handled_count(const kova_pal_ssh_askpass_server_t* s) { return s ? atomic_load_explicit(&s->handled_count, memory_order_acquire) : 0u; }
uint32_t kova_pal_ssh_askpass_server_hard_blocked_count(const kova_pal_ssh_askpass_server_t* s) { return s ? atomic_load_explicit(&s->hard_blocked_count, memory_order_acquire) : 0u; }
uint32_t kova_pal_ssh_askpass_server_secrets_zeroed_count(const kova_pal_ssh_askpass_server_t* s) { return s ? atomic_load_explicit(&s->secrets_zeroed_count, memory_order_acquire) : 0u; }
uint32_t kova_pal_ssh_askpass_server_rejected_token_count(const kova_pal_ssh_askpass_server_t* s) { return s ? atomic_load_explicit(&s->rejected_token_count, memory_order_acquire) : 0u; }

int32_t kova_pal_ssh_askpass_client_exchange(
    const char* endpoint, const char* token, const char* prompt, size_t plen,
    char* out_sec, size_t scap, size_t* slen) {
    if (slen) *slen = 0; if (out_sec && scap > 0) out_sec[0] = '\0';
    if (!endpoint || !endpoint[0] || !token || plen > KOVA_AP_MAX_PROMPT || (plen > 0 && !prompt)) return -1;
    size_t tlen = strlen(token); if (tlen > KOVA_AP_MAX_TOK) return -1;
#if defined(_WIN32)
    InitOnceExecuteOnce(&g_np_once, init_np_once, NULL, NULL);
    wchar_t* ew = g_np.ok ? ssh_u8_to_w(endpoint) : NULL; if (!ew) return -1;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 20 && h == INVALID_HANDLE_VALUE; ++i) {
        h = CreateFileW(ew, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) { if (GetLastError() == ERROR_PIPE_BUSY) g_np.wait(ew, 250); else Sleep(10); }
    }
    free(ew); if (h == INVALID_HANDLE_VALUE) return -1;
    w32_io_t ioctx = {h, NULL};
    int32_t rc = ap_client_exchange(w32_ov_io, &ioctx, token, tlen, prompt, plen, out_sec, scap, slen);
    CloseHandle(h); return rc;
#else
    int fd = px_open_uds(endpoint, false); if (fd < 0) return -1;
    int32_t rc = ap_client_exchange(px_io, &fd, token, tlen, prompt, plen, out_sec, scap, slen);
    close(fd); return rc;
#endif
}

/* Mutex-scoped SSH_ASKPASS env-injected PTY subprocess spawn. */
#if defined(_WIN32)
static INIT_ONCE g_env_once = INIT_ONCE_STATIC_INIT; static CRITICAL_SECTION g_env_cs;
static BOOL CALLBACK init_env_cs(PINIT_ONCE o, PVOID p, PVOID* c) { (void)o; (void)p; (void)c; InitializeCriticalSection(&g_env_cs); return TRUE; }
typedef struct { const wchar_t* k; bool had; wchar_t old[512]; } env_sv_t;
static void env_swap(env_sv_t* s, const wchar_t* k, const char* v) {
    s->k = k; DWORD n = GetEnvironmentVariableW(k, s->old, 512); s->had = (n > 0 && n < 512);
    wchar_t* wv = (v && v[0]) ? ssh_u8_to_w(v) : NULL; SetEnvironmentVariableW(k, wv);
    if (wv) { kova_pal_secure_zero(wv, (wcslen(wv) + 1) * sizeof(wchar_t)); free(wv); }
}
#define ENV_L(x) L##x
#define ENV_RESTORE(s) SetEnvironmentVariableW((s).k, (s).had ? (s).old : NULL)
#else
static pthread_mutex_t g_env_mu = PTHREAD_MUTEX_INITIALIZER;
typedef struct { const char* k; bool had; char old[512]; } env_sv_t;
static void env_swap(env_sv_t* s, const char* k, const char* v) {
    s->k = k; const char* c = getenv(k); s->had = (c != NULL); if (c) snprintf(s->old, sizeof(s->old), "%s", c);
    if (v && v[0]) setenv(k, v, 1); else unsetenv(k);
}
#define ENV_L(x) x
#define ENV_RESTORE(s) do { if ((s).had) setenv((s).k, (s).old, 1); else unsetenv((s).k); } while (0)
#endif

kova_pal_pty_t* kova_pal_ssh_pty_spawn(
    const char* prog, const char* const* argv, uint16_t cols, uint16_t rows,
    const char* askpass_bin, const char* endpoint, const char* token) {
    if (!prog || cols == 0 || rows == 0) return NULL;
    bool inj = askpass_bin && askpass_bin[0] && endpoint && endpoint[0];
#if defined(_WIN32)
    InitOnceExecuteOnce(&g_env_once, init_env_cs, NULL, NULL); EnterCriticalSection(&g_env_cs);
#else
    pthread_mutex_lock(&g_env_mu);
#endif
    env_sv_t sv[5]; memset(sv, 0, sizeof(sv));
    if (inj) {
        env_swap(&sv[0], ENV_L("SSH_ASKPASS"), askpass_bin); env_swap(&sv[1], ENV_L("SSH_ASKPASS_REQUIRE"), "force");
        env_swap(&sv[2], ENV_L("DISPLAY"), "kova-askpass:0"); env_swap(&sv[3], ENV_L("KOVA_SSH_ASKPASS_ENDPOINT"), endpoint);
        env_swap(&sv[4], ENV_L("KOVA_SSH_ASKPASS_TOKEN"), token ? token : "");
    }
    kova_pal_pty_t* pty = kova_pal_pty_spawn(prog, argv, cols, rows);
    if (inj) for (int i = 4; i >= 0; --i) { ENV_RESTORE(sv[i]); kova_pal_secure_zero(sv[i].old, sizeof(sv[i].old)); }
#if defined(_WIN32)
    LeaveCriticalSection(&g_env_cs);
#else
    pthread_mutex_unlock(&g_env_mu);
#endif
    return pty;
}
