#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#if !defined(_WIN32)
#if !defined(_XOPEN_SOURCE) || _XOPEN_SOURCE < 700
#undef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#endif

#include "kova/pal/kova_graphics_pal.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#if defined(__linux__)
#include <dlfcn.h>
#include <pthread.h>

static pthread_once_t g_mono_font_hygiene_once = PTHREAD_ONCE_INIT;

static void apply_linux_mono_font_hygiene_once(void) {
    typedef int (*fc_init_fn)(void);
    typedef void* (*fc_get_current_fn)(void);
    typedef int (*fc_parse_mem_fn)(void*, const unsigned char*, int);
    typedef void (*pango_fm_set_def_fn)(void*);

    fc_init_fn fn_fc_init = (fc_init_fn)dlsym(RTLD_DEFAULT, "FcInit");
    fc_get_current_fn fn_fc_cur = (fc_get_current_fn)dlsym(RTLD_DEFAULT, "FcConfigGetCurrent");
    fc_parse_mem_fn fn_fc_parse = (fc_parse_mem_fn)dlsym(RTLD_DEFAULT, "FcConfigParseAndLoadFromMemory");
    if (!fn_fc_cur || !fn_fc_parse) return;
    if (fn_fc_init) (void)fn_fc_init();
    void* cfg = fn_fc_cur();
    if (!cfg) return;

    /* Strip bare ASCII Emoji-Keycap base characters ('#', '*', '0'..'9') from Color Emoji fonts
     * so Pango never hijacks ASCII digits, timestamps, IPs, or git SHAs into double-width color
     * bitmaps when "Noto Color Emoji" appears in the monospace fallback list. */
    static const char kFcEmojiAsciiStripXml[] =
        "<?xml version=\"1.0\"?>\n"
        "<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n"
        "<fontconfig>\n"
        "  <match target=\"font\">\n"
        "    <test name=\"family\" compare=\"contains\"><string>Color Emoji</string></test>\n"
        "    <edit name=\"charset\" mode=\"assign\">\n"
        "      <minus>\n"
        "        <name>charset</name>\n"
        "        <charset>\n"
        "          <int>0x23</int>\n"
        "          <int>0x2A</int>\n"
        "          <range><int>0x30</int><int>0x39</int></range>\n"
        "        </charset>\n"
        "      </minus>\n"
        "    </edit>\n"
        "  </match>\n"
        "</fontconfig>\n";

    if (fn_fc_parse(cfg, (const unsigned char*)kFcEmojiAsciiStripXml, 1) != 0) {
        pango_fm_set_def_fn fn_fm_set =
            (pango_fm_set_def_fn)dlsym(RTLD_DEFAULT, "pango_cairo_font_map_set_default");
        if (fn_fm_set) fn_fm_set(NULL);
    }
}
#endif

void kova_pal_ensure_mono_font_hygiene(void) {
#if defined(__linux__)
    (void)pthread_once(&g_mono_font_hygiene_once, apply_linux_mono_font_hygiene_once);
#endif
}

void kova_pal_graphics_free(void* ptr) {
    free(ptr);
}

#if !defined(_WIN32)
static bool read_all_fd(int fd, size_t sz, uint8_t** out_buf, size_t* out_len) {
    uint8_t* buf = (uint8_t*)malloc(sz);
    if (!buf) return false;
    size_t got = 0;
    while (got < sz) {
        ssize_t r = read(fd, buf + got, sz - got);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            free(buf);
            return false;
        }
        got += (size_t)r;
    }
    *out_buf = buf;
    *out_len = sz;
    return true;
}
#endif

static bool read_sandboxed_shm(const char* clean, size_t name_len, size_t max_bytes,
                               uint8_t** out_buf, size_t* out_len) {
    for (size_t i = 0; i < name_len; ++i) {
        if (clean[i] == '\\' || (i > 0 && clean[i] == '/')) return false;
    }
#if defined(_WIN32)
    const char* map_name = (clean[0] == '/') ? (clean + 1) : clean;
    if (!map_name[0]) return false;
    wchar_t wname[512];
    if (MultiByteToWideChar(CP_UTF8, 0, map_name, -1, wname, 512) <= 1) return false;
    HANDLE hmap = OpenFileMappingW(FILE_MAP_READ, FALSE, wname);
    if (!hmap) return false;
    void* view = MapViewOfFile(hmap, FILE_MAP_READ, 0, 0, 0);
    if (!view) { CloseHandle(hmap); return false; }
    MEMORY_BASIC_INFORMATION mbi;
    bool ok = false;
    if (VirtualQuery(view, &mbi, sizeof(mbi)) != 0 && mbi.RegionSize > 0 && mbi.RegionSize <= max_bytes) {
        uint8_t* buf = (uint8_t*)malloc(mbi.RegionSize);
        if (buf) {
            memcpy(buf, view, mbi.RegionSize);
            *out_buf = buf;
            *out_len = mbi.RegionSize;
            ok = true;
        }
    }
    UnmapViewOfFile(view);
    CloseHandle(hmap);
    return ok;
#else
    char shm_name[512];
    if (clean[0] == '/') {
        if (name_len >= sizeof(shm_name)) return false;
        memcpy(shm_name, clean, name_len + 1);
    } else {
        if (name_len + 2 >= sizeof(shm_name)) return false;
        shm_name[0] = '/';
        memcpy(shm_name + 1, clean, name_len + 1);
    }
    int fd = shm_open(shm_name, O_RDONLY, 0);
    if (fd < 0) return false;
    struct stat st;
    bool ok = (fstat(fd, &st) == 0 && st.st_size > 0 && (size_t)st.st_size <= max_bytes) &&
              read_all_fd(fd, (size_t)st.st_size, out_buf, out_len);
    close(fd);
    if (ok) (void)shm_unlink(shm_name);
    return ok;
#endif
}

