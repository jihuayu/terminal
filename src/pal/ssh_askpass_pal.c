#if defined(_WIN32) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#if !defined(_WIN32)
#if defined(__APPLE__)
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#else
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#endif
#endif

#include "kova/pal/kova_ssh_askpass_pal.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

#define KOVA_ASKPASS_MAGIC 0x4B564150u
#define KOVA_ASKPASS_MAX_TOKEN 128u
#define KOVA_ASKPASS_MAX_PROMPT 4096u
#define KOVA_ASKPASS_MAX_SECRET 1024u
#define KOVA_ASKPASS_DECISION_AUTH_ERR 0xFFFFFFFFu
#define KOVA_SSH_CFG_MAX_DEPTH 8
#define KOVA_SSH_CFG_MAX_VISITED 64
#define KOVA_SSH_CFG_MAX_BYTES (256u * 1024u)

typedef struct {
    uint32_t magic;
    uint32_t field_a;
    uint32_t field_b;
} kova_askpass_hdr_t;

void kova_pal_secure_zero(void* ptr, size_t len) {
    if (!ptr || len == 0) return;
#if defined(_WIN32)
    SecureZeroMemory(ptr, len);
#else
    volatile uint8_t* p = (volatile uint8_t*)ptr;
    while (len-- > 0) {
        *p++ = 0u;
    }
    __asm__ __volatile__("" : : "r"(ptr) : "memory");
#endif
}

static bool ascii_contains_ci_n(const char* hay, size_t hlen, const char* needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0) return true;
    if (!hay || nlen > hlen) return false;
    size_t limit = hlen - nlen;
    for (size_t i = 0; i <= limit; ++i) {
        size_t j = 0;
        for (; j < nlen; ++j) {
            unsigned char a = (unsigned char)hay[i + j];
            unsigned char b = (unsigned char)needle[j];
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + 32);
            if (a != b) break;
        }
        if (j == nlen) return true;
    }
    return false;
}

static bool constant_time_eq(const uint8_t* a, const uint8_t* b, size_t len) {
    uint8_t diff = 0u;
    for (size_t i = 0; i < len; ++i) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0u;
}

uint32_t kova_pal_ssh_classify_prompt(const char* prompt_utf8, size_t prompt_len) {
    if (!prompt_utf8 || prompt_len == 0) return KOVA_SSH_PROMPT_UNKNOWN;
    /* HostKey tampering / MITM is ALWAYS checked first and unconditionally hard-blocked. */
    if (ascii_contains_ci_n(prompt_utf8, prompt_len, "remote host identification has changed") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "man-in-the-middle") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "possible dns spoofing") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "offending") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "host key verification failed") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "host key has changed") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "it is possible that someone is doing something nasty")) {
        return KOVA_SSH_PROMPT_HOST_KEY_TAMPERING;
    }
    if (ascii_contains_ci_n(prompt_utf8, prompt_len, "are you sure you want to continue connecting") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "authenticity of host") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "can't be established") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "fingerprint")) {
        return KOVA_SSH_PROMPT_HOST_KEY_FIRST_TIME;
    }
    if (ascii_contains_ci_n(prompt_utf8, prompt_len, "passphrase")) {
        return KOVA_SSH_PROMPT_PASSPHRASE;
    }
    if (ascii_contains_ci_n(prompt_utf8, prompt_len, "verification code") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "one-time") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "authenticator") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "security code") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "token code") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "2fa") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "otp") ||
        ascii_contains_ci_n(prompt_utf8, prompt_len, "duo")) {
        return KOVA_SSH_PROMPT_OTP_2FA;
    }
    if (ascii_contains_ci_n(prompt_utf8, prompt_len, "password")) {
        return KOVA_SSH_PROMPT_PASSWORD;
    }
    return KOVA_SSH_PROMPT_UNKNOWN;
}

static void generate_random_hex_token(char* out_hex, size_t raw_bytes) {
    static const char kHex[] = "0123456789abcdef";
    uint8_t rnd[32];
    if (raw_bytes > sizeof(rnd)) raw_bytes = sizeof(rnd);
    memset(rnd, 0, sizeof(rnd));

    bool got_crypto = false;
#if defined(_WIN32)
    typedef LONG(WINAPI* pfn_BCryptGenRandom_t)(void*, unsigned char*, unsigned long, unsigned long);
    HMODULE bc = LoadLibraryExW(L"bcrypt.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (bc) {
        pfn_BCryptGenRandom_t fn = (pfn_BCryptGenRandom_t)(void*)GetProcAddress(bc, "BCryptGenRandom");
        if (fn && fn(NULL, rnd, (unsigned long)raw_bytes, 0x00000002UL /* BCRYPT_USE_SYSTEM_PREFERRED_RNG */) == 0) {
            got_crypto = true;
        }
        FreeLibrary(bc);
    }
    if (!got_crypto) {
        LARGE_INTEGER pc;
        QueryPerformanceCounter(&pc);
        uint64_t s = (uint64_t)pc.QuadPart ^ ((uint64_t)GetCurrentProcessId() << 32) ^ (uint64_t)GetTickCount64();
        for (size_t i = 0; i < raw_bytes; ++i) {
            s ^= s << 13;
            s ^= s >> 7;
            s ^= s << 17;
            rnd[i] = (uint8_t)(s & 0xFFu);
        }
    }
#else
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        size_t off = 0;
        while (off < raw_bytes) {
            ssize_t r = read(fd, rnd + off, raw_bytes - off);
            if (r <= 0) break;
            off += (size_t)r;
        }
        close(fd);
        if (off == raw_bytes) got_crypto = true;
    }
    if (!got_crypto) {
        uint64_t s = (uint64_t)getpid() ^ ((uint64_t)time(NULL) << 21) ^ (uintptr_t)out_hex;
        for (size_t i = 0; i < raw_bytes; ++i) {
            s ^= s << 13;
            s ^= s >> 7;
            s ^= s << 17;
            rnd[i] = (uint8_t)(s & 0xFFu);
        }
    }
#endif
    for (size_t i = 0; i < raw_bytes; ++i) {
        out_hex[i * 2] = kHex[(rnd[i] >> 4) & 0x0Fu];
        out_hex[i * 2 + 1] = kHex[rnd[i] & 0x0Fu];
    }
    out_hex[raw_bytes * 2] = '\0';
    kova_pal_secure_zero(rnd, sizeof(rnd));
}

struct kova_pal_ssh_askpass_server {
    kova_pal_ssh_askpass_cb_t cb;
    void* user_data;
    char endpoint[256];
    char token[65];
    size_t token_len;
    _Atomic bool stop_flag;
    _Atomic uint32_t handled_count;
    _Atomic uint32_t hard_blocked_count;
    _Atomic uint32_t secrets_zeroed_count;
    _Atomic uint32_t rejected_token_count;
#if defined(_WIN32)
    HANDLE thread_handle;
    HANDLE stop_event;
    wchar_t endpoint_w[256];
#else
    pthread_t thread_id;
    bool thread_started;
    int listen_fd;
#endif
};

