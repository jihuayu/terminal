#if !defined(_WIN32)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include "kova/pal/kova_pty_pal.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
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
__attribute__((weak)) void kova_pal_graphics_free(void* p) { free(p); }
__attribute__((weak)) bool kova_pal_read_sandboxed_transfer(
    uint8_t medium, const void* path_or_name, size_t name_len,
    size_t max_bytes, void* out_buf, size_t* out_len) {
    (void)medium; (void)path_or_name; (void)name_len; (void)max_bytes; (void)out_buf;
    if (out_len) *out_len = 0;
    return false;
}
__attribute__((weak)) void kova_pal_pty_set_wake_window(void* win_ptr) { (void)win_ptr; }
__attribute__((weak)) bool kova_pal_pty_start_settings_watcher(const char* dir_path, void* win_ptr) {
    (void)dir_path; (void)win_ptr; return false;
}
__attribute__((weak)) void kova_pal_pty_stop_settings_watcher(void) {}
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

static bool path_ends_with(const char* path, const char* suffix) {
    if (!path || !suffix) return false;
    size_t pl = strlen(path), sl = strlen(suffix);
    if (pl < sl) return false;
    return strcmp(path + (pl - sl), suffix) == 0;
}

static void resolve_shell_prog(const char* shell_prog, char* out, size_t out_cap) {
    const char* req = (shell_prog && shell_prog[0]) ? shell_prog : getenv("SHELL");
    if (req && req[0]) {
        if (strchr(req, '/')) {
            if (access(req, X_OK) == 0) { snprintf(out, out_cap, "%s", req); return; }
        } else {
            const char* path_env = getenv("PATH");
            if (path_env && path_env[0]) {
                const char* p = path_env;
                while (*p) {
                    const char* colon = strchr(p, ':');
                    size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
                    if (dlen > 0 && dlen + 1 + strlen(req) + 1 < out_cap) {
                        memcpy(out, p, dlen);
                        out[dlen] = '/';
                        snprintf(out + dlen + 1, out_cap - dlen - 1, "%s", req);
                        if (access(out, X_OK) == 0) return;
                    }
                    if (!colon) break;
                    p = colon + 1;
                }
            }
        }
    }
    if (access("/bin/zsh", X_OK) == 0) { snprintf(out, out_cap, "%s", "/bin/zsh"); return; }
    if (access("/bin/bash", X_OK) == 0) { snprintf(out, out_cap, "%s", "/bin/bash"); return; }
    snprintf(out, out_cap, "%s", "/bin/sh");
}

