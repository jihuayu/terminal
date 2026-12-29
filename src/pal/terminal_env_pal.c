// Terminal-local UTF-8 paths. Never return a truncated path to the shell.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif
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
    if (!current_dir(cwd)) return 0;
    int len = snprintf(path, sizeof(path), "%s/assets/shell-integration", cwd);
    return len > 0 && len < PATH_BYTES && is_dir(path) ? copy_result(out, cap, path) : 0;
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
