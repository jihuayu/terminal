#if defined(_WIN32) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#if !defined(_WIN32)
#define _GNU_SOURCE 1
#define _DARWIN_C_SOURCE 1
#define _XOPEN_SOURCE 700
#endif
#include "kova/pal/kova_mux_ipc_pal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

size_t kova_pal_mux_getenv(const char* name, char* out_buf, size_t buf_cap) {
    const char* v = name ? getenv(name) : NULL;
    if (!v || !v[0]) { if (out_buf && buf_cap) out_buf[0] = '\0'; return 0; }
    size_t n = strlen(v), cp = (buf_cap && n >= buf_cap) ? (buf_cap - 1) : n;
    if (out_buf && buf_cap) { memcpy(out_buf, v, cp); out_buf[cp] = '\0'; }
    return n;
}
int64_t kova_pal_mux_read_secret_file(const char* path, uint8_t* out_buf, size_t buf_cap) {
    FILE* f = (path && out_buf && buf_cap) ? fopen(path, "rb") : NULL;
    if (!f) return -1;
    size_t got = fread(out_buf, 1, buf_cap, f); fclose(f); return (int64_t)got;
}
void kova_pal_mux_unlink_file(const char* path) { if (path && path[0]) (void)remove(path); }

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <fcntl.h>
#include <io.h>
typedef BOOL(WINAPI* pfn_OpenTok)(HANDLE, DWORD, PHANDLE);
typedef BOOL(WINAPI* pfn_GetTok)(HANDLE, TOKEN_INFORMATION_CLASS, LPVOID, DWORD, PDWORD);
typedef PUCHAR(WINAPI* pfn_SidCnt)(PSID); typedef PDWORD(WINAPI* pfn_SidSub)(PSID, DWORD);
typedef BOOL(WINAPI* pfn_ValidSid)(PSID); typedef BOOL(WINAPI* pfn_InitSd)(PSECURITY_DESCRIPTOR, DWORD);
typedef DWORD(WINAPI* pfn_SetAcl)(ULONG, PEXPLICIT_ACCESS_W, PACL, PACL*);
typedef BOOL(WINAPI* pfn_SetDacl)(PSECURITY_DESCRIPTOR, BOOL, PACL, BOOL);
typedef LONG(WINAPI* pfn_Rng)(void*, unsigned char*, unsigned long, unsigned long);
static INIT_ONCE g_sec_once = INIT_ONCE_STATIC_INIT;
static struct {
    pfn_OpenTok open_tok; pfn_GetTok get_tok; pfn_SidCnt sid_cnt; pfn_SidSub sid_sub;
    pfn_ValidSid valid_sid; pfn_InitSd init_sd; pfn_SetAcl set_acl; pfn_SetDacl set_dacl; pfn_Rng rng; bool ready;
} g_sec;
#define MUX_GPA(m, t, n) ((t)(void*)GetProcAddress((m), (n)))
static BOOL CALLBACK load_sec_once(PINIT_ONCE o, PVOID p, PVOID* c) {
    (void)o; (void)p; (void)c;
    HMODULE adv = LoadLibraryExW(L"advapi32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (adv) {
        g_sec.open_tok = MUX_GPA(adv, pfn_OpenTok, "OpenProcessToken"); g_sec.get_tok = MUX_GPA(adv, pfn_GetTok, "GetTokenInformation");
        g_sec.sid_cnt = MUX_GPA(adv, pfn_SidCnt, "GetSidSubAuthorityCount"); g_sec.sid_sub = MUX_GPA(adv, pfn_SidSub, "GetSidSubAuthority");
        g_sec.valid_sid = MUX_GPA(adv, pfn_ValidSid, "IsValidSid"); g_sec.init_sd = MUX_GPA(adv, pfn_InitSd, "InitializeSecurityDescriptor");
        g_sec.set_acl = MUX_GPA(adv, pfn_SetAcl, "SetEntriesInAclW"); g_sec.set_dacl = MUX_GPA(adv, pfn_SetDacl, "SetSecurityDescriptorDacl");
        g_sec.ready = g_sec.open_tok && g_sec.get_tok && g_sec.sid_cnt && g_sec.sid_sub && g_sec.valid_sid && g_sec.init_sd && g_sec.set_acl && g_sec.set_dacl;
    }
    HMODULE bc = LoadLibraryExW(L"bcrypt.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (bc) g_sec.rng = MUX_GPA(bc, pfn_Rng, "BCryptGenRandom");
    return TRUE;
}
static wchar_t* to_wide(const char* s) {
    int n = s ? MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0) : 0;
    wchar_t* w = (n > 0) ? (wchar_t*)calloc((size_t)n, sizeof(wchar_t)) : NULL;
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}
uint32_t kova_pal_mux_current_uid(void) {
    InitOnceExecuteOnce(&g_sec_once, load_sec_once, NULL, NULL);
    HANDLE tok = NULL;
    if (!g_sec.ready || !g_sec.open_tok(GetCurrentProcess(), TOKEN_QUERY, &tok)) return 1000u;
    DWORD need = 0, rid = 1000u; g_sec.get_tok(tok, TokenUser, NULL, 0, &need);
    uint8_t* buf = need ? (uint8_t*)calloc(need, 1) : NULL;
    if (buf && g_sec.get_tok(tok, TokenUser, buf, need, &need)) {
        const TOKEN_USER* tu = (const TOKEN_USER*)buf;
        const UCHAR* cnt = g_sec.valid_sid(tu->User.Sid) ? g_sec.sid_cnt(tu->User.Sid) : NULL;
        if (cnt && *cnt > 0) rid = *g_sec.sid_sub(tu->User.Sid, (DWORD)(*cnt - 1));
    }
    free(buf); CloseHandle(tok); return (uint32_t)rid;
}
uint32_t kova_pal_mux_current_pid(void) { return (uint32_t)GetCurrentProcessId(); }
uint64_t kova_pal_mux_monotonic_ms(void) { return (uint64_t)GetTickCount64(); }
void kova_pal_mux_sleep_ms(uint32_t ms) { Sleep(ms); }
bool kova_pal_mux_setenv(const char* name, const char* value) {
    return (name && name[0] && value) ? (SetEnvironmentVariableA(name, value) != 0) : false;
}
bool kova_pal_mux_random_bytes(uint8_t* out_buf, size_t len) {
    InitOnceExecuteOnce(&g_sec_once, load_sec_once, NULL, NULL);
    return out_buf && len && g_sec.rng && g_sec.rng(NULL, out_buf, (ULONG)len, 0x00000002UL) == 0;
}
bool kova_pal_mux_write_secret_file(const char* path, const uint8_t* data, size_t len) {
    FILE* f = (path && data && len) ? fopen(path, "wb") : NULL;
    if (!f) return false;
    size_t wr = fwrite(data, 1, len, f); fclose(f); return wr == len;
}
struct kova_mux_ipc_conn { HANDLE in_h, out_h, ev; bool alive, overlapped, server_pipe, owns; };
struct kova_mux_ipc_server {
    wchar_t* endpoint_w; uint8_t* tok_buf; PACL dacl;
    SECURITY_DESCRIPTOR sd; SECURITY_ATTRIBUTES sa;
    HANDLE pipe, ev; OVERLAPPED ov; bool pending, ready;
};
static bool arm_pipe(kova_mux_ipc_server_t* s, bool first) {
    DWORD om = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
    DWORD pm = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;
    s->pipe = CreateNamedPipeW(s->endpoint_w, om, pm, PIPE_UNLIMITED_INSTANCES, 262144, 262144, 0, &s->sa);
    if (s->pipe == INVALID_HANDLE_VALUE) return false;
    ResetEvent(s->ev); memset(&s->ov, 0, sizeof(s->ov)); s->ov.hEvent = s->ev;
    if (ConnectNamedPipe(s->pipe, &s->ov) || GetLastError() == ERROR_PIPE_CONNECTED) { s->ready = true; s->pending = false; return true; }
    if (GetLastError() == ERROR_IO_PENDING) { s->ready = false; s->pending = true; return true; }
    CloseHandle(s->pipe); s->pipe = INVALID_HANDLE_VALUE; return false;
}
kova_mux_ipc_server_t* kova_pal_mux_server_listen(const char* endpoint) {
    if (!endpoint || !endpoint[0] || strlen(endpoint) >= 250) return NULL;
    InitOnceExecuteOnce(&g_sec_once, load_sec_once, NULL, NULL);
    kova_mux_ipc_server_t* s = (kova_mux_ipc_server_t*)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->pipe = INVALID_HANDLE_VALUE; s->endpoint_w = to_wide(endpoint); s->ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE tok = NULL;
    if (!s->endpoint_w || !s->ev || !g_sec.ready || !g_sec.open_tok(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        if (tok) CloseHandle(tok); kova_pal_mux_server_destroy(s); return NULL;
    }
    DWORD need = 0; g_sec.get_tok(tok, TokenUser, NULL, 0, &need);
    s->tok_buf = (uint8_t*)calloc(need ? need : 64u, 1);
    BOOL ok = s->tok_buf && g_sec.get_tok(tok, TokenUser, s->tok_buf, need, &need);
    CloseHandle(tok);
    EXPLICIT_ACCESS_W ea; memset(&ea, 0, sizeof(ea));
    ea.grfAccessPermissions = GENERIC_READ | GENERIC_WRITE; ea.grfAccessMode = SET_ACCESS;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID; ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
    if (ok) ea.Trustee.ptstrName = (LPWSTR)((TOKEN_USER*)s->tok_buf)->User.Sid;
    s->sa.nLength = sizeof(s->sa); s->sa.lpSecurityDescriptor = &s->sd;
    if (!ok || g_sec.set_acl(1, &ea, NULL, &s->dacl) != ERROR_SUCCESS || !g_sec.init_sd(&s->sd, SECURITY_DESCRIPTOR_REVISION) ||
        !g_sec.set_dacl(&s->sd, TRUE, s->dacl, FALSE) || !arm_pipe(s, true)) { kova_pal_mux_server_destroy(s); return NULL; }
    return s;
}
void kova_pal_mux_server_destroy(kova_mux_ipc_server_t* s) {
    if (!s) return;
    if (s->pipe != INVALID_HANDLE_VALUE) { if (s->pending) CancelIo(s->pipe); CloseHandle(s->pipe); }
    if (s->ev) CloseHandle(s->ev);
    if (s->dacl) LocalFree(s->dacl);
    free(s->tok_buf); free(s->endpoint_w); free(s);
}
kova_mux_ipc_conn_t* kova_pal_mux_server_accept(kova_mux_ipc_server_t* s, uint32_t timeout_ms, uint32_t* out_uid, uint32_t* out_pid) {
    if (!s || (s->pipe == INVALID_HANDLE_VALUE && !arm_pipe(s, false))) return NULL;
    if (!s->ready) {
        DWORD dummy = 0;
        if (!s->pending || WaitForSingleObject(s->ev, timeout_ms) != WAIT_OBJECT_0 || !GetOverlappedResult(s->pipe, &s->ov, &dummy, FALSE)) return NULL;
        s->pending = false; s->ready = true;
    }
    HANDLE acc = s->pipe; s->pipe = INVALID_HANDLE_VALUE; s->ready = false; (void)arm_pipe(s, false);
    ULONG cpid = 0;
    if (!GetNamedPipeClientProcessId(acc, &cpid) || !cpid) { DisconnectNamedPipe(acc); CloseHandle(acc); return NULL; }
    kova_mux_ipc_conn_t* c = (kova_mux_ipc_conn_t*)calloc(1, sizeof(*c));
    if (!c || !(c->ev = CreateEventW(NULL, TRUE, FALSE, NULL))) { DisconnectNamedPipe(acc); CloseHandle(acc); free(c); return NULL; }
    c->in_h = c->out_h = acc; c->overlapped = c->server_pipe = c->owns = c->alive = true;
    if (out_uid) *out_uid = kova_pal_mux_current_uid();
    if (out_pid) *out_pid = (uint32_t)cpid;
    return c;
}
kova_mux_ipc_conn_t* kova_pal_mux_client_connect(const char* endpoint, uint32_t timeout_ms) {
    wchar_t* wp = (endpoint && endpoint[0]) ? to_wide(endpoint) : NULL;
    if (!wp) return NULL;
    ULONGLONG t0 = GetTickCount64(); HANDLE h = INVALID_HANDLE_VALUE;
    for (;;) {
        h = CreateFileW(wp, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        if (h != INVALID_HANDLE_VALUE || GetTickCount64() - t0 >= timeout_ms) break;
        if (GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeW(wp, 20); else Sleep(5);
    }
    free(wp); if (h == INVALID_HANDLE_VALUE) return NULL;
    kova_mux_ipc_conn_t* c = (kova_mux_ipc_conn_t*)calloc(1, sizeof(*c));
    if (!c || !(c->ev = CreateEventW(NULL, TRUE, FALSE, NULL))) { CloseHandle(h); free(c); return NULL; }
    c->in_h = c->out_h = h; c->overlapped = c->owns = c->alive = true; return c;
}
kova_mux_ipc_conn_t* kova_pal_mux_wrap_os_pipes(uintptr_t in_h, uintptr_t out_h) {
    kova_mux_ipc_conn_t* c = (kova_mux_ipc_conn_t*)calloc(1, sizeof(*c));
    if (c) { c->in_h = (HANDLE)in_h; c->out_h = (HANDLE)out_h; c->alive = true; }
    return c;
}
kova_mux_ipc_conn_t* kova_pal_mux_wrap_stdio(void) {
    (void)_setmode(_fileno(stdin), _O_BINARY); (void)_setmode(_fileno(stdout), _O_BINARY);
    HANDLE hi = GetStdHandle(STD_INPUT_HANDLE), ho = GetStdHandle(STD_OUTPUT_HANDLE);
    return (!hi || hi == INVALID_HANDLE_VALUE || !ho || ho == INVALID_HANDLE_VALUE) ? NULL : kova_pal_mux_wrap_os_pipes((uintptr_t)hi, (uintptr_t)ho);
}
void kova_pal_mux_conn_close(kova_mux_ipc_conn_t* c) {
    if (!c) return;
    if (c->owns && c->in_h && c->in_h != INVALID_HANDLE_VALUE) { if (c->server_pipe) { FlushFileBuffers(c->in_h); DisconnectNamedPipe(c->in_h); } CloseHandle(c->in_h); }
    if (c->ev) CloseHandle(c->ev);
    free(c);
}
bool kova_pal_mux_conn_is_alive(const kova_mux_ipc_conn_t* c) { return c && c->alive; }
int32_t kova_pal_mux_conn_poll_readable(kova_mux_ipc_conn_t* c, uint32_t timeout_ms) {
    if (!c || !c->alive) return -1;
    for (ULONGLONG t0 = GetTickCount64();;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(c->in_h, NULL, 0, NULL, &avail, NULL)) { c->alive = false; return -1; }
        if (avail > 0) return 1;
        if (GetTickCount64() - t0 >= timeout_ms) return 0;
        Sleep(1);
    }
}
bool kova_pal_mux_conn_write_all(kova_mux_ipc_conn_t* c, const uint8_t* data, size_t len) {
    if (!c || !c->alive || (len && !data)) return false;
    for (size_t off = 0; off < len;) {
        DWORD chunk = (len - off > 1048576u) ? 1048576u : (DWORD)(len - off), wr = 0;
        if (c->overlapped) {
            OVERLAPPED ov = {0}; ResetEvent(c->ev); ov.hEvent = c->ev;
            if (!WriteFile(c->out_h, data + off, chunk, &wr, &ov) && (GetLastError() != ERROR_IO_PENDING || !GetOverlappedResult(c->out_h, &ov, &wr, TRUE))) { c->alive = false; return false; }
        } else if (!WriteFile(c->out_h, data + off, chunk, &wr, NULL)) { c->alive = false; return false; }
        if (!wr) { c->alive = false; return false; }
        off += wr;
    }
    return true;
}
bool kova_pal_mux_conn_read_exact(kova_mux_ipc_conn_t* c, uint8_t* out, size_t len, uint32_t timeout_ms) {
    if (!c || !c->alive || (len && !out)) return false;
    for (ULONGLONG dl = GetTickCount64() + timeout_ms, off = 0; off < len;) {
        DWORD rem = (GetTickCount64() >= dl) ? 0u : (DWORD)(dl - GetTickCount64());
        DWORD chunk = (len - (size_t)off > 1048576u) ? 1048576u : (DWORD)(len - (size_t)off), got = 0;
        if (c->overlapped) {
            OVERLAPPED ov = {0}; ResetEvent(c->ev); ov.hEvent = c->ev;
            if (!ReadFile(c->in_h, out + off, chunk, &got, &ov)) {
                if (GetLastError() != ERROR_IO_PENDING || WaitForSingleObject(c->ev, rem) != WAIT_OBJECT_0) { CancelIoEx(c->in_h, &ov); GetOverlappedResult(c->in_h, &ov, &got, TRUE); c->alive = false; return false; }
                if (!GetOverlappedResult(c->in_h, &ov, &got, FALSE)) { c->alive = false; return false; }
            }
        } else if (kova_pal_mux_conn_poll_readable(c, rem) <= 0 || !ReadFile(c->in_h, out + off, chunk, &got, NULL)) { c->alive = false; return false; }
        if (!got) { c->alive = false; return false; }
        off += got;
    }
    return true;
}
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
uint32_t kova_pal_mux_current_uid(void) { return (uint32_t)geteuid(); }
uint32_t kova_pal_mux_current_pid(void) { return (uint32_t)getpid(); }
uint64_t kova_pal_mux_monotonic_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L); }
void kova_pal_mux_sleep_ms(uint32_t ms) { struct timespec ts = {(time_t)(ms / 1000u), (long)((ms % 1000u) * 1000000u)}; nanosleep(&ts, NULL); }
bool kova_pal_mux_setenv(const char* name, const char* value) {
    return (name && name[0] && value) ? (setenv(name, value, 1) == 0) : false;
}
bool kova_pal_mux_random_bytes(uint8_t* out_buf, size_t len) {
    int fd = (out_buf && len) ? open("/dev/urandom", O_RDONLY) : -1; if (fd < 0) return false;
    size_t off = 0; while (off < len) { ssize_t r = read(fd, out_buf + off, len - off); if (r <= 0) { if (r < 0 && errno == EINTR) continue; break; } off += (size_t)r; }
    close(fd); return off == len;
}
bool kova_pal_mux_write_secret_file(const char* path, const uint8_t* data, size_t len) {
    int fd = (path && data && len) ? open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600) : -1; if (fd < 0) return false;
    (void)fchmod(fd, 0600); FILE* f = fdopen(fd, "wb"); if (!f) { close(fd); return false; }
    size_t wr = fwrite(data, 1, len, f); fclose(f); return wr == len;
}
struct kova_mux_ipc_conn { int in_fd, out_fd; bool alive, owns; };
struct kova_mux_ipc_server { char endpoint[256]; int fd; };
kova_mux_ipc_server_t* kova_pal_mux_server_listen(const char* endpoint) {
    struct sockaddr_un addr;
    if (!endpoint || !endpoint[0] || strlen(endpoint) >= sizeof(addr.sun_path)) return NULL;
    signal(SIGPIPE, SIG_IGN);
    kova_mux_ipc_server_t* s = (kova_mux_ipc_server_t*)calloc(1, sizeof(*s));
    if (!s) return NULL;
    snprintf(s->endpoint, sizeof(s->endpoint), "%s", endpoint); s->fd = -1;
    const char* sl = strrchr(endpoint, '/');
    if (sl && sl != endpoint && (size_t)(sl - endpoint) < 240) {
        char dir[256]; memcpy(dir, endpoint, (size_t)(sl - endpoint)); dir[sl - endpoint] = '\0'; (void)mkdir(dir, 0700);
        struct stat st;
        if (lstat(dir, &st) != 0 || S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid()) { kova_pal_mux_server_destroy(s); return NULL; }
    }
    (void)unlink(endpoint);
    if ((s->fd = socket(AF_UNIX, SOCK_STREAM, 0)) < 0) { kova_pal_mux_server_destroy(s); return NULL; }
    memset(&addr, 0, sizeof(addr)); addr.sun_family = AF_UNIX; strncpy(addr.sun_path, endpoint, sizeof(addr.sun_path) - 1);
    mode_t om = umask(0077); int rc = bind(s->fd, (struct sockaddr*)&addr, sizeof(addr)); umask(om);
    if (rc != 0 || chmod(endpoint, 0600) != 0 || listen(s->fd, 16) != 0) { kova_pal_mux_server_destroy(s); return NULL; }
    return s;
}
void kova_pal_mux_server_destroy(kova_mux_ipc_server_t* s) { if (!s) return; if (s->fd >= 0) { close(s->fd); (void)unlink(s->endpoint); } free(s); }
kova_mux_ipc_conn_t* kova_pal_mux_server_accept(kova_mux_ipc_server_t* s, uint32_t timeout_ms, uint32_t* out_uid, uint32_t* out_pid) {
    struct pollfd pfd = {s ? s->fd : -1, POLLIN, 0};
    if (!s || poll(&pfd, 1, (int)timeout_ms) <= 0 || !(pfd.revents & POLLIN)) return NULL;
    int cfd = accept(s->fd, NULL, NULL);
    if (cfd < 0) return NULL;
    uint32_t puid = (uint32_t)geteuid(), ppid = 0;
#if defined(__linux__)
    struct ucred cr; socklen_t cl = (socklen_t)sizeof(cr);
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cr, &cl) != 0 || (uint32_t)cr.uid != puid) { close(cfd); return NULL; }
    ppid = (uint32_t)cr.pid;
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    uid_t eu = (uid_t)-1; gid_t eg = (gid_t)-1;
    if (getpeereid(cfd, &eu, &eg) != 0 || (uint32_t)eu != puid) { close(cfd); return NULL; }