static _Atomic uint32_t g_askpass_seq = 1u;

#if defined(_WIN32)
typedef HANDLE(WINAPI* pfn_CreateNamedPipeW_t)(
    LPCWSTR, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, LPSECURITY_ATTRIBUTES);
typedef BOOL(WINAPI* pfn_ConnectNamedPipe_t)(HANDLE, LPOVERLAPPED);
typedef BOOL(WINAPI* pfn_DisconnectNamedPipe_t)(HANDLE);
typedef BOOL(WINAPI* pfn_WaitNamedPipeW_t)(LPCWSTR, DWORD);
typedef BOOL(WINAPI* pfn_GetOverlappedResult_t)(HANDLE, LPOVERLAPPED, LPDWORD, BOOL);

static INIT_ONCE g_pipe_api_once = INIT_ONCE_STATIC_INIT;
static struct {
    pfn_CreateNamedPipeW_t create_pipe;
    pfn_ConnectNamedPipe_t connect_pipe;
    pfn_DisconnectNamedPipe_t disconnect_pipe;
    pfn_WaitNamedPipeW_t wait_pipe;
    pfn_GetOverlappedResult_t get_overlapped;
    bool ready;
} g_pipe_api;

static BOOL CALLBACK init_pipe_api_once(PINIT_ONCE o, PVOID p, PVOID* c) {
    (void)o;
    (void)p;
    (void)c;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (!k32) return TRUE;
    g_pipe_api.create_pipe = (pfn_CreateNamedPipeW_t)(void*)GetProcAddress(k32, "CreateNamedPipeW");
    g_pipe_api.connect_pipe = (pfn_ConnectNamedPipe_t)(void*)GetProcAddress(k32, "ConnectNamedPipe");
    g_pipe_api.disconnect_pipe = (pfn_DisconnectNamedPipe_t)(void*)GetProcAddress(k32, "DisconnectNamedPipe");
    g_pipe_api.wait_pipe = (pfn_WaitNamedPipeW_t)(void*)GetProcAddress(k32, "WaitNamedPipeW");
    g_pipe_api.get_overlapped = (pfn_GetOverlappedResult_t)(void*)GetProcAddress(k32, "GetOverlappedResult");
    g_pipe_api.ready = g_pipe_api.create_pipe && g_pipe_api.connect_pipe &&
                       g_pipe_api.disconnect_pipe && g_pipe_api.wait_pipe &&
                       g_pipe_api.get_overlapped;
    return TRUE;
}

static wchar_t* ssh_utf8_to_wide(const char* s) {
    if (!s) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t* w = (wchar_t*)calloc((size_t)n, sizeof(wchar_t));
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

static bool win32_ov_read_all(HANDLE h, void* buf, size_t len, HANDLE stop_ev) {
    uint8_t* p = (uint8_t*)buf;
    size_t off = 0;
    while (off < len) {
        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        HANDLE io_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!io_ev) return false;
        ov.hEvent = io_ev;
        DWORD got = 0;
        BOOL ok = ReadFile(h, p + off, (DWORD)(len - off), &got, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                CloseHandle(io_ev);
                return false;
            }
            HANDLE handles[2] = {io_ev, stop_ev};
            DWORD wr = WaitForMultipleObjects(stop_ev ? 2u : 1u, handles, FALSE, 5000);
            if (wr != WAIT_OBJECT_0) {
                CancelIoEx(h, &ov);
                CloseHandle(io_ev);
                return false;
            }
            if (!g_pipe_api.get_overlapped(h, &ov, &got, FALSE)) {
                CloseHandle(io_ev);
                return false;
            }
        }
        CloseHandle(io_ev);
        if (got == 0) return false;
        off += (size_t)got;
    }
    return true;
}

static bool win32_ov_write_all(HANDLE h, const void* buf, size_t len, HANDLE stop_ev) {
    const uint8_t* p = (const uint8_t*)buf;
    size_t off = 0;
    while (off < len) {
        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        HANDLE io_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!io_ev) return false;
        ov.hEvent = io_ev;
        DWORD wrote = 0;
        BOOL ok = WriteFile(h, p + off, (DWORD)(len - off), &wrote, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                CloseHandle(io_ev);
                return false;
            }
            HANDLE handles[2] = {io_ev, stop_ev};
            DWORD wr = WaitForMultipleObjects(stop_ev ? 2u : 1u, handles, FALSE, 5000);
            if (wr != WAIT_OBJECT_0) {
                CancelIoEx(h, &ov);
                CloseHandle(io_ev);
                return false;
            }
            if (!g_pipe_api.get_overlapped(h, &ov, &wrote, FALSE)) {
                CloseHandle(io_ev);
                return false;
            }
        }
        CloseHandle(io_ev);
        if (wrote == 0) return false;
        off += (size_t)wrote;
    }
    return true;
}
#else
static bool posix_read_all(int fd, void* buf, size_t len) {
    uint8_t* p = (uint8_t*)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t r = read(fd, p + off, len - off);
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (r == 0) return false;
        off += (size_t)r;
    }
    return true;
}

static bool posix_write_all(int fd, const void* buf, size_t len) {
    const uint8_t* p = (const uint8_t*)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, p + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        off += (size_t)w;
    }
    return true;
}
#endif

static void process_askpass_request(
    kova_pal_ssh_askpass_server_t* srv,
    const uint8_t* req_token,
    size_t req_token_len,
    const char* prompt,
    size_t prompt_len,
    uint32_t* out_decision,
    char* out_secret,
    size_t out_secret_cap,
    size_t* out_secret_len) {
    *out_decision = KOVA_SSH_ASKPASS_DECISION_DENY;
    *out_secret_len = 0;
    if (req_token_len != srv->token_len ||
        !constant_time_eq(req_token, (const uint8_t*)srv->token, srv->token_len)) {
        atomic_fetch_add_explicit(&srv->rejected_token_count, 1u, memory_order_relaxed);
        *out_decision = KOVA_ASKPASS_DECISION_AUTH_ERR;
        return;
    }

    atomic_fetch_add_explicit(&srv->handled_count, 1u, memory_order_relaxed);
    uint32_t kind = kova_pal_ssh_classify_prompt(prompt, prompt_len);

    /* SECURITY INVARIANT: HostKey mismatch/tampering is ALWAYS hard-blocked and NEVER accepted. */
    if (kind == KOVA_SSH_PROMPT_HOST_KEY_TAMPERING) {
        atomic_fetch_add_explicit(&srv->hard_blocked_count, 1u, memory_order_relaxed);
        *out_decision = KOVA_SSH_ASKPASS_DECISION_HARD_BLOCKED;
        *out_secret_len = 0;
        return;
    }

    if (!srv->cb) {
        *out_decision = KOVA_SSH_ASKPASS_DECISION_DENY;
        return;
    }

    size_t slen = 0;
    uint32_t dec = srv->cb(kind, prompt, prompt_len, out_secret, out_secret_cap, &slen, srv->user_data);
    if (dec == KOVA_SSH_ASKPASS_DECISION_ALLOW && slen <= out_secret_cap) {
        *out_decision = KOVA_SSH_ASKPASS_DECISION_ALLOW;
        *out_secret_len = slen;
    } else {
        kova_pal_secure_zero(out_secret, out_secret_cap);
        *out_decision = KOVA_SSH_ASKPASS_DECISION_DENY;
        *out_secret_len = 0;
    }
}

