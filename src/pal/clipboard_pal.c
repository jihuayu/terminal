#if defined(_WIN32) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "kova/pal/kova_clipboard_pal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t* g_mem_clip = NULL;
static size_t g_mem_clip_len = 0;

static bool mem_clip_set(const uint8_t* utf8, size_t len) {
    uint8_t* next = NULL;
    if (len > 0) {
        if (!utf8) return false;
        next = (uint8_t*)malloc(len);
        if (!next) return false;
        memcpy(next, utf8, len);
    }
    free(g_mem_clip);
    g_mem_clip = next;
    g_mem_clip_len = len;
    return true;
}

static int64_t mem_clip_get(uint8_t* out_buf, size_t buf_cap) {
    if (out_buf && buf_cap > 0 && g_mem_clip && g_mem_clip_len > 0) {
        size_t copy_n = g_mem_clip_len < buf_cap ? g_mem_clip_len : buf_cap;
        memcpy(out_buf, g_mem_clip, copy_n);
    }
    return (int64_t)g_mem_clip_len;
}

static bool use_memory_only(void) {
    const char* env = getenv("KOVA_CLIPBOARD_MEMORY_ONLY");
    return env && env[0] == '1';
}

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

typedef BOOL(WINAPI* pfn_OpenClipboard_t)(HWND);
typedef BOOL(WINAPI* pfn_CloseClipboard_t)(void);
typedef BOOL(WINAPI* pfn_EmptyClipboard_t)(void);
typedef HANDLE(WINAPI* pfn_SetClipboardData_t)(UINT, HANDLE);
typedef HANDLE(WINAPI* pfn_GetClipboardData_t)(UINT);
typedef BOOL(WINAPI* pfn_IsClipboardFormatAvailable_t)(UINT);
typedef HGLOBAL(WINAPI* pfn_GlobalAlloc_t)(UINT, SIZE_T);
typedef LPVOID(WINAPI* pfn_GlobalLock_t)(HGLOBAL);
typedef BOOL(WINAPI* pfn_GlobalUnlock_t)(HGLOBAL);
typedef HGLOBAL(WINAPI* pfn_GlobalFree_t)(HGLOBAL);

typedef struct {
    bool initialized;
    bool ok;
    pfn_OpenClipboard_t open_cb;
    pfn_CloseClipboard_t close_cb;
    pfn_EmptyClipboard_t empty_cb;
    pfn_SetClipboardData_t set_cb;
    pfn_GetClipboardData_t get_cb;
    pfn_IsClipboardFormatAvailable_t has_fmt;
    pfn_GlobalAlloc_t g_alloc;
    pfn_GlobalLock_t g_lock;
    pfn_GlobalUnlock_t g_unlock;
    pfn_GlobalFree_t g_free;
} win32_clip_api_t;

static win32_clip_api_t g_w32;

static bool win32_clip_load(void) {
    if (g_w32.initialized) return g_w32.ok;
    g_w32.initialized = true;
    HMODULE u32 = LoadLibraryW(L"user32.dll");
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (!u32 || !k32) return false;
    g_w32.open_cb = (pfn_OpenClipboard_t)(void*)GetProcAddress(u32, "OpenClipboard");
    g_w32.close_cb = (pfn_CloseClipboard_t)(void*)GetProcAddress(u32, "CloseClipboard");
    g_w32.empty_cb = (pfn_EmptyClipboard_t)(void*)GetProcAddress(u32, "EmptyClipboard");
    g_w32.set_cb = (pfn_SetClipboardData_t)(void*)GetProcAddress(u32, "SetClipboardData");
    g_w32.get_cb = (pfn_GetClipboardData_t)(void*)GetProcAddress(u32, "GetClipboardData");
    g_w32.has_fmt = (pfn_IsClipboardFormatAvailable_t)(void*)GetProcAddress(u32, "IsClipboardFormatAvailable");
    g_w32.g_alloc = (pfn_GlobalAlloc_t)(void*)GetProcAddress(k32, "GlobalAlloc");
    g_w32.g_lock = (pfn_GlobalLock_t)(void*)GetProcAddress(k32, "GlobalLock");
    g_w32.g_unlock = (pfn_GlobalUnlock_t)(void*)GetProcAddress(k32, "GlobalUnlock");
    g_w32.g_free = (pfn_GlobalFree_t)(void*)GetProcAddress(k32, "GlobalFree");
    g_w32.ok = g_w32.open_cb && g_w32.close_cb && g_w32.empty_cb && g_w32.set_cb &&
               g_w32.get_cb && g_w32.has_fmt && g_w32.g_alloc && g_w32.g_lock &&
               g_w32.g_unlock && g_w32.g_free;
    return g_w32.ok;
}

static bool win32_open_retry(void) {
    for (int i = 0; i < 6; ++i) {
        if (g_w32.open_cb(NULL)) return true;
        Sleep(2);
    }
    return false;
}

uint32_t kova_pal_clipboard_backend_kind(void) {
    if (use_memory_only()) return 0u;
    return win32_clip_load() ? 3u : 0u;
}