#endif
    kova_mux_ipc_conn_t* c = (kova_mux_ipc_conn_t*)calloc(1, sizeof(*c));
    if (!c) { close(cfd); return NULL; }
    c->in_fd = c->out_fd = cfd; c->owns = c->alive = true;
    if (out_uid) *out_uid = puid;
    if (out_pid) *out_pid = ppid;
    return c;
}
kova_mux_ipc_conn_t* kova_pal_mux_client_connect(const char* endpoint, uint32_t timeout_ms) {
    struct sockaddr_un addr;
    if (!endpoint || !endpoint[0] || strlen(endpoint) >= sizeof(addr.sun_path)) return NULL;
    signal(SIGPIPE, SIG_IGN);
    memset(&addr, 0, sizeof(addr)); addr.sun_family = AF_UNIX; strncpy(addr.sun_path, endpoint, sizeof(addr.sun_path) - 1);
    for (uint32_t w = 0;; w += 5u) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd >= 0 && connect(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0) {
            kova_mux_ipc_conn_t* c = (kova_mux_ipc_conn_t*)calloc(1, sizeof(*c));
            if (!c) { close(fd); return NULL; }
            c->in_fd = c->out_fd = fd; c->owns = c->alive = true; return c;
        }
        if (fd >= 0) close(fd);
        if (w >= timeout_ms) return NULL;
        kova_pal_mux_sleep_ms(5u);
    }
}
kova_mux_ipc_conn_t* kova_pal_mux_wrap_os_pipes(uintptr_t in_fd, uintptr_t out_fd) {
    signal(SIGPIPE, SIG_IGN);
    kova_mux_ipc_conn_t* c = (kova_mux_ipc_conn_t*)calloc(1, sizeof(*c));
    if (c) { c->in_fd = (int)in_fd; c->out_fd = (int)out_fd; c->alive = true; }
    return c;
}
kova_mux_ipc_conn_t* kova_pal_mux_wrap_stdio(void) { return kova_pal_mux_wrap_os_pipes((uintptr_t)STDIN_FILENO, (uintptr_t)STDOUT_FILENO); }
void kova_pal_mux_conn_close(kova_mux_ipc_conn_t* c) { if (!c) return; if (c->owns && c->in_fd >= 0) close(c->in_fd); free(c); }
bool kova_pal_mux_conn_is_alive(const kova_mux_ipc_conn_t* c) { return c && c->alive; }
int32_t kova_pal_mux_conn_poll_readable(kova_mux_ipc_conn_t* c, uint32_t timeout_ms) {
    struct pollfd pfd = {c ? c->in_fd : -1, POLLIN, 0};
    if (!c || !c->alive) return -1;
    int rc = poll(&pfd, 1, (int)timeout_ms);
    if (rc < 0) { if (errno == EINTR) return 0; c->alive = false; return -1; }
    if (rc == 0) return 0;
    if ((pfd.revents & (POLLERR | POLLNVAL)) && !(pfd.revents & POLLIN)) { c->alive = false; return -1; }
    return (pfd.revents & (POLLIN | POLLHUP)) ? 1 : 0;
}
bool kova_pal_mux_conn_write_all(kova_mux_ipc_conn_t* c, const uint8_t* data, size_t len) {
    if (!c || !c->alive || (len && !data)) return false;
    for (size_t off = 0; off < len;) { ssize_t w = write(c->out_fd, data + off, len - off); if (w <= 0) { if (w < 0 && errno == EINTR) continue; c->alive = false; return false; } off += (size_t)w; }
    return true;
}
bool kova_pal_mux_conn_read_exact(kova_mux_ipc_conn_t* c, uint8_t* out, size_t len, uint32_t timeout_ms) {
    if (!c || !c->alive || (len && !out)) return false;
    for (size_t off = 0; off < len;) {
        struct pollfd pfd = {c->in_fd, POLLIN, 0};
        if (poll(&pfd, 1, (int)timeout_ms) <= 0) { c->alive = false; return false; }
        ssize_t r = read(c->in_fd, out + off, len - off);
        if (r <= 0) { if (r < 0 && errno == EINTR) continue; c->alive = false; return false; }
        off += (size_t)r;
    }
    return true;
}
#endif
