// Terminal-local UTF-8 paths. Never return a truncated path to the shell.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>
#else
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PATH_BYTES = 4096 };

static size_t copy_result(char *out, size_t cap, const char *value) {
    size_t n = strlen(value);
    if (!out || n > cap) return 0;
    memcpy(out, value, n);
    return n;
}

#ifdef _WIN32
static int to_utf8(const wchar_t *src, char *dst) {
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, src, -1,
                               dst, PATH_BYTES, NULL, NULL);
}

static int to_wide(const char *src, wchar_t *dst) {
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, -1, dst, PATH_BYTES);
}
#endif

static int current_dir(char *path) {
#ifdef _WIN32
    wchar_t wide[PATH_BYTES];
    DWORD n = GetCurrentDirectoryW(PATH_BYTES, wide);
    return n && n < PATH_BYTES && to_utf8(wide, path);
#else
    return getcwd(path, PATH_BYTES) != NULL;
#endif
}

size_t kova_terminal_get_cwd(char *out, size_t cap) {
    char path[PATH_BYTES];
    return current_dir(path) ? copy_result(out, cap, path) : 0;
}

static int is_dir(const char *path) {
#ifdef _WIN32
    wchar_t wide[PATH_BYTES];
    if (!to_wide(path, wide)) return 0;
    DWORD attrs = GetFileAttributesW(wide);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

#ifdef _WIN32
static int exe_dir(char *path) {
    wchar_t wide[PATH_BYTES];
    DWORD n = GetModuleFileNameW(NULL, wide, PATH_BYTES);
    if (!n || n >= PATH_BYTES || !to_utf8(wide, path)) return 0;
    for (char *p = path; *p; ++p) if (*p == '\\') *p = '/';
    char *slash = strrchr(path, '/');
    if (!slash) return 0;
    *slash = 0;
    return 1;
}
#endif

size_t kova_terminal_find_shell_integration_dir(char *out, size_t cap) {
    char cwd[PATH_BYTES], path[PATH_BYTES];
#ifdef _WIN32
    wchar_t wide[PATH_BYTES];
    DWORD n = GetEnvironmentVariableW(L"KOVA_SHELL_INTEGRATION_DIR", wide, PATH_BYTES);
    const char *dir = n && n < PATH_BYTES && to_utf8(wide, path) ? path : NULL;
#else
    const char *dir = getenv("KOVA_SHELL_INTEGRATION_DIR");
#endif
    if (dir && is_dir(dir)) return copy_result(out, cap, dir);
    if (current_dir(cwd)) {
        int len = snprintf(path, sizeof(path), "%s/assets/shell-integration", cwd);
        if (len > 0 && len < PATH_BYTES && is_dir(path)) return copy_result(out, cap, path);
    }
#ifdef _WIN32
    char base[PATH_BYTES];
    if (exe_dir(base)) {
        for (int up = 0; up <= 3; ++up) {
            int len = snprintf(path, sizeof(path), "%s/assets/shell-integration", base);
            if (len > 0 && len < PATH_BYTES && is_dir(path)) return copy_result(out, cap, path);
            char *slash = strrchr(base, '/');
            if (!slash || slash == base || (slash == base + 2 && base[1] == ':')) break;
            *slash = 0;
        }
    }
#endif
    return 0;
}

uint64_t kova_terminal_file_mtime_ns(const char *path) {
    if (!path || !*path) return 0;
#ifdef _WIN32
    wchar_t wide[PATH_BYTES];
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!to_wide(path, wide) || !GetFileAttributesExW(wide, GetFileExInfoStandard, &data)) return 0;
    uint64_t ft = ((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32) |
                  (uint64_t)data.ftLastWriteTime.dwLowDateTime;
    const uint64_t epoch_diff_100ns = 116444736000000000ULL;
    if (ft < epoch_diff_100ns) return 0;
    return (ft - epoch_diff_100ns) * 100ULL;
#else
    struct stat st;
    if (stat(path, &st) != 0) return 0;
#ifdef __APPLE__
    return (uint64_t)st.st_mtimespec.tv_sec * 1000000000ULL + (uint64_t)st.st_mtimespec.tv_nsec;
#else
    return (uint64_t)st.st_mtim.tv_sec * 1000000000ULL + (uint64_t)st.st_mtim.tv_nsec;
#endif
#endif
}

static int read_line(const char *path, char *line) {
#ifdef _WIN32
    wchar_t wide[PATH_BYTES];
    FILE *file = NULL;
    if (!to_wide(path, wide) || _wfopen_s(&file, wide, L"rb")) return 0;
#else
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
#endif
    int ok = fgets(line, PATH_BYTES, file) != NULL;
    fclose(file);
    if (!ok) return 0;
    line[strcspn(line, "\r\n")] = 0;
    return *line != 0;
}

size_t kova_terminal_get_git_branch(const char *cwd, size_t len, char *out, size_t cap) {
    if (!cwd || !len || len >= PATH_BYTES || memchr(cwd, 0, len)) return 0;
    char dir[PATH_BYTES], path[PATH_BYTES], line[PATH_BYTES];
    memcpy(dir, cwd, len);
    dir[len] = 0;
#ifdef _WIN32
    for (size_t i = 0; i < len; ++i) if (dir[i] == '\\') dir[i] = '/';
#endif
    for (;;) {
        int n = snprintf(path, sizeof(path), "%s/.git", dir);
        if (n < 0 || n >= PATH_BYTES) return 0;
        if (is_dir(path)) {
            n = snprintf(path, sizeof(path), "%s/.git/HEAD", dir);
        } else if (read_line(path, line)) {
            // Linked worktrees and submodules can use relative gitdir paths.
            if (strncmp(line, "gitdir: ", 8) || !line[8]) return 0;
            const char *gitdir = line + 8;
            int absolute = gitdir[0] == '/';
#ifdef _WIN32
            absolute = absolute || gitdir[0] == '\\' || gitdir[1] == ':';
#endif
            n = absolute ? snprintf(path, sizeof(path), "%s/HEAD", gitdir)
                         : snprintf(path, sizeof(path), "%s/%s/HEAD", dir, gitdir);
        } else {
            char *slash = strrchr(dir, '/');
            if (!slash || slash == dir) return 0;
            *slash = 0;
            continue;
        }
        if (n < 0 || n >= PATH_BYTES || !read_line(path, line)) return 0;
        if (!strncmp(line, "ref: refs/heads/", 16)) return copy_result(out, cap, line + 16);
        line[8] = 0; // Detached HEAD.
        return copy_result(out, cap, line);
    }
}

// A comma-separated list of OpenSSH aliases, never shell command lines.
size_t kova_terminal_ssh_hosts(char *out, size_t cap) {
    const char *hosts = getenv("KOVA_SSH_HOSTS");
    return copy_result(out, cap, hosts && *hosts ? hosts : "localhost");
}

// Only web URLs, the application's own settings, and file manager reveals.
// Never pass terminal output to a command interpreter or execute a clicked file.
#ifdef _WIN32
#include <shellapi.h>
#include <shlobj.h>
#else
#include <sys/wait.h>
#endif

int kova_terminal_open(const char *target, const char *cwd, int mode) {
    if (!target || !*target || !cwd || strlen(target) >= PATH_BYTES) return 0;
    if (mode == 1 && strncmp(target, "https://", 8) && strncmp(target, "http://", 7)) return 0;
    if (mode == 0 && (target[0] == '-' || strstr(target, "://"))) return 0;
#ifdef _WIN32
    wchar_t path[PATH_BYTES], dir[PATH_BYTES], full[PATH_BYTES];
    if (!to_wide(target, path) || !to_wide(cwd, dir)) return 0;
    if (mode == 1) return (INT_PTR)ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL) > 32;
    if (mode == 2) {
        if (wcschr(path, L'"')) return 0;
        if (swprintf(full, PATH_BYTES, L"\"%ls\"", path) < 0) return 0;
        return (INT_PTR)ShellExecuteW(NULL, L"open", L"notepad.exe", full, NULL, SW_SHOWNORMAL) > 32;
    }
    if (path[0] == L'\\' || (path[0] == L'/' && path[1] == L'/')) return 0;
    if (path[1] != L':' && path[0] != L'/') {
        if (swprintf(full, PATH_BYTES, L"%ls\\%ls", dir, path) < 0) return 0;
    } else wcscpy(full, path);
    for (wchar_t *c = full; *c; ++c) if (*c == L'/') *c = L'\\';
    HRESULT initialized = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(full);
    int ok = pidl && SUCCEEDED(SHOpenFolderAndSelectItems(pidl, 0, NULL, 0));
    if (pidl) ILFree(pidl);
    if (SUCCEEDED(initialized)) CoUninitialize();
    return ok;
#else
    pid_t pid = fork();
    if (pid < 0) return 0;
    if (!pid) {
        pid_t child = fork();
        if (child != 0) _exit(child < 0);
        if (mode == 0 && chdir(cwd)) _exit(1);
#ifdef __APPLE__
        if (mode == 0) execl("/usr/bin/open", "open", "-R", target, (char *)0);
        else if (mode == 2) execl("/usr/bin/open", "open", "-t", target, (char *)0);
        else execl("/usr/bin/open", "open", target, (char *)0);
#else
        char folder[PATH_BYTES];
        if (mode == 0) {
            strcpy(folder, target);
            char *slash = strrchr(folder, '/');
            if (slash) slash[slash == folder] = 0;
            target = slash ? folder : ".";
        }
        execlp("xdg-open", "xdg-open", target, (char *)0);
#endif
        _exit(1);
    }
    int status;
    return waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status);
#endif
}

#ifndef _WIN32
// POSIX UI archives replay RGBA quads through MonoGrid, without a WIC registry.
#include <stdint.h>
__attribute__((weak)) uint64_t kova_pal_image_register_bytes(const unsigned char *p, size_t len,
                                                             unsigned *w, unsigned *h) {
    (void)p; (void)len; (void)w; (void)h;
    return 0;
}
__attribute__((weak)) void kova_pal_image_release(uint64_t id) { (void)id; }
#endif