bool kova_pal_clipboard_set_utf8(const uint8_t* utf8, size_t len) {
    if (use_memory_only() || !win32_clip_load()) return mem_clip_set(utf8, len);
    int wchars = 1;
    if (len > 0) {
        if (!utf8) return false;
        wchars = MultiByteToWideChar(CP_UTF8, 0, (const char*)utf8, (int)len, NULL, 0);
        if (wchars <= 0) return false;
        wchars += 1;
    }
    HGLOBAL hmem = g_w32.g_alloc(GMEM_MOVEABLE, (SIZE_T)wchars * sizeof(wchar_t));
    if (!hmem) return false;
    wchar_t* dst = (wchar_t*)g_w32.g_lock(hmem);
    if (!dst) { g_w32.g_free(hmem); return false; }
    if (len > 0) {
        int written = MultiByteToWideChar(CP_UTF8, 0, (const char*)utf8, (int)len, dst, wchars - 1);
        dst[written > 0 ? written : 0] = L'\0';
    } else {
        dst[0] = L'\0';
    }
    g_w32.g_unlock(hmem);
    if (!win32_open_retry()) {
        g_w32.g_free(hmem);
        return mem_clip_set(utf8, len);
    }
    g_w32.empty_cb();
    if (!g_w32.set_cb(CF_UNICODETEXT, hmem)) {
        g_w32.close_cb();
        g_w32.g_free(hmem);
        return mem_clip_set(utf8, len);
    }
    g_w32.close_cb();
    return true;
}

int64_t kova_pal_clipboard_get_utf8(uint8_t* out_buf, size_t buf_cap) {
    if (use_memory_only() || !win32_clip_load()) return mem_clip_get(out_buf, buf_cap);
    if (!win32_open_retry()) return mem_clip_get(out_buf, buf_cap);
    if (!g_w32.has_fmt(CF_UNICODETEXT)) {
        g_w32.close_cb();
        return 0;
    }
    HANDLE hdata = g_w32.get_cb(CF_UNICODETEXT);
    if (!hdata) { g_w32.close_cb(); return 0; }
    const wchar_t* wsrc = (const wchar_t*)g_w32.g_lock((HGLOBAL)hdata);
    if (!wsrc) { g_w32.close_cb(); return 0; }
    size_t wlen = 0;
    while (wsrc[wlen] != L'\0') ++wlen;
    if (wlen == 0) {
        g_w32.g_unlock((HGLOBAL)hdata);
        g_w32.close_cb();
        return 0;
    }
    int need = WideCharToMultiByte(CP_UTF8, 0, wsrc, (int)wlen, NULL, 0, NULL, NULL);
    if (need <= 0) {
        g_w32.g_unlock((HGLOBAL)hdata);
        g_w32.close_cb();
        return 0;
    }
    if (out_buf && buf_cap > 0) {
        if ((size_t)need <= buf_cap) {
            (void)WideCharToMultiByte(CP_UTF8, 0, wsrc, (int)wlen, (char*)out_buf, (int)buf_cap, NULL, NULL);
        } else {
            char* tmp = (char*)malloc((size_t)need);
            if (tmp) {
                (void)WideCharToMultiByte(CP_UTF8, 0, wsrc, (int)wlen, tmp, need, NULL, NULL);
                memcpy(out_buf, tmp, buf_cap);
                free(tmp);
            }
        }
    }
    g_w32.g_unlock((HGLOBAL)hdata);
    g_w32.close_cb();
    return (int64_t)need;
}

#else
static const char* posix_copy_cmd(void) {
#if defined(__APPLE__)
    return "pbcopy";
#else
    if (getenv("WAYLAND_DISPLAY")) return "wl-copy";
    if (getenv("DISPLAY")) return "xclip -selection clipboard";
    return NULL;
#endif
}

static const char* posix_paste_cmd(void) {
#if defined(__APPLE__)
    return "pbpaste";
#else
    if (getenv("WAYLAND_DISPLAY")) return "wl-paste -n";
    if (getenv("DISPLAY")) return "xclip -selection clipboard -o";
    return NULL;
#endif
}

uint32_t kova_pal_clipboard_backend_kind(void) {
    if (use_memory_only()) return 0u;
#if defined(__APPLE__)
    return 2u;
#else
    return posix_copy_cmd() ? 1u : 0u;
#endif
}

bool kova_pal_clipboard_set_utf8(const uint8_t* utf8, size_t len) {
    const char* cmd = use_memory_only() ? NULL : posix_copy_cmd();
    if (!cmd) return mem_clip_set(utf8, len);
    FILE* fp = popen(cmd, "w");
    if (!fp) return mem_clip_set(utf8, len);
    bool ok = (len == 0) || (utf8 && fwrite(utf8, 1, len, fp) == len);
    int rc = pclose(fp);
    if (!ok || rc != 0) return mem_clip_set(utf8, len);
    return true;
}

int64_t kova_pal_clipboard_get_utf8(uint8_t* out_buf, size_t buf_cap) {
    const char* cmd = use_memory_only() ? NULL : posix_paste_cmd();
    if (!cmd) return mem_clip_get(out_buf, buf_cap);
    FILE* fp = popen(cmd, "r");
    if (!fp) return mem_clip_get(out_buf, buf_cap);
    size_t cap = 4096, len = 0;
    uint8_t* buf = (uint8_t*)malloc(cap);
    if (!buf) { pclose(fp); return -1; }
    for (;;) {
        if (len + 4096 > cap) {
            cap *= 2;
            uint8_t* nb = (uint8_t*)realloc(buf, cap);
            if (!nb) { free(buf); pclose(fp); return -1; }
            buf = nb;
        }
        size_t got = fread(buf + len, 1, 4096, fp);
        len += got;
        if (got == 0) break;
    }
    int rc = pclose(fp);
    if (rc != 0) { free(buf); return mem_clip_get(out_buf, buf_cap); }
    if (out_buf && buf_cap > 0 && len > 0) {
        size_t copy_n = len < buf_cap ? len : buf_cap;
        memcpy(out_buf, buf, copy_n);
    }
    free(buf);
    return (int64_t)len;
}
#endif