#if defined(_WIN32)
static DWORD WINAPI win32_askpass_server_main(LPVOID arg) {
    kova_pal_ssh_askpass_server_t* srv = (kova_pal_ssh_askpass_server_t*)arg;
    const DWORD kPipeMode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | 0x00000008u /* PIPE_REJECT_REMOTE_CLIENTS */;
    while (!atomic_load_explicit(&srv->stop_flag, memory_order_acquire)) {
        HANDLE hpipe = g_pipe_api.create_pipe(
            srv->endpoint_w,
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            kPipeMode,
            4,
            8192,
            8192,
            0,
            NULL);
        if (hpipe == INVALID_HANDLE_VALUE) {
            Sleep(5);
            continue;
        }

        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        HANDLE conn_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!conn_ev) {
            CloseHandle(hpipe);
            break;
        }
        ov.hEvent = conn_ev;
        BOOL connected = g_pipe_api.connect_pipe(hpipe, &ov);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE wait_handles[2] = {conn_ev, srv->stop_event};
                DWORD wr = WaitForMultipleObjects(2u, wait_handles, FALSE, INFINITE);
                if (wr == WAIT_OBJECT_0) {
                    DWORD dummy = 0;
                    connected = g_pipe_api.get_overlapped(hpipe, &ov, &dummy, FALSE);
                } else {
                    CancelIoEx(hpipe, &ov);
                    CloseHandle(conn_ev);
                    CloseHandle(hpipe);
                    break;
                }
            } else if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            }
        }
        CloseHandle(conn_ev);

        if (connected && !atomic_load_explicit(&srv->stop_flag, memory_order_acquire)) {
            kova_askpass_hdr_t req_hdr;
            if (win32_ov_read_all(hpipe, &req_hdr, sizeof(req_hdr), srv->stop_event) &&
                req_hdr.magic == KOVA_ASKPASS_MAGIC &&
                req_hdr.field_a <= KOVA_ASKPASS_MAX_TOKEN &&
                req_hdr.field_b <= KOVA_ASKPASS_MAX_PROMPT) {
                uint8_t tok_buf[KOVA_ASKPASS_MAX_TOKEN + 1];
                char prompt_buf[KOVA_ASKPASS_MAX_PROMPT + 1];
                char secret_buf[KOVA_ASKPASS_MAX_SECRET + 1];
                memset(tok_buf, 0, sizeof(tok_buf));
                memset(prompt_buf, 0, sizeof(prompt_buf));
                memset(secret_buf, 0, sizeof(secret_buf));

                bool ok_tok = (req_hdr.field_a == 0) ||
                              win32_ov_read_all(hpipe, tok_buf, req_hdr.field_a, srv->stop_event);
                bool ok_pr = ok_tok && ((req_hdr.field_b == 0) ||
                              win32_ov_read_all(hpipe, prompt_buf, req_hdr.field_b, srv->stop_event));
                if (ok_pr) {
                    prompt_buf[req_hdr.field_b] = '\0';
                    uint32_t dec = KOVA_SSH_ASKPASS_DECISION_DENY;
                    size_t slen = 0;
                    process_askpass_request(
                        srv, tok_buf, req_hdr.field_a, prompt_buf, req_hdr.field_b,
                        &dec, secret_buf, KOVA_ASKPASS_MAX_SECRET, &slen);
                    kova_askpass_hdr_t resp_hdr;
                    resp_hdr.magic = KOVA_ASKPASS_MAGIC;
                    resp_hdr.field_a = dec;
                    resp_hdr.field_b = (dec == KOVA_SSH_ASKPASS_DECISION_ALLOW) ? (uint32_t)slen : 0u;
                    if (win32_ov_write_all(hpipe, &resp_hdr, sizeof(resp_hdr), srv->stop_event)) {
                        if (resp_hdr.field_b > 0) {
                            (void)win32_ov_write_all(hpipe, secret_buf, resp_hdr.field_b, srv->stop_event);
                        }
                    }
                    kova_pal_secure_zero(secret_buf, sizeof(secret_buf));
                    kova_pal_secure_zero(tok_buf, sizeof(tok_buf));
                    atomic_fetch_add_explicit(&srv->secrets_zeroed_count, 1u, memory_order_release);
                    FlushFileBuffers(hpipe);
                } else {
                    kova_pal_secure_zero(secret_buf, sizeof(secret_buf));
                    kova_pal_secure_zero(tok_buf, sizeof(tok_buf));
                    atomic_fetch_add_explicit(&srv->secrets_zeroed_count, 1u, memory_order_release);
                }
            }
            g_pipe_api.disconnect_pipe(hpipe);
        }
        CloseHandle(hpipe);
    }
    return 0;
}
#else
static void* posix_askpass_server_main(void* arg) {
    kova_pal_ssh_askpass_server_t* srv = (kova_pal_ssh_askpass_server_t*)arg;
    while (!atomic_load_explicit(&srv->stop_flag, memory_order_acquire)) {
        struct pollfd pfd;
        pfd.fd = srv->listen_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 50);
        if (pr <= 0) continue;
        int cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd < 0) continue;

        kova_askpass_hdr_t req_hdr;
        if (posix_read_all(cfd, &req_hdr, sizeof(req_hdr)) &&
            req_hdr.magic == KOVA_ASKPASS_MAGIC &&
            req_hdr.field_a <= KOVA_ASKPASS_MAX_TOKEN &&
            req_hdr.field_b <= KOVA_ASKPASS_MAX_PROMPT) {
            uint8_t tok_buf[KOVA_ASKPASS_MAX_TOKEN + 1];
            char prompt_buf[KOVA_ASKPASS_MAX_PROMPT + 1];
            char secret_buf[KOVA_ASKPASS_MAX_SECRET + 1];
            memset(tok_buf, 0, sizeof(tok_buf));
            memset(prompt_buf, 0, sizeof(prompt_buf));
            memset(secret_buf, 0, sizeof(secret_buf));

            bool ok_tok = (req_hdr.field_a == 0) || posix_read_all(cfd, tok_buf, req_hdr.field_a);
            bool ok_pr = ok_tok && ((req_hdr.field_b == 0) || posix_read_all(cfd, prompt_buf, req_hdr.field_b));
            if (ok_pr) {
                prompt_buf[req_hdr.field_b] = '\0';
                uint32_t dec = KOVA_SSH_ASKPASS_DECISION_DENY;
                size_t slen = 0;
                process_askpass_request(
                    srv, tok_buf, req_hdr.field_a, prompt_buf, req_hdr.field_b,
                    &dec, secret_buf, KOVA_ASKPASS_MAX_SECRET, &slen);
                kova_askpass_hdr_t resp_hdr;
                resp_hdr.magic = KOVA_ASKPASS_MAGIC;
                resp_hdr.field_a = dec;
                resp_hdr.field_b = (dec == KOVA_SSH_ASKPASS_DECISION_ALLOW) ? (uint32_t)slen : 0u;
                if (posix_write_all(cfd, &resp_hdr, sizeof(resp_hdr))) {
                    if (resp_hdr.field_b > 0) {
                        (void)posix_write_all(cfd, secret_buf, resp_hdr.field_b);
                    }
                }
            }
            kova_pal_secure_zero(secret_buf, sizeof(secret_buf));
            kova_pal_secure_zero(tok_buf, sizeof(tok_buf));
            atomic_fetch_add_explicit(&srv->secrets_zeroed_count, 1u, memory_order_release);
        }
        close(cfd);
    }
    return NULL;
}
#endif

