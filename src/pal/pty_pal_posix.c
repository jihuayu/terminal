#if !defined(_WIN32)
#include "kova/pal/kova_pty_pal.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif
struct kova_pal_pty {
    int master_fd;
    pid_t child_pid;
    bool exited;
    int32_t exit_code;
};
void* kova_pty_pal_calloc(size_t n, size_t s) { return calloc(n, s); }
void kova_pty_pal_free(void* p) { free(p); }
__attribute__((weak)) void kova_pal_mono_font_destroy(void* f) { (void)f; }
#if defined(__APPLE__)
uint32_t kova_pal_pty_backend_kind(void) { return 2u; }
#else
uint32_t kova_pal_pty_backend_kind(void) { return 1u; }
#endif
kova_pal_pty_t* kova_pal_pty_spawn(const char* prog, const char* const* argv, uint16_t cols, uint16_t rows) {
    if (!prog || cols == 0 || rows == 0) return NULL;
    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    ws.ws_col = cols;
    ws.ws_row = rows;
    int master_fd = -1;
    int slave_fd = -1;
    if (openpty(&master_fd, &slave_fd, NULL, NULL, &ws) != 0) return NULL;
    pid_t pid = fork();
    if (pid < 0) {
        close(master_fd);
        close(slave_fd);
        return NULL;
    }
    if (pid == 0) {
        close(master_fd);
        setsid();
#ifdef TIOCSCTTY
        (void)ioctl(slave_fd, TIOCSCTTY, 0);
#endif
        dup2(slave_fd, STDIN_FILENO);
        dup2(slave_fd, STDOUT_FILENO);
        dup2(slave_fd, STDERR_FILENO);
        if (slave_fd > STDERR_FILENO) close(slave_fd);
        setenv("TERM", "xterm-256color", 1);
        char* fallback[2] = {(char*)(uintptr_t)prog, NULL};
        char* const* exec_args = (argv && argv[0]) ? (char* const*)(uintptr_t)argv : fallback;
        execvp(prog, exec_args);
        _exit(127);
    }
    close(slave_fd);
    int flags = fcntl(master_fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(master_fd, F_SETFL, flags | O_NONBLOCK);
    kova_pal_pty_t* p = (kova_pal_pty_t*)calloc(1, sizeof(kova_pal_pty_t));
    if (!p) {
        close(master_fd);
        kill(pid, SIGKILL);
        (void)waitpid(pid, NULL, 0);
        return NULL;
    }
    p->master_fd = master_fd;
    p->child_pid = pid;
    return p;
}
void kova_pal_pty_destroy(kova_pal_pty_t* pty) {
    if (!pty) return;
    if (pty->master_fd >= 0) {
        close(pty->master_fd);
        pty->master_fd = -1;
    }
    if (pty->child_pid > 0 && !pty->exited) {
        kill(pty->child_pid, SIGTERM);
        int status = 0;
        for (int i = 0; i < 20; ++i) {
            pid_t r = waitpid(pty->child_pid, &status, WNOHANG);
            if (r == pty->child_pid || r < 0) {
                pty->exited = true;
                break;
            }
            usleep(5000);
        }
        if (!pty->exited) {
            kill(pty->child_pid, SIGKILL);
            (void)waitpid(pty->child_pid, &status, 0);
            pty->exited = true;
        }
    }
    free(pty);
}
int64_t kova_pal_pty_read(kova_pal_pty_t* pty, uint8_t* out_buf, size_t max_len) {
    if (!pty || pty->master_fd < 0 || !out_buf || max_len == 0) return -1;
    ssize_t n = read(pty->master_fd, out_buf, max_len);
    if (n > 0) return (int64_t)n;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
    return -1;
}
int64_t kova_pal_pty_write(kova_pal_pty_t* pty, const uint8_t* buf, size_t len) {
    if (!pty || pty->master_fd < 0 || (!buf && len > 0)) return -1;
    if (len == 0) return 0;
    ssize_t n = write(pty->master_fd, buf, len);
    if (n >= 0) return (int64_t)n;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
    return -1;
}
bool kova_pal_pty_resize(kova_pal_pty_t* pty, uint16_t cols, uint16_t rows) {
    if (!pty || pty->master_fd < 0 || cols == 0 || rows == 0) return false;
    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    ws.ws_col = cols;
    ws.ws_row = rows;
    return ioctl(pty->master_fd, TIOCSWINSZ, &ws) == 0;
}
bool kova_pal_pty_poll_exit(kova_pal_pty_t* pty, int32_t* out_exit_code) {
    if (!pty) return true;
    if (!pty->exited && pty->child_pid > 0) {
        int status = 0;
        pid_t r = waitpid(pty->child_pid, &status, WNOHANG);
        if (r == pty->child_pid) {
            pty->exited = true;
            if (WIFEXITED(status)) pty->exit_code = (int32_t)WEXITSTATUS(status);
            else if (WIFSIGNALED(status)) pty->exit_code = (int32_t)(128 + WTERMSIG(status));
        }
    }
    if (pty->exited && out_exit_code) *out_exit_code = pty->exit_code;
    return pty->exited;
}
bool kova_pty_pal_query_tty_flags(const kova_pal_pty_t* pty, uint32_t* flags_out) {
    if (flags_out) *flags_out = 0u;
    if (!pty || pty->master_fd < 0) return false;
    struct termios tio;
    if (tcgetattr(pty->master_fd, &tio) != 0) return false;
    uint32_t flags = KOVA_TTY_FLAG_KNOWN;
    if ((tio.c_lflag & ECHO) != 0) flags |= KOVA_TTY_FLAG_ECHO;
    if ((tio.c_lflag & ICANON) != 0) flags |= KOVA_TTY_FLAG_ICANON;
    if (flags_out) *flags_out = flags;
    return true;
}
bool kova_pal_pty_is_echo_enabled(const kova_pal_pty_t* pty) {
    uint32_t flags = 0u;
    if (!kova_pty_pal_query_tty_flags(pty, &flags)) return false;
    return (flags & KOVA_TTY_FLAG_ECHO) != 0u;
}
#endif
