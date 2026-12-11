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

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <errno.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

static void secure_wipe(void* p, size_t n) {
    volatile uint8_t* b = (volatile uint8_t*)p;
    while (n-- > 0) *b++ = 0u;
}

/* Invokes SSH_ASKPASS binary with `prompt` as argv[1] and captures its stdout cleanly
 * WITHOUT echoing any secret bytes to the parent PTY stdout!
 */
static int run_askpass_helper(const char* askpass_bin, const char* prompt, char* out_buf, size_t cap) {
    if (out_buf && cap > 0) out_buf[0] = '\0';
#if defined(_WIN32)
    HANDLE rpipe = NULL, wpipe = NULL;
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&rpipe, &wpipe, &sa, 4096)) return -1;
    SetHandleInformation(rpipe, HANDLE_FLAG_INHERIT, 0);

    char cmd[2048];
    snprintf(cmd, sizeof(cmd), "\"%s\" \"%s\"", askpass_bin, prompt);
    int wn = MultiByteToWideChar(CP_UTF8, 0, cmd, -1, NULL, 0);
    wchar_t* cmd_w = (wn > 0) ? (wchar_t*)calloc((size_t)wn, sizeof(wchar_t)) : NULL;
    if (!cmd_w) {
        CloseHandle(rpipe);
        CloseHandle(wpipe);
        return -1;
    }
    MultiByteToWideChar(CP_UTF8, 0, cmd, -1, cmd_w, wn);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wpipe;
    si.hStdError = wpipe;

    BOOL ok = CreateProcessW(NULL, cmd_w, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(cmd_w);
    CloseHandle(wpipe);
    if (!ok) {
        CloseHandle(rpipe);
        return -1;
    }
    size_t total = 0;
    for (;;) {
        DWORD got = 0;
        if (total + 1 >= cap) break;
        if (!ReadFile(rpipe, out_buf + total, (DWORD)(cap - 1 - total), &got, NULL) || got == 0) break;
        total += (size_t)got;
    }
    out_buf[total] = '\0';
    CloseHandle(rpipe);
    WaitForSingleObject(pi.hProcess, 5000);
    DWORD rc = 1;
    GetExitCodeProcess(pi.hProcess, &rc);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    while (total > 0 && (out_buf[total - 1] == '\r' || out_buf[total - 1] == '\n')) {
        out_buf[--total] = '\0';
    }
    return (int)rc;
#else
    int fds[2];
    if (pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        if (fds[1] > STDERR_FILENO) close(fds[1]);
        char* const argv[3] = {(char*)(uintptr_t)askpass_bin, (char*)(uintptr_t)prompt, NULL};
        execv(askpass_bin, argv);
        _exit(127);
    }
    close(fds[1]);
    size_t total = 0;
    while (total + 1 < cap) {
        ssize_t r = read(fds[0], out_buf + total, cap - 1 - total);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        total += (size_t)r;
    }
    out_buf[total] = '\0';
    close(fds[0]);
    int status = 0;
    (void)waitpid(pid, &status, 0);
    while (total > 0 && (out_buf[total - 1] == '\r' || out_buf[total - 1] == '\n')) {
        out_buf[--total] = '\0';
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
#endif
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "--wait") == 0) {
#if defined(_WIN32)
        printf("PID=%lu READY\r\n", (unsigned long)GetCurrentProcessId());
        fflush(stdout);
        for (int i = 0; i < 300; ++i) Sleep(50);
#else
        printf("PID=%ld READY\r\n", (long)getpid());
        fflush(stdout);
        struct timespec ts = {0, 50000000L};
        for (int i = 0; i < 300; ++i) nanosleep(&ts, NULL);
#endif
        return 0;
    }

    const char* askpass = getenv("SSH_ASKPASS");
    const char* req = getenv("SSH_ASKPASS_REQUIRE");
    const char* disp = getenv("DISPLAY");
    if (!askpass || !askpass[0] || !req || strcmp(req, "force") != 0 || !disp || !disp[0]) {
        printf("ENV_MISSING\r\n");
        fflush(stdout);
        return 2;
    }

    char resp[512];
    int rc = 0;

    /* 1. First-time HostKey fingerprint */
    rc = run_askpass_helper(
        askpass,
        "The authenticity of host 'prod.kova.dev (10.0.0.9)' can't be established. Are you sure you want to continue connecting (yes/no/[fingerprint])?",
        resp, sizeof(resp));
    if (rc == 0 && strcmp(resp, "yes") == 0) {
        printf("HOSTKEY_NEW_OK\r\n");
    } else {
        printf("HOSTKEY_NEW_FAIL rc=%d\r\n", rc);
        secure_wipe(resp, sizeof(resp));
        return 10;
    }
    secure_wipe(resp, sizeof(resp));

    /* 2. HostKey mismatch tampering MUST be hard-blocked (rc != 0, empty response)! */
    rc = run_askpass_helper(
        askpass,
        "WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED! IT IS POSSIBLE THAT SOMEONE IS DOING SOMETHING NASTY! Host key verification failed.",
        resp, sizeof(resp));
    if (rc != 0 && resp[0] == '\0') {
        printf("HOSTKEY_TAMPER_BLOCKED\r\n");
    } else {
        printf("HOSTKEY_TAMPER_LEAKED rc=%d\r\n", rc);
        secure_wipe(resp, sizeof(resp));
        return 11;
    }
    secure_wipe(resp, sizeof(resp));

    /* 3. Password prompt (secret verified internally, NEVER printed to PTY stdout!) */
    rc = run_askpass_helper(askpass, "deploy@prod.kova.dev's password:", resp, sizeof(resp));
    if (rc == 0 && strcmp(resp, "KovaTopSecret#Pass99!") == 0) {
        printf("AUTH_PASSWORD_OK\r\n");
    } else {
        printf("AUTH_PASSWORD_FAIL rc=%d\r\n", rc);
        secure_wipe(resp, sizeof(resp));
        return 12;
    }
    secure_wipe(resp, sizeof(resp));

    /* 4. Private key passphrase prompt */
    rc = run_askpass_helper(askpass, "Enter passphrase for key '/home/deploy/.ssh/id_ed25519':", resp, sizeof(resp));
    if (rc == 0 && strcmp(resp, "KeyPassphrase#Ed25519!") == 0) {
        printf("AUTH_PASSPHRASE_OK\r\n");
    } else {
        printf("AUTH_PASSPHRASE_FAIL rc=%d\r\n", rc);
        secure_wipe(resp, sizeof(resp));
        return 13;
    }
    secure_wipe(resp, sizeof(resp));

    /* 5. OTP / 2FA challenge prompt */
    rc = run_askpass_helper(askpass, "Enter your verification code (Authenticator OTP):", resp, sizeof(resp));
    if (rc == 0 && strcmp(resp, "739204") == 0) {
        printf("AUTH_OTP_OK\r\n");
    } else {
        printf("AUTH_OTP_FAIL rc=%d\r\n", rc);
        secure_wipe(resp, sizeof(resp));
        return 14;
    }
    secure_wipe(resp, sizeof(resp));

    printf("ALL_SSH_ASKPASS_E2E_OK\r\n");
    fflush(stdout);
    return 0;
}