kova_pal_ssh_askpass_server_t* kova_pal_ssh_askpass_server_create(
    kova_pal_ssh_askpass_cb_t cb,
    void* user_data) {
#if defined(_WIN32)
    InitOnceExecuteOnce(&g_pipe_api_once, init_pipe_api_once, NULL, NULL);
    if (!g_pipe_api.ready) return NULL;
#endif
    kova_pal_ssh_askpass_server_t* srv =
        (kova_pal_ssh_askpass_server_t*)calloc(1, sizeof(kova_pal_ssh_askpass_server_t));
    if (!srv) return NULL;
    srv->cb = cb;
    srv->user_data = user_data;
    atomic_store_explicit(&srv->stop_flag, false, memory_order_relaxed);
    generate_random_hex_token(srv->token, 24u);
    srv->token_len = strlen(srv->token);

    uint32_t seq = atomic_fetch_add_explicit(&g_askpass_seq, 1u, memory_order_relaxed);
    char nonce[17];
    generate_random_hex_token(nonce, 8u);

#if defined(_WIN32)
    snprintf(
        srv->endpoint, sizeof(srv->endpoint),
        "\\\\.\\pipe\\kova-ssh-askpass-%lu-%u-%s",
        (unsigned long)GetCurrentProcessId(), seq, nonce);
    MultiByteToWideChar(CP_UTF8, 0, srv->endpoint, -1, srv->endpoint_w, 256);
    srv->stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!srv->stop_event) {
        kova_pal_secure_zero(srv->token, sizeof(srv->token));
        free(srv);
        return NULL;
    }
    srv->thread_handle = CreateThread(NULL, 0, win32_askpass_server_main, srv, 0, NULL);
    if (!srv->thread_handle) {
        CloseHandle(srv->stop_event);
        kova_pal_secure_zero(srv->token, sizeof(srv->token));
        free(srv);
        return NULL;
    }
    /* Brief yield so the initial CreateNamedPipeW instance is listening immediately. */
    Sleep(5);
#else
    const char* tmp = getenv("TMPDIR");
    if (!tmp || !tmp[0]) tmp = "/tmp";
    snprintf(
        srv->endpoint, sizeof(srv->endpoint),
        "%s/kova-ssh-ap-%ld-%u-%s.sock",
        tmp, (long)getpid(), seq, nonce);
    unlink(srv->endpoint);
    srv->listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv->listen_fd < 0) {
        kova_pal_secure_zero(srv->token, sizeof(srv->token));
        free(srv);
        return NULL;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(srv->endpoint) >= sizeof(addr.sun_path)) {
        close(srv->listen_fd);
        kova_pal_secure_zero(srv->token, sizeof(srv->token));
        free(srv);
        return NULL;
    }
    strcpy(addr.sun_path, srv->endpoint);
    if (bind(srv->listen_fd, (struct sockaddr*)&addr, sizeof(addr)) != 0 ||
        chmod(srv->endpoint, 0600) != 0 ||
        listen(srv->listen_fd, 8) != 0) {
        close(srv->listen_fd);
        unlink(srv->endpoint);
        kova_pal_secure_zero(srv->token, sizeof(srv->token));
        free(srv);
        return NULL;
    }
    if (pthread_create(&srv->thread_id, NULL, posix_askpass_server_main, srv) != 0) {
        close(srv->listen_fd);
        unlink(srv->endpoint);
        kova_pal_secure_zero(srv->token, sizeof(srv->token));
        free(srv);
        return NULL;
    }
    srv->thread_started = true;
#endif
    return srv;
}

void kova_pal_ssh_askpass_server_destroy(kova_pal_ssh_askpass_server_t* srv) {
    if (!srv) return;
    atomic_store_explicit(&srv->stop_flag, true, memory_order_release);
#if defined(_WIN32)
    if (srv->stop_event) SetEvent(srv->stop_event);
    if (srv->thread_handle) {
        WaitForSingleObject(srv->thread_handle, 3000);
        CloseHandle(srv->thread_handle);
        srv->thread_handle = NULL;
    }
    if (srv->stop_event) {
        CloseHandle(srv->stop_event);
        srv->stop_event = NULL;
    }
#else
    if (srv->thread_started) {
        pthread_join(srv->thread_id, NULL);
        srv->thread_started = false;
    }
    if (srv->listen_fd >= 0) {
        close(srv->listen_fd);
        srv->listen_fd = -1;
    }
    if (srv->endpoint[0]) unlink(srv->endpoint);
#endif
    kova_pal_secure_zero(srv->token, sizeof(srv->token));
    free(srv);
}

const char* kova_pal_ssh_askpass_server_endpoint(const kova_pal_ssh_askpass_server_t* srv) {
    return srv ? srv->endpoint : "";
}

const char* kova_pal_ssh_askpass_server_token(const kova_pal_ssh_askpass_server_t* srv) {
    return srv ? srv->token : "";
}

uint32_t kova_pal_ssh_askpass_server_handled_count(const kova_pal_ssh_askpass_server_t* srv) {
    return srv ? atomic_load_explicit(&srv->handled_count, memory_order_acquire) : 0u;
}