bool kova_pal_read_sandboxed_transfer(
    uint8_t medium,
    const char* path_or_name,
    size_t name_len,
    size_t max_bytes,
    uint8_t** out_buf,
    size_t* out_len
) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (!path_or_name || name_len == 0 || name_len >= 2048 || max_bytes == 0 || !out_buf || !out_len) return false;
    if (memchr(path_or_name, '\0', name_len) != NULL) return false;

    char clean[2048];
    memcpy(clean, path_or_name, name_len);
    clean[name_len] = '\0';

    if (medium == (uint8_t)'s') {
        return read_sandboxed_shm(clean, name_len, max_bytes, out_buf, out_len);
    }
    if (medium != (uint8_t)'f' && medium != (uint8_t)'t') return false;

#if defined(_WIN32)
    wchar_t wpath[2048], temp_dir[1024], final_temp[1024], final_file[2048];
    if (MultiByteToWideChar(CP_UTF8, 0, clean, -1, wpath, 2048) <= 1) return false;
    DWORD temp_n = GetTempPathW(1024, temp_dir);
    if (temp_n == 0 || temp_n >= 1024) return false;
    HANDLE ht = CreateFileW(temp_dir, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (ht == INVALID_HANDLE_VALUE) return false;
    DWORD ft_n = GetFinalPathNameByHandleW(ht, final_temp, 1024, FILE_NAME_NORMALIZED);
    CloseHandle(ht);
    if (ft_n == 0 || ft_n >= 1024) return false;
    while (ft_n > 0 && (final_temp[ft_n - 1] == L'\\' || final_temp[ft_n - 1] == L'/')) final_temp[--ft_n] = L'\0';

    HANDLE hf = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (hf == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION fi;
    DWORD ff_n = GetFinalPathNameByHandleW(hf, final_file, 2048, FILE_NAME_NORMALIZED);
    bool valid = GetFileInformationByHandle(hf, &fi) &&
                 (fi.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0 &&
                 ff_n > ft_n && ff_n < 2048 &&
                 CompareStringOrdinal(final_file, (int)ft_n, final_temp, (int)ft_n, TRUE) == CSTR_EQUAL &&
                 (final_file[ft_n] == L'\\' || final_file[ft_n] == L'/');
    uint64_t fsz = valid ? (((uint64_t)fi.nFileSizeHigh << 32) | (uint64_t)fi.nFileSizeLow) : 0;
    if (!valid || fsz == 0 || fsz > (uint64_t)max_bytes) { CloseHandle(hf); return false; }

    uint8_t* buf = (uint8_t*)malloc((size_t)fsz);
    if (!buf) { CloseHandle(hf); return false; }
    size_t got = 0;
    while (got < (size_t)fsz) {
        DWORD chunk = (DWORD)(((size_t)fsz - got > 1048576u) ? 1048576u : ((size_t)fsz - got));
        DWORD rd = 0;
        if (!ReadFile(hf, buf + got, chunk, &rd, NULL) || rd == 0) {
            free(buf);
            CloseHandle(hf);
            return false;
        }
        got += (size_t)rd;
    }
    CloseHandle(hf);
    if (medium == (uint8_t)'t') (void)DeleteFileW(final_file);
    *out_buf = buf;
    *out_len = got;
    return true;
#else
    char resolved[PATH_MAX];
    if (!realpath(clean, resolved)) return false;
    bool in_sandbox = false;
    const char* allowed[4] = {"/tmp", "/var/tmp", "/dev/shm", getenv("TMPDIR")};
    for (int i = 0; i < 4; ++i) {
        if (!allowed[i] || !allowed[i][0]) continue;
        char base[PATH_MAX];
        if (!realpath(allowed[i], base)) continue;
        size_t blen = strlen(base);
        while (blen > 1 && base[blen - 1] == '/') base[--blen] = '\0';
        if (strncmp(resolved, base, blen) == 0 && resolved[blen] == '/') { in_sandbox = true; break; }
    }
    if (!in_sandbox) return false;
    int flags = O_RDONLY;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    int fd = open(resolved, flags);
    if (fd < 0) return false;
    struct stat st;
    bool ok = (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && (size_t)st.st_size <= max_bytes) &&
              read_all_fd(fd, (size_t)st.st_size, out_buf, out_len);
    close(fd);
    if (ok && medium == (uint8_t)'t') (void)unlink(resolved);
    return ok;
#endif
}