kova_pal_pty_t* kova_pal_pty_spawn_shell_integrated(const char* shell_prog,
                                                    const char* cwd,
                                                    const char* integration_dir,
                                                    uint16_t cols,
                                                    uint16_t rows) {
    if (cols == 0 || rows == 0) return NULL;
    char prog[PATH_MAX];
    const char *host = shell_prog && !strncmp(shell_prog, "ssh ", 4) ? shell_prog + 4 : NULL;
    resolve_shell_prog(host ? "ssh" : shell_prog, prog, sizeof(prog));

    /* Resolve all paths, stat() checks, and getenv() BEFORE fork() for async-signal safety.
     * Avoid realpath(buf) so glibc _FORTIFY_SOURCE does not emit __realpath_chk into static PAL archives. */
    char resolved_integ[PATH_MAX];
    resolved_integ[0] = '\0';
    if (integration_dir && integration_dir[0]) {
        if (integration_dir[0] == '/') {
            int n = snprintf(resolved_integ, sizeof(resolved_integ), "%s", integration_dir);
            if (n < 0 || (size_t)n >= sizeof(resolved_integ)) resolved_integ[0] = '\0';
        } else {
            char p_cwd[PATH_MAX];
            if (getcwd(p_cwd, sizeof(p_cwd))) {
                size_t cl = strlen(p_cwd);
                size_t il = strlen(integration_dir);
                if (cl + 1 + il + 1 < sizeof(resolved_integ)) {
                    memcpy(resolved_integ, p_cwd, cl);
                    resolved_integ[cl] = '/';
                    memcpy(resolved_integ + cl + 1, integration_dir, il + 1);
                }
            } else {
                int n = snprintf(resolved_integ, sizeof(resolved_integ), "%s", integration_dir);
                if (n < 0 || (size_t)n >= sizeof(resolved_integ)) resolved_integ[0] = '\0';
            }
        }
    }

    enum { SH_OTHER = 0, SH_ZSH = 1, SH_BASH = 2, SH_FISH = 3 } sh_kind = SH_OTHER;
    char zdir[PATH_MAX]; zdir[0] = '\0';
    char orig_zdotdir[PATH_MAX]; orig_zdotdir[0] = '\0';
    char bash_rc[PATH_MAX]; bash_rc[0] = '\0';
    char fish_xdg[PATH_MAX * 2]; fish_xdg[0] = '\0';
    bool has_zdir = false, has_orig_zdot = false, has_bash_rc = false, has_fish_xdg = false;

    if (resolved_integ[0]) {
        if (path_ends_with(prog, "/zsh") || strcmp(prog, "zsh") == 0) {
            sh_kind = SH_ZSH;
            int n = snprintf(zdir, sizeof(zdir), "%s/zsh", resolved_integ);
            struct stat st;
            if (n > 0 && (size_t)n < sizeof(zdir) && stat(zdir, &st) == 0 && S_ISDIR(st.st_mode)) {
                has_zdir = true;
                const char* orig = getenv("ZDOTDIR");
                if (orig && orig[0]) {
                    int on = snprintf(orig_zdotdir, sizeof(orig_zdotdir), "%s", orig);
                    if (on > 0 && (size_t)on < sizeof(orig_zdotdir)) has_orig_zdot = true;
                }
            }
        } else if (path_ends_with(prog, "/bash") || strcmp(prog, "bash") == 0) {
            sh_kind = SH_BASH;
            int n = snprintf(bash_rc, sizeof(bash_rc), "%s/bash/kova-bash.sh", resolved_integ);
            struct stat st;
            if (n > 0 && (size_t)n < sizeof(bash_rc) && stat(bash_rc, &st) == 0 && S_ISREG(st.st_mode)) {
                has_bash_rc = true;
            }
        } else if (path_ends_with(prog, "/fish") || strcmp(prog, "fish") == 0) {
            sh_kind = SH_FISH;
            char fdir[PATH_MAX];
            int n = snprintf(fdir, sizeof(fdir), "%s/fish", resolved_integ);
            struct stat st;
            if (n > 0 && (size_t)n < sizeof(fdir) && stat(fdir, &st) == 0 && S_ISDIR(st.st_mode)) {
                const char* orig_xdg = getenv("XDG_DATA_DIRS");
                int xn = (orig_xdg && orig_xdg[0])
                    ? snprintf(fish_xdg, sizeof(fish_xdg), "%s:%s", fdir, orig_xdg)
                    : snprintf(fish_xdg, sizeof(fish_xdg), "%s:/usr/local/share:/usr/share", fdir);
                if (xn > 0 && (size_t)xn < sizeof(fish_xdg)) has_fish_xdg = true;
            }
        }
    }

    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    ws.ws_col = cols;
    ws.ws_row = rows;
    int master_fd = -1;
    int slave_fd = -1;
    if (openpty(&master_fd, &slave_fd, NULL, NULL, &ws) != 0) return NULL;
    (void)fcntl(master_fd, F_SETFD, FD_CLOEXEC);
    (void)fcntl(slave_fd, F_SETFD, FD_CLOEXEC);

    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd <= 0 || max_fd > 4096) max_fd = 4096;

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
        for (int fd = STDERR_FILENO + 1; fd < (int)max_fd; ++fd) {
            close(fd);
        }
        if (cwd && cwd[0]) {
            if (chdir(cwd) != 0) {}
        }
        setenv("TERM", "xterm-256color", 1);
        setenv("COLORTERM", "truecolor", 1);
        setenv("KOVA_SHELL_INTEGRATION", "1", 1);

        if (host) {
            char* args[] = {"ssh", "--", (char*)host, NULL};
            execvp("ssh", args);
        } else if (sh_kind == SH_ZSH) {
            if (has_zdir) {
                if (has_orig_zdot) setenv("KOVA_ORIGINAL_ZDOTDIR", orig_zdotdir, 1);
                setenv("ZDOTDIR", zdir, 1);
            }
            char* argv_zsh[3] = {prog, (char*)"-i", NULL};
            execvp(prog, argv_zsh);
        } else if (sh_kind == SH_BASH) {
            if (has_bash_rc) {
                char* argv_bash[5] = {prog, (char*)"--rcfile", bash_rc, (char*)"-i", NULL};
                execvp(prog, argv_bash);
            }
            char* argv_b2[3] = {prog, (char*)"-i", NULL};
            execvp(prog, argv_b2);
        } else if (sh_kind == SH_FISH) {
            if (has_fish_xdg) setenv("XDG_DATA_DIRS", fish_xdg, 1);
            char* argv_fish[3] = {prog, (char*)"-i", NULL};
            execvp(prog, argv_fish);
        } else {
            char* argv_fb[3] = {prog, (char*)"-i", NULL};
            execvp(prog, argv_fb);
        }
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
size_t kova_pal_pty_foreground_process(const kova_pal_pty_t* pty, char* out_buf, size_t cap) {
    if (!out_buf || cap == 0) return 0u;
    out_buf[0] = '\0';
    if (!pty || pty->master_fd < 0 || pty->exited) return 0u;
#if defined(__linux__)
    pid_t pgid = tcgetpgrp(pty->master_fd);
    if (pgid <= 0) pgid = pty->child_pid;
    if (pgid <= 0) return 0u;
    char path[64];
    int pn = snprintf(path, sizeof(path), "/proc/%ld/comm", (long)pgid);
    if (pn <= 0 || (size_t)pn >= sizeof(path)) return 0u;
    FILE* f = fopen(path, "rb");
    if (!f) return 0u;
    size_t got = fread(out_buf, 1, cap - 1, f);
    fclose(f);
    out_buf[got] = '\0';
    while (got > 0 && (out_buf[got - 1] == '\n' || out_buf[got - 1] == '\r')) {
        out_buf[--got] = '\0';
    }
    return got;
#else
    return 0u;
#endif
}
#endif