uint32_t kova_pal_ssh_askpass_server_hard_blocked_count(const kova_pal_ssh_askpass_server_t* srv) {
    return srv ? atomic_load_explicit(&srv->hard_blocked_count, memory_order_acquire) : 0u;
}

uint32_t kova_pal_ssh_askpass_server_secrets_zeroed_count(const kova_pal_ssh_askpass_server_t* srv) {
    return srv ? atomic_load_explicit(&srv->secrets_zeroed_count, memory_order_acquire) : 0u;
}

uint32_t kova_pal_ssh_askpass_server_rejected_token_count(const kova_pal_ssh_askpass_server_t* srv) {
    return srv ? atomic_load_explicit(&srv->rejected_token_count, memory_order_acquire) : 0u;
}

int32_t kova_pal_ssh_askpass_client_exchange(
    const char* endpoint,
    const char* token,
    const char* prompt_utf8,
    size_t prompt_len,
    char* out_secret_buf,
    size_t out_secret_cap,
    size_t* out_secret_len) {
    if (out_secret_len) *out_secret_len = 0;
    if (out_secret_buf && out_secret_cap > 0) out_secret_buf[0] = '\0';
    if (!endpoint || !endpoint[0] || !token) return -1;
    size_t tok_len = strlen(token);
    if (tok_len > KOVA_ASKPASS_MAX_TOKEN || prompt_len > KOVA_ASKPASS_MAX_PROMPT) return -1;
    if (prompt_len > 0 && !prompt_utf8) return -1;

#if defined(_WIN32)
    InitOnceExecuteOnce(&g_pipe_api_once, init_pipe_api_once, NULL, NULL);
    if (!g_pipe_api.ready) return -1;
    wchar_t* ep_w = ssh_utf8_to_wide(endpoint);
    if (!ep_w) return -1;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 20; ++attempt) {
        h = CreateFileW(ep_w, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) break;
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            g_pipe_api.wait_pipe(ep_w, 250);
        } else {
            Sleep(10);
        }
    }
    free(ep_w);
    if (h == INVALID_HANDLE_VALUE) return -1;

    kova_askpass_hdr_t req_hdr;
    req_hdr.magic = KOVA_ASKPASS_MAGIC;
    req_hdr.field_a = (uint32_t)tok_len;
    req_hdr.field_b = (uint32_t)prompt_len;
    DWORD io = 0;
    bool ok = WriteFile(h, &req_hdr, (DWORD)sizeof(req_hdr), &io, NULL) && io == sizeof(req_hdr);
    if (ok && tok_len > 0) {
        ok = WriteFile(h, token, (DWORD)tok_len, &io, NULL) && io == (DWORD)tok_len;
    }
    if (ok && prompt_len > 0) {
        ok = WriteFile(h, prompt_utf8, (DWORD)prompt_len, &io, NULL) && io == (DWORD)prompt_len;
    }
    kova_askpass_hdr_t resp_hdr;
    memset(&resp_hdr, 0, sizeof(resp_hdr));
    if (ok) {
        size_t off = 0;
        while (off < sizeof(resp_hdr)) {
            DWORD got = 0;
            if (!ReadFile(h, ((uint8_t*)&resp_hdr) + off, (DWORD)(sizeof(resp_hdr) - off), &got, NULL) || got == 0) {
                ok = false;
                break;
            }
            off += (size_t)got;
        }
    }
    if (!ok || resp_hdr.magic != KOVA_ASKPASS_MAGIC) {
        CloseHandle(h);
        return -1;
    }
    if (resp_hdr.field_a == KOVA_ASKPASS_DECISION_AUTH_ERR) {
        CloseHandle(h);
        return -2;
    }
    if (resp_hdr.field_a == KOVA_SSH_ASKPASS_DECISION_ALLOW && resp_hdr.field_b > 0) {
        if (resp_hdr.field_b > KOVA_ASKPASS_MAX_SECRET || !out_secret_buf || resp_hdr.field_b >= out_secret_cap) {
            CloseHandle(h);
            return -1;
        }
        size_t off = 0;
        while (off < resp_hdr.field_b) {
            DWORD got = 0;
            if (!ReadFile(h, out_secret_buf + off, (DWORD)(resp_hdr.field_b - off), &got, NULL) || got == 0) {
                kova_pal_secure_zero(out_secret_buf, out_secret_cap);
                CloseHandle(h);
                return -1;
            }
            off += (size_t)got;
        }
        out_secret_buf[resp_hdr.field_b] = '\0';
        if (out_secret_len) *out_secret_len = resp_hdr.field_b;
    }
    CloseHandle(h);
    return (int32_t)resp_hdr.field_a;
#else
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(endpoint) >= sizeof(addr.sun_path)) {
        close(fd);
        return -1;
    }
    strcpy(addr.sun_path, endpoint);
    if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    kova_askpass_hdr_t req_hdr;
    req_hdr.magic = KOVA_ASKPASS_MAGIC;
    req_hdr.field_a = (uint32_t)tok_len;
    req_hdr.field_b = (uint32_t)prompt_len;
    bool ok = posix_write_all(fd, &req_hdr, sizeof(req_hdr));
    if (ok && tok_len > 0) ok = posix_write_all(fd, token, tok_len);
    if (ok && prompt_len > 0) ok = posix_write_all(fd, prompt_utf8, prompt_len);
    kova_askpass_hdr_t resp_hdr;
    memset(&resp_hdr, 0, sizeof(resp_hdr));
    if (ok) ok = posix_read_all(fd, &resp_hdr, sizeof(resp_hdr));
    if (!ok || resp_hdr.magic != KOVA_ASKPASS_MAGIC) {
        close(fd);
        return -1;
    }
    if (resp_hdr.field_a == KOVA_ASKPASS_DECISION_AUTH_ERR) {
        close(fd);
        return -2;
    }
    if (resp_hdr.field_a == KOVA_SSH_ASKPASS_DECISION_ALLOW && resp_hdr.field_b > 0) {
        if (resp_hdr.field_b > KOVA_ASKPASS_MAX_SECRET || !out_secret_buf || resp_hdr.field_b >= out_secret_cap) {
            close(fd);
            return -1;
        }
        if (!posix_read_all(fd, out_secret_buf, resp_hdr.field_b)) {
            kova_pal_secure_zero(out_secret_buf, out_secret_cap);
            close(fd);
            return -1;
        }
        out_secret_buf[resp_hdr.field_b] = '\0';
        if (out_secret_len) *out_secret_len = resp_hdr.field_b;
    }
    close(fd);
    return (int32_t)resp_hdr.field_a;
#endif
}

/* ============================================================================
 * Real System OpenSSH Binary Probe (`ssh -V`)
 * ============================================================================ */

bool kova_pal_ssh_probe_version(const char* ssh_bin_or_null, char* out_buf, size_t buf_cap) {
    if (out_buf && buf_cap > 0) out_buf[0] = '\0';
    const char* bin = (ssh_bin_or_null && ssh_bin_or_null[0]) ? ssh_bin_or_null : "ssh";
#if defined(_WIN32)
    HANDLE rpipe = NULL, wpipe = NULL;
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&rpipe, &wpipe, &sa, 4096)) return false;
    SetHandleInformation(rpipe, HANDLE_FLAG_INHERIT, 0);

    wchar_t* bin_w = ssh_utf8_to_wide(bin);
    if (!bin_w) {
        CloseHandle(rpipe);
        CloseHandle(wpipe);
        return false;
    }
    wchar_t cmd_w[600];
    memset(cmd_w, 0, sizeof(cmd_w));
    /* Build quoted "<bin>" -V without invoking cmd.exe */
    size_t blen = wcslen(bin_w);
    if (blen > 520) {
        free(bin_w);
        CloseHandle(rpipe);
        CloseHandle(wpipe);
        return false;
    }
    cmd_w[0] = L'"';
    memcpy(cmd_w + 1, bin_w, blen * sizeof(wchar_t));
    cmd_w[1 + blen] = L'"';
    cmd_w[2 + blen] = L' ';
    cmd_w[3 + blen] = L'-';
    cmd_w[4 + blen] = L'V';
    cmd_w[5 + blen] = L'\0';
    free(bin_w);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wpipe;
    si.hStdError = wpipe;
    si.hStdInput = NULL;

    BOOL ok = CreateProcessW(NULL, cmd_w, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wpipe);
    if (!ok) {
        CloseHandle(rpipe);
        return false;
    }
    char raw[512];
    size_t total = 0;
    for (;;) {
        DWORD got = 0;
        if (total + 1 >= sizeof(raw)) break;
        if (!ReadFile(rpipe, raw + total, (DWORD)(sizeof(raw) - 1 - total), &got, NULL) || got == 0) break;
        total += (size_t)got;
    }
    raw[total] = '\0';
    CloseHandle(rpipe);
    if (WaitForSingleObject(pi.hProcess, 3000) == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 500);
    }
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    while (total > 0 && (raw[total - 1] == '\r' || raw[total - 1] == '\n')) {
        raw[--total] = '\0';
    }
    if (out_buf && buf_cap > 0) {
        size_t cp = total < (buf_cap - 1) ? total : (buf_cap - 1);
        memcpy(out_buf, raw, cp);
        out_buf[cp] = '\0';
    }
    return exit_code == 0 && total > 0;
#else
    int fds[2];
    if (pipe(fds) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return false;
    }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        if (fds[1] > STDERR_FILENO) close(fds[1]);
        char* const argv[3] = {(char*)(uintptr_t)bin, (char*)"-V", NULL};
        execvp(bin, argv);
        _exit(127);
    }
    close(fds[1]);
    char raw[512];
    size_t total = 0;
    while (total + 1 < sizeof(raw)) {
        ssize_t r = read(fds[0], raw + total, sizeof(raw) - 1 - total);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        total += (size_t)r;
    }
    raw[total] = '\0';
    close(fds[0]);
    int status = 0;
    (void)waitpid(pid, &status, 0);
    while (total > 0 && (raw[total - 1] == '\r' || raw[total - 1] == '\n')) {
        raw[--total] = '\0';
    }
    if (out_buf && buf_cap > 0) {
        size_t cp = total < (buf_cap - 1) ? total : (buf_cap - 1);
        memcpy(out_buf, raw, cp);
        out_buf[cp] = '\0';
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 && total > 0;
#endif
}

/* ============================================================================
 * Scoped Env-Injected PTY Subprocess Spawn for Interactive SSH_ASKPASS
 * ============================================================================ */

#if defined(_WIN32)
static INIT_ONCE g_env_lock_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_env_lock;
static BOOL CALLBACK init_env_lock_once(PINIT_ONCE o, PVOID p, PVOID* c) {
    (void)o;
    (void)p;
    (void)c;
    InitializeCriticalSection(&g_env_lock);
    return TRUE;
}

typedef struct {
    const wchar_t* name;
    bool had_old;
    wchar_t old_val[1024];
} win32_saved_env_t;

static void win32_save_and_set_env(win32_saved_env_t* slot, const wchar_t* name, const char* utf8_val) {
    slot->name = name;
    slot->had_old = false;
    slot->old_val[0] = L'\0';
    DWORD n = GetEnvironmentVariableW(name, slot->old_val, 1024);
    if (n > 0 && n < 1024) {
        slot->had_old = true;
    }
    if (utf8_val && utf8_val[0]) {
        wchar_t* wv = ssh_utf8_to_wide(utf8_val);
        if (wv) {
            SetEnvironmentVariableW(name, wv);
            kova_pal_secure_zero(wv, (wcslen(wv) + 1) * sizeof(wchar_t));
            free(wv);
        }
    } else {
        SetEnvironmentVariableW(name, NULL);
    }
}

static void win32_restore_env(win32_saved_env_t* slot) {
    if (slot->had_old) {
        SetEnvironmentVariableW(slot->name, slot->old_val);
    } else {
        SetEnvironmentVariableW(slot->name, NULL);
    }
    kova_pal_secure_zero(slot->old_val, sizeof(slot->old_val));
}
#else
static pthread_mutex_t g_env_lock = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    const char* name;
    bool had_old;
    char old_val[1024];
} posix_saved_env_t;

static void posix_save_and_set_env(posix_saved_env_t* slot, const char* name, const char* val) {
    slot->name = name;
    slot->had_old = false;
    slot->old_val[0] = '\0';
    const char* cur = getenv(name);
    if (cur) {
        slot->had_old = true;
        snprintf(slot->old_val, sizeof(slot->old_val), "%s", cur);
    }
    if (val && val[0]) {
        setenv(name, val, 1);
    } else {
        unsetenv(name);
    }
}

static void posix_restore_env(posix_saved_env_t* slot) {
    if (slot->had_old) {
        setenv(slot->name, slot->old_val, 1);
    } else {
        unsetenv(slot->name);
    }
    kova_pal_secure_zero(slot->old_val, sizeof(slot->old_val));
}
#endif

kova_pal_pty_t* kova_pal_ssh_pty_spawn(
    const char* prog,
    const char* const* argv,
    uint16_t cols,
    uint16_t rows,
    const char* askpass_bin,
    const char* askpass_endpoint,
    const char* askpass_token) {
    if (!prog || cols == 0 || rows == 0) return NULL;
    bool inject_askpass = askpass_bin && askpass_bin[0] && askpass_endpoint && askpass_endpoint[0];
#if defined(_WIN32)
    InitOnceExecuteOnce(&g_env_lock_once, init_env_lock_once, NULL, NULL);
    EnterCriticalSection(&g_env_lock);
    win32_saved_env_t saved[5];
    memset(saved, 0, sizeof(saved));
    if (inject_askpass) {
        win32_save_and_set_env(&saved[0], L"SSH_ASKPASS", askpass_bin);
        win32_save_and_set_env(&saved[1], L"SSH_ASKPASS_REQUIRE", "force");
        win32_save_and_set_env(&saved[2], L"DISPLAY", "kova-askpass:0");
        win32_save_and_set_env(&saved[3], L"KOVA_SSH_ASKPASS_ENDPOINT", askpass_endpoint);
        win32_save_and_set_env(&saved[4], L"KOVA_SSH_ASKPASS_TOKEN", askpass_token ? askpass_token : "");
    }
    kova_pal_pty_t* pty = kova_pal_pty_spawn(prog, argv, cols, rows);
    if (inject_askpass) {
        for (int i = 4; i >= 0; --i) win32_restore_env(&saved[i]);
    }
    LeaveCriticalSection(&g_env_lock);
    return pty;
#else
    pthread_mutex_lock(&g_env_lock);
    posix_saved_env_t saved[5];
    memset(saved, 0, sizeof(saved));
    if (inject_askpass) {
        posix_save_and_set_env(&saved[0], "SSH_ASKPASS", askpass_bin);
        posix_save_and_set_env(&saved[1], "SSH_ASKPASS_REQUIRE", "force");
        posix_save_and_set_env(&saved[2], "DISPLAY", "kova-askpass:0");
        posix_save_and_set_env(&saved[3], "KOVA_SSH_ASKPASS_ENDPOINT", askpass_endpoint);
        posix_save_and_set_env(&saved[4], "KOVA_SSH_ASKPASS_TOKEN", askpass_token ? askpass_token : "");
    }
    kova_pal_pty_t* pty = kova_pal_pty_spawn(prog, argv, cols, rows);
    if (inject_askpass) {
        for (int i = 4; i >= 0; --i) posix_restore_env(&saved[i]);
    }
    pthread_mutex_unlock(&g_env_lock);
    return pty;
#endif
}

/* ============================================================================
 * Read-Only `~/.ssh/config` Safe File Reader with Cycle-Safe `Include` Expansion
 * ============================================================================ */

typedef struct {
    char* data;
    size_t len;
    size_t cap;
    char visited[KOVA_SSH_CFG_MAX_VISITED][512];
    size_t visited_count;
} ssh_cfg_expand_ctx_t;

static void cfg_ctx_append(ssh_cfg_expand_ctx_t* ctx, const char* bytes, size_t n) {
    if (!ctx || !bytes || n == 0) return;
    if (ctx->len >= KOVA_SSH_CFG_MAX_BYTES) return;
    if (ctx->len + n > KOVA_SSH_CFG_MAX_BYTES) n = KOVA_SSH_CFG_MAX_BYTES - ctx->len;
    if (ctx->len + n + 1 > ctx->cap) {
        size_t ncap = ctx->cap == 0 ? 4096 : ctx->cap * 2;
        while (ncap < ctx->len + n + 1) ncap *= 2;
        if (ncap > KOVA_SSH_CFG_MAX_BYTES + 1) ncap = KOVA_SSH_CFG_MAX_BYTES + 1;
        char* nb = (char*)realloc(ctx->data, ncap);
        if (!nb) return;
        ctx->data = nb;
        ctx->cap = ncap;
    }
    memcpy(ctx->data + ctx->len, bytes, n);
    ctx->len += n;
    ctx->data[ctx->len] = '\0';
}

static bool cfg_canonicalize_path(const char* in_path, char* out_canon, size_t cap) {
    if (!in_path || !in_path[0] || cap < 2) return false;
#if defined(_WIN32)
    wchar_t* wp = ssh_utf8_to_wide(in_path);
    if (!wp) return false;
    wchar_t full_w[512];
    DWORD n = GetFullPathNameW(wp, 512, full_w, NULL);
    free(wp);
    if (n == 0 || n >= 512) return false;
    int need = WideCharToMultiByte(CP_UTF8, 0, full_w, -1, out_canon, (int)cap, NULL, NULL);
    if (need <= 0) return false;
    /* Normalize case on Windows for cycle detection. */
    for (size_t i = 0; out_canon[i]; ++i) {
        if (out_canon[i] >= 'A' && out_canon[i] <= 'Z') out_canon[i] = (char)(out_canon[i] + 32);
        if (out_canon[i] == '/') out_canon[i] = '\\';
    }
    return true;
#else
    char resolved[PATH_MAX];
    if (realpath(in_path, resolved)) {
        snprintf(out_canon, cap, "%s", resolved);
        return true;
    }
    snprintf(out_canon, cap, "%s", in_path);
    return true;
#endif
}

static bool cfg_mark_visited(ssh_cfg_expand_ctx_t* ctx, const char* path) {
    char canon[512];
    if (!cfg_canonicalize_path(path, canon, sizeof(canon))) return false;
    for (size_t i = 0; i < ctx->visited_count; ++i) {
        if (strcmp(ctx->visited[i], canon) == 0) return false;
    }
    if (ctx->visited_count >= KOVA_SSH_CFG_MAX_VISITED) return false;
    snprintf(ctx->visited[ctx->visited_count], sizeof(ctx->visited[0]), "%s", canon);
    ctx->visited_count += 1;
    return true;
}

static void cfg_get_home(char* out, size_t cap) {
    out[0] = '\0';
#if defined(_WIN32)
    const char* h = getenv("USERPROFILE");
    if (!h || !h[0]) h = getenv("HOME");
#else
    const char* h = getenv("HOME");
#endif
    if (h && h[0]) snprintf(out, cap, "%s", h);
}

static void cfg_dirname(const char* path, char* out_dir, size_t cap) {
    size_t len = strlen(path);
    size_t last_sep = 0;
    bool found = false;
    for (size_t i = 0; i < len; ++i) {
        if (path[i] == '/' || path[i] == '\\') {
            last_sep = i;
            found = true;
        }
    }
    if (!found) {
        snprintf(out_dir, cap, ".");
        return;
    }
    size_t cp = last_sep < (cap - 1) ? last_sep : (cap - 1);
    memcpy(out_dir, path, cp);
    out_dir[cp] = '\0';
}

static bool cfg_is_abs_path(const char* p) {
    if (!p || !p[0]) return false;
    if (p[0] == '/' || p[0] == '\\') return true;
    if (isalpha((unsigned char)p[0]) && p[1] == ':') return true;
    return false;
}

static int cmp_cstr_ptr(const void* a, const void* b) {
    const char* const* sa = (const char* const*)a;
    const char* const* sb = (const char* const*)b;
    return strcmp(*sa, *sb);
}

static void cfg_expand_file_rec(ssh_cfg_expand_ctx_t* ctx, const char* file_path, int depth);

static void cfg_expand_include_pattern(
    ssh_cfg_expand_ctx_t* ctx,
    const char* base_dir,
    const char* pattern,
    int depth) {
    if (!pattern || !pattern[0] || depth >= KOVA_SSH_CFG_MAX_DEPTH) return;
    char full_pat[512];
    if (pattern[0] == '~' && (pattern[1] == '/' || pattern[1] == '\\')) {
        char home[256];
        cfg_get_home(home, sizeof(home));
        if (!home[0]) return;
        snprintf(full_pat, sizeof(full_pat), "%s/%s", home, pattern + 2);
    } else if (cfg_is_abs_path(pattern)) {
        snprintf(full_pat, sizeof(full_pat), "%s", pattern);
    } else {
        snprintf(full_pat, sizeof(full_pat), "%s/%s", base_dir, pattern);
    }

    bool has_glob = (strchr(full_pat, '*') != NULL) || (strchr(full_pat, '?') != NULL);
    if (!has_glob) {
        cfg_expand_file_rec(ctx, full_pat, depth + 1);
        return;
    }

    char dir_part[512];
    cfg_dirname(full_pat, dir_part, sizeof(dir_part));
    const char* base_pat = full_pat;
    for (const char* p = full_pat; *p; ++p) {
        if (*p == '/' || *p == '\\') base_pat = p + 1;
    }

    char* matches[64];
    size_t match_count = 0;

#if defined(_WIN32)
    wchar_t* pat_w = ssh_utf8_to_wide(full_pat);
    if (!pat_w) return;
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pat_w, &fd);
    free(pat_w);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            char name_u8[260];
            if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name_u8, (int)sizeof(name_u8), NULL, NULL) > 0) {
                char joined[512];
                snprintf(joined, sizeof(joined), "%s\\%s", dir_part, name_u8);
                if (match_count < 64) {
                    size_t jl = strlen(joined) + 1;
                    char* dup = (char*)malloc(jl);
                    if (dup) {
                        memcpy(dup, joined, jl);
                        matches[match_count++] = dup;
                    }
                }
            }
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
    (void)base_pat;
#else
    DIR* d = opendir(dir_part);
    if (d) {
        struct dirent* ent;
        while ((ent = readdir(d)) != NULL) {
            if (ent->d_name[0] == '.') continue;
            if (fnmatch(base_pat, ent->d_name, 0) == 0) {
                char joined[512];
                snprintf(joined, sizeof(joined), "%s/%s", dir_part, ent->d_name);
                if (match_count < 64) {
                    size_t jl = strlen(joined) + 1;
                    char* dup = (char*)malloc(jl);
                    if (dup) {
                        memcpy(dup, joined, jl);
                        matches[match_count++] = dup;
                    }
                }
            }
        }
        closedir(d);
    }
#endif

    if (match_count > 1) {
        qsort(matches, match_count, sizeof(char*), cmp_cstr_ptr);
    }
    for (size_t i = 0; i < match_count; ++i) {
        cfg_expand_file_rec(ctx, matches[i], depth + 1);
        free(matches[i]);
    }
}

static bool line_is_include_directive(const char* line, const char** out_args) {
    const char* p = line;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p == '#' || *p == '\0' || *p == '\r' || *p == '\n') return false;
    const char* kw = "include";
    for (int i = 0; i < 7; ++i) {
        unsigned char c = (unsigned char)p[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        if (c != (unsigned char)kw[i]) return false;
    }
    p += 7;
    if (*p != ' ' && *p != '\t' && *p != '=') return false;
    while (*p == ' ' || *p == '\t' || *p == '=') ++p;
    *out_args = p;
    return true;
}

static void cfg_expand_file_rec(ssh_cfg_expand_ctx_t* ctx, const char* file_path, int depth) {
    if (!ctx || !file_path || !file_path[0] || depth > KOVA_SSH_CFG_MAX_DEPTH) return;
    if (!cfg_mark_visited(ctx, file_path)) return;

    FILE* fp = fopen(file_path, "rb");
    if (!fp) return;

    char base_dir[512];
    cfg_dirname(file_path, base_dir, sizeof(base_dir));

    char line[2048];
    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        const char* inc_args = NULL;
        if (line_is_include_directive(line, &inc_args)) {
            const char* p = inc_args;
            while (*p && *p != '\r' && *p != '\n' && *p != '#') {
                while (*p == ' ' || *p == '\t') ++p;
                if (!*p || *p == '\r' || *p == '\n' || *p == '#') break;
                char tok[256];
                size_t tlen = 0;
                if (*p == '"' || *p == '\'') {
                    char q = *p++;
                    while (*p && *p != q && *p != '\r' && *p != '\n') {
                        if (tlen + 1 < sizeof(tok)) tok[tlen++] = *p;
                        ++p;
                    }
                    if (*p == q) ++p;
                } else {
                    while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '#') {
                        if (tlen + 1 < sizeof(tok)) tok[tlen++] = *p;
                        ++p;
                    }
                }
                tok[tlen] = '\0';
                if (tlen > 0) {
                    cfg_expand_include_pattern(ctx, base_dir, tok, depth);
                }
            }
            continue;
        }
        size_t llen = strlen(line);
        cfg_ctx_append(ctx, line, llen);
        if (llen > 0 && line[llen - 1] != '\n') {
            cfg_ctx_append(ctx, "\n", 1);
        }
    }
    fclose(fp);
}

int64_t kova_pal_read_ssh_config_expanded(
    const char* config_path_or_null,
    char* out_buf,
    size_t buf_cap) {
    char default_path[512];
    const char* target = config_path_or_null;
    if (!target || !target[0]) {
        char home[256];
        cfg_get_home(home, sizeof(home));
        if (!home[0]) return -1;
#if defined(_WIN32)
        snprintf(default_path, sizeof(default_path), "%s\\.ssh\\config", home);
#else
        snprintf(default_path, sizeof(default_path), "%s/.ssh/config", home);
#endif
        target = default_path;
    }

    FILE* probe = fopen(target, "rb");
    if (!probe) return -1;
    fclose(probe);

    ssh_cfg_expand_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    cfg_expand_file_rec(&ctx, target, 0);

    int64_t total = (int64_t)ctx.len;
    if (out_buf && buf_cap > 0) {
        size_t cp = ctx.len < (buf_cap - 1) ? ctx.len : (buf_cap - 1);
        if (cp > 0 && ctx.data) memcpy(out_buf, ctx.data, cp);
        out_buf[cp] = '\0';
    }
    free(ctx.data);
    return total;
}
