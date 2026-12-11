/* Ultra-thin C11 Desktop Window & Process Host PAL for kova-terminal (TERMINA-1).
 * Keeps all terminal logic, shell resolution, VT/PTY pumping, and frame-sync in Pure Kova
 * while providing a native OS window surface and zero-busy-wait event pump.
 */
#if defined(_WIN32)
#define _CRT_SECURE_NO_WARNINGS
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <dwmapi.h>
#include <imm.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

/* Exported Pure-Kova application entrypoint from cmd/kova_terminal/main.kova */
extern int32_t kova_terminal_app_main(int32_t argc, const char* const* argv);

typedef struct {
    uint32_t key_code;
    uint8_t modifiers;
} kova_term_key_event_t;

typedef struct kova_term_window {
#if defined(_WIN32)
    HWND hwnd;
    uint16_t high_surrogate;
#endif
    uint32_t client_w;
    uint32_t client_h;
    float dpi_scale;
    bool resize_pending;
    bool should_close;
    uint8_t* bgra_pixels;
    uint32_t frame_w;
    uint32_t frame_h;
    size_t bgra_cap;
    kova_term_key_event_t keys[256];
    uint32_t key_head;
    uint32_t key_tail;
    uint32_t bg_rgb;
    float ime_caret_x;
    float ime_caret_y;
    float ime_caret_w;
    float ime_caret_h;
    char ime_preedit[512];
    size_t ime_preedit_len;
    bool ime_preedit_dirty;
    char ime_commit[1024];
    size_t ime_commit_len;
    int32_t wheel_accum;
    int32_t pending_wheel_lines;
    int32_t wheel_x;
    int32_t wheel_y;
    bool click_pending;
    int32_t click_x;
    int32_t click_y;
} kova_term_window_t;

static bool str_contains_ci(const char* haystack, const char* needle) {
    if (!haystack || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char* p = haystack; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i]) {
            char a = p[i];
            char b = needle[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b) break;
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

/* --- CLI / C-string / Process / Clock Helpers --- */

const char* kova_term_host_arg_cstr(const char* const* argv, int32_t index) {
    if (!argv || index < 0) return NULL;
    return argv[index];
}

size_t kova_term_host_cstr_len(const char* s) {
    return s ? strlen(s) : 0;
}

bool kova_term_host_cstr_eq(const char* a, const char* b) {
    if (!a || !b) return false;
    return strcmp(a, b) == 0;
}

uint32_t kova_term_host_parse_u32(const char* s, uint32_t fallback) {
    if (!s || !s[0]) return fallback;
    char* end = NULL;
    unsigned long val = strtoul(s, &end, 10);
    if (!end || end == s || *end != '\0') return fallback;
    return (uint32_t)val;
}

bool kova_term_host_setenv(const char* name, const char* value) {
    if (!name || !value) return false;
#if defined(_WIN32)
    return SetEnvironmentVariableA(name, value) != 0;
#else
    return setenv(name, value, 1) == 0;
#endif
}

size_t kova_term_host_getenv_copy(const char* name, char* out_buf, size_t buf_cap) {
    if (!name) return 0;
#if defined(_WIN32)
    DWORD need = GetEnvironmentVariableA(name, NULL, 0);
    if (need == 0) {
        if (out_buf && buf_cap > 0) out_buf[0] = '\0';
        return 0;
    }
    if (out_buf && buf_cap > 0) {
        DWORD got = GetEnvironmentVariableA(name, out_buf, (DWORD)buf_cap);
        if (got >= buf_cap) {
            out_buf[buf_cap - 1] = '\0';
        }
    }
    return (size_t)(need - 1);
#else
    const char* v = getenv(name);
    if (!v) {
        if (out_buf && buf_cap > 0) out_buf[0] = '\0';
        return 0;
    }
    size_t len = strlen(v);
    if (out_buf && buf_cap > 0) {
        size_t copy = len < (buf_cap - 1) ? len : (buf_cap - 1);
        memcpy(out_buf, v, copy);
        out_buf[copy] = '\0';
    }
    return len;
#endif
}

bool kova_term_host_program_exists(const char* prog) {
    if (!prog || !prog[0]) return false;
#if defined(_WIN32)
    DWORD attrs = GetFileAttributesA(prog);
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return true;
    }
    char found[MAX_PATH];
    DWORD n = SearchPathA(NULL, prog, NULL, MAX_PATH, found, NULL);
    return n > 0 && n < MAX_PATH;
#else
    if (strchr(prog, '/') != NULL) {
        return access(prog, X_OK) == 0;
    }
    const char* path = getenv("PATH");
    if (!path) return false;
    const char* p = path;
    char candidate[1024];
    while (*p) {
        const char* colon = strchr(p, ':');
        size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
        if (dlen > 0 && dlen + 1 + strlen(prog) + 1 < sizeof(candidate)) {
            memcpy(candidate, p, dlen);
            candidate[dlen] = '/';
            strcpy(candidate + dlen + 1, prog);
            if (access(candidate, X_OK) == 0) return true;
        }
        if (!colon) break;
        p = colon + 1;
    }
    return false;
#endif
}

uint64_t kova_term_host_monotonic_ms(void) {
#if defined(_WIN32)
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000ull);
#endif
}

void kova_term_host_sleep_ms(uint32_t ms) {
#if defined(_WIN32)
    Sleep(ms);
#else
    if (ms > 0) {
        struct timespec req;
        req.tv_sec = (time_t)(ms / 1000u);
        req.tv_nsec = (long)((ms % 1000u) * 1000000u);
        nanosleep(&req, NULL);
    }
#endif
}

bool kova_term_host_write_file(const char* path, const uint8_t* data, size_t len) {
    if (!path || !path[0] || (!data && len > 0)) return false;
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    bool ok = (len == 0) || (fwrite(data, 1, len, f) == len);
    if (fclose(f) != 0) ok = false;
    return ok;
}

uint64_t kova_term_host_file_mtime_ns(const char* path) {
    if (!path || !path[0]) return 0;
#if defined(_WIN32)
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen <= 0) return 0;
    wchar_t* wpath = (wchar_t*)calloc((size_t)wlen, sizeof(wchar_t));
    if (!wpath) return 0;
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, wlen);
    WIN32_FILE_ATTRIBUTE_DATA fad;
    BOOL ok = GetFileAttributesExW(wpath, GetFileExInfoStandard, &fad);
    free(wpath);
    if (!ok || (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return 0;
    uint64_t ticks = ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) |
                     (uint64_t)fad.ftLastWriteTime.dwLowDateTime;
    uint64_t fsize = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
    /* Combine 100ns timestamp with low size bits so same-tick overwrites still trigger hot reload */
    return (ticks * 100ull) ^ (fsize << 1);
#else
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    uint64_t sec = (uint64_t)st.st_mtime;
#if defined(__APPLE__)
    uint64_t nsec = (uint64_t)st.st_mtimespec.tv_nsec;
#else
    uint64_t nsec = (uint64_t)st.st_mtim.tv_nsec;
#endif
    uint64_t fsize = (uint64_t)st.st_size;
    return (sec * 1000000000ull + nsec) ^ (fsize << 1);
#endif
}

size_t kova_term_host_read_file(const char* path, uint8_t* out_buf, size_t buf_cap) {
    if (!path || !path[0]) return 0;
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return 0;
    }
    long fsz = ftell(f);
    if (fsz <= 0) {
        fclose(f);
        return 0;
    }
    size_t total = (size_t)fsz;
    if (out_buf && buf_cap > 0) {
        if (fseek(f, 0, SEEK_SET) == 0) {
            size_t to_read = total < buf_cap ? total : buf_cap;
            size_t got = fread(out_buf, 1, to_read, f);
            total = got;
        } else {
            total = 0;
        }
    }
    fclose(f);
    return total;
}

bool kova_term_host_build_shell_argv(const char* shell,
                                     const char* cmd,
                                     uint32_t backend_kind,
                                     const char** out_argv,
                                     size_t max_ptrs) {
    if (!shell || !shell[0] || !out_argv || max_ptrs < 6) return false;
    size_t idx = 0;
    out_argv[idx++] = shell;
    if (cmd && cmd[0]) {
        if (backend_kind == 3u) {
            if (str_contains_ci(shell, "cmd")) {
                out_argv[idx++] = "/C";
                out_argv[idx++] = cmd;
            } else {
                out_argv[idx++] = "-NoLogo";
                out_argv[idx++] = "-NoProfile";
                out_argv[idx++] = "-Command";
                out_argv[idx++] = cmd;
            }
        } else {
            out_argv[idx++] = "-c";
            out_argv[idx++] = cmd;
        }
    } else if (backend_kind == 3u && str_contains_ci(shell, "pwsh")) {
        out_argv[idx++] = "-NoLogo";
    } else if (backend_kind == 3u && str_contains_ci(shell, "powershell")) {
        out_argv[idx++] = "-NoLogo";
    }
    out_argv[idx] = NULL;
    return true;
}

static bool dir_exists_c(const char* path) {
    if (!path || !path[0]) return false;
#if defined(_WIN32)
    DWORD attrs = GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

size_t kova_term_host_locate_shell_integration_dir(char* out_buf, size_t buf_cap) {
    char env_dir[512];
    if (kova_term_host_getenv_copy("KOVA_SHELL_INTEGRATION_DIR", env_dir, sizeof(env_dir)) > 0 &&
        dir_exists_c(env_dir)) {
        size_t len = strlen(env_dir);
        if (out_buf && buf_cap > 0) {
            size_t take = len < (buf_cap - 1) ? len : (buf_cap - 1);
            memcpy(out_buf, env_dir, take);
            out_buf[take] = '\0';
        }
        return len;
    }

    char exe_dir[512];
    exe_dir[0] = '\0';
#if defined(_WIN32)
    DWORD n = GetModuleFileNameA(NULL, exe_dir, (DWORD)sizeof(exe_dir));
    if (n > 0 && n < sizeof(exe_dir)) {
        char* slash = strrchr(exe_dir, '\\');
        if (!slash) slash = strrchr(exe_dir, '/');
        if (slash) *slash = '\0';
    }
#else
    ssize_t n = readlink("/proc/self/exe", exe_dir, sizeof(exe_dir) - 1);
    if (n > 0) {
        exe_dir[n] = '\0';
        char* slash = strrchr(exe_dir, '/');
        if (slash) *slash = '\0';
    }
#endif

    char cand[1024];
    const char* rels[3] = {
        "assets/shell-integration",
        "../assets/shell-integration",
        "../../assets/shell-integration",
    };
    for (int i = 0; i < 3; ++i) {
        if (exe_dir[0]) {
            snprintf(cand, sizeof(cand), "%s/%s", exe_dir, rels[i]);
            if (dir_exists_c(cand)) {
                size_t len = strlen(cand);
                if (out_buf && buf_cap > 0) {
                    size_t take = len < (buf_cap - 1) ? len : (buf_cap - 1);
                    memcpy(out_buf, cand, take);
                    out_buf[take] = '\0';
                }
                return len;
            }
        }
    }
    if (dir_exists_c("assets/shell-integration")) {
        const char* p = "assets/shell-integration";
        size_t len = strlen(p);
        if (out_buf && buf_cap > 0) {
            size_t take = len < (buf_cap - 1) ? len : (buf_cap - 1);
            memcpy(out_buf, p, take);
            out_buf[take] = '\0';
        }
        return len;
    }
    if (out_buf && buf_cap > 0) out_buf[0] = '\0';
    return 0;
}

bool kova_term_host_build_shell_argv_with_integration(const char* shell,
                                                      const char* cmd,
                                                      uint32_t backend_kind,
                                                      const char* arg1,
                                                      const char* arg2,
                                                      const char* arg3,
                                                      const char* arg4,
                                                      const char** out_argv,
                                                      size_t max_ptrs) {
    if (!shell || !shell[0] || !out_argv || max_ptrs < 8) return false;
    if (cmd && cmd[0]) {
        return kova_term_host_build_shell_argv(shell, cmd, backend_kind, out_argv, max_ptrs);
    }
    if ((arg1 && arg1[0]) || (arg2 && arg2[0]) || (arg3 && arg3[0]) || (arg4 && arg4[0])) {
        size_t idx = 0;
        out_argv[idx++] = shell;
        if (arg1 && arg1[0] && idx + 1 < max_ptrs) out_argv[idx++] = arg1;
        if (arg2 && arg2[0] && idx + 1 < max_ptrs) out_argv[idx++] = arg2;
        if (arg3 && arg3[0] && idx + 1 < max_ptrs) out_argv[idx++] = arg3;
        if (arg4 && arg4[0] && idx + 1 < max_ptrs) out_argv[idx++] = arg4;
        out_argv[idx] = NULL;
        return true;
    }
    return kova_term_host_build_shell_argv(shell, cmd, backend_kind, out_argv, max_ptrs);
}

/* --- Native Desktop Window Host --- */

static void push_key_event(kova_term_window_t* win, uint32_t key_code, uint8_t modifiers) {
    if (!win) return;
    uint32_t next = (win->key_tail + 1u) & 255u;
    if (next == win->key_head) {
        win->key_head = (win->key_head + 1u) & 255u;
    }
    win->keys[win->key_tail].key_code = key_code;
    win->keys[win->key_tail].modifiers = modifiers;
    win->key_tail = next;
}

#if defined(_WIN32)
static uint8_t query_win32_modifiers(void) {
    uint8_t mods = 0;
    if ((GetKeyState(VK_SHIFT) & 0x8000) != 0) mods |= 0x01u;
    if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) mods |= 0x02u;
    if ((GetKeyState(VK_MENU) & 0x8000) != 0) mods |= 0x04u;
    return mods;
}

static void enable_per_monitor_dpi_once(void) {
    static bool initialized = false;
    if (initialized) return;
    initialized = true;
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;
    typedef BOOL(WINAPI* set_dpi_ctx_fn)(DPI_AWARENESS_CONTEXT);
    set_dpi_ctx_fn fn = (set_dpi_ctx_fn)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
    if (fn) {
        fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
}

static float query_hwnd_dpi_scale(HWND hwnd) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        typedef UINT(WINAPI* get_dpi_fn)(HWND);
        get_dpi_fn fn = (get_dpi_fn)GetProcAddress(user32, "GetDpiForWindow");
        if (fn) {
            UINT dpi = fn(hwnd);
            if (dpi >= 48u && dpi <= 960u) {
                return (float)dpi / 96.0f;
            }
        }
    }
    return 1.0f;
}

static void blit_window_frame(kova_term_window_t* win, HDC hdc) {
    if (!win || !hdc) return;
    uint32_t bg = win->bg_rgb;
    COLORREF bg_cr = RGB((bg >> 16) & 0xffu, (bg >> 8) & 0xffu, bg & 0xffu);
    if (!win->bgra_pixels || win->frame_w == 0 || win->frame_h == 0) {
        RECT rc;
        GetClientRect(win->hwnd, &rc);
        HBRUSH br = CreateSolidBrush(bg_cr);
        FillRect(hdc, &rc, br);
        DeleteObject(br);
        return;
    }

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = (LONG)win->frame_w;
    bmi.bmiHeader.biHeight = -(LONG)win->frame_h; /* top-down DIB */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    SetDIBitsToDevice(hdc,
                      0,
                      0,
                      win->frame_w,
                      win->frame_h,
                      0,
                      0,
                      0,
                      win->frame_h,
                      win->bgra_pixels,
                      &bmi,
                      DIB_RGB_COLORS);

    if (win->client_w > win->frame_w || win->client_h > win->frame_h) {
        HBRUSH br = CreateSolidBrush(bg_cr);
        if (win->client_w > win->frame_w) {
            RECT right_gap = {(LONG)win->frame_w, 0, (LONG)win->client_w, (LONG)win->client_h};
            FillRect(hdc, &right_gap, br);
        }
        if (win->client_h > win->frame_h) {
            RECT bot_gap = {0, (LONG)win->frame_h, (LONG)win->client_w, (LONG)win->client_h};
            FillRect(hdc, &bot_gap, br);
        }
        DeleteObject(br);
    }
}

static void apply_win32_ime_caret_rect(kova_term_window_t* win) {
    if (!win || !win->hwnd) return;
    HIMC himc = ImmGetContext(win->hwnd);
    if (!himc) return;
    LONG cx = (LONG)(win->ime_caret_x + 0.5f);
    LONG cy = (LONG)(win->ime_caret_y + 0.5f);
    LONG cw = (LONG)(win->ime_caret_w > 1.0f ? win->ime_caret_w : 8.0f);
    LONG ch = (LONG)(win->ime_caret_h > 1.0f ? win->ime_caret_h : 17.0f);

    COMPOSITIONFORM cf;
    memset(&cf, 0, sizeof(cf));
    cf.dwStyle = CFS_POINT;
    cf.ptCurrentPos.x = cx;
    cf.ptCurrentPos.y = cy;
    ImmSetCompositionWindow(himc, &cf);

    CANDIDATEFORM cand;
    memset(&cand, 0, sizeof(cand));
    cand.dwIndex = 0;
    cand.dwStyle = CFS_EXCLUDE;
    cand.ptCurrentPos.x = cx;
    cand.ptCurrentPos.y = cy + ch;
    cand.rcArea.left = cx;
    cand.rcArea.top = cy;
    cand.rcArea.right = cx + cw;
    cand.rcArea.bottom = cy + ch;
    ImmSetCandidateWindow(himc, &cand);

    ImmReleaseContext(win->hwnd, himc);
}

static size_t query_win32_ime_utf8(HIMC himc, DWORD index, char* out_utf8, size_t cap) {
    if (!himc || !out_utf8 || cap == 0) return 0;
    LONG bytes = ImmGetCompositionStringW(himc, index, NULL, 0);
    if (bytes <= 0) {
        out_utf8[0] = '\0';
        return 0;
    }
    size_t wchars = (size_t)bytes / sizeof(wchar_t);
    wchar_t* wbuf = (wchar_t*)calloc(wchars + 1u, sizeof(wchar_t));
    if (!wbuf) return 0;
    ImmGetCompositionStringW(himc, index, wbuf, (DWORD)bytes);
    int need = WideCharToMultiByte(CP_UTF8, 0, wbuf, (int)wchars, out_utf8, (int)(cap - 1u), NULL, NULL);
    free(wbuf);
    if (need < 0) need = 0;
    out_utf8[need] = '\0';
    return (size_t)need;
}

static LRESULT CALLBACK kova_term_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    kova_term_window_t* win = (kova_term_window_t*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        const CREATESTRUCTW* cs = (const CREATESTRUCTW*)lp;
        win = (kova_term_window_t*)cs->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)win);
        if (win) win->hwnd = hwnd;
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!win) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    switch (msg) {
        case WM_CLOSE:
            win->should_close = true;
            return 0;
        case WM_DESTROY:
            win->should_close = true;
            PostQuitMessage(0);
            return 0;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                uint32_t nw = (uint32_t)LOWORD(lp);
                uint32_t nh = (uint32_t)HIWORD(lp);
                if (nw > 0 && nh > 0 && (nw != win->client_w || nh != win->client_h)) {
                    win->client_w = nw;
                    win->client_h = nh;
                    win->resize_pending = true;
                }
            }
            return 0;
        case WM_DPICHANGED: {
            UINT new_dpi = HIWORD(wp);
            if (new_dpi >= 48u && new_dpi <= 960u) {
                win->dpi_scale = (float)new_dpi / 96.0f;
            }
            const RECT* suggested = (const RECT*)lp;
            if (suggested) {
                SetWindowPos(hwnd,
                             NULL,
                             suggested->left,
                             suggested->top,
                             suggested->right - suggested->left,
                             suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            win->resize_pending = true;
            return 0;
        }
        case WM_ERASEBKGND:
            if (win->bgra_pixels != NULL) {
                return 1;
            }
            break;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            blit_window_frame(win, hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            uint8_t mods = query_win32_modifiers();
            bool ctrl = (mods & 0x02u) != 0;
            bool alt = (mods & 0x04u) != 0;
            switch (wp) {
                case VK_RETURN:
                    push_key_event(win, 0x110000u, mods);
                    return 0;
                case VK_TAB:
                    push_key_event(win, 0x110001u, mods);
                    return 0;
                case VK_ESCAPE:
                    push_key_event(win, 0x110002u, mods);
                    return 0;
                case VK_BACK:
                    push_key_event(win, 0x110003u, mods);
                    return 0;
                case VK_LEFT:
                    push_key_event(win, 0x11000au, mods);
                    return 0;
                case VK_RIGHT:
                    push_key_event(win, 0x11000bu, mods);
                    return 0;
                case VK_UP:
                    push_key_event(win, 0x11000cu, mods);
                    return 0;
                case VK_DOWN:
                    push_key_event(win, 0x11000du, mods);
                    return 0;
                case VK_PRIOR:
                    push_key_event(win, 0x11000eu, mods);
                    return 0;
                case VK_NEXT:
                    push_key_event(win, 0x11000fu, mods);
                    return 0;
                case VK_HOME:
                    push_key_event(win, 0x110010u, mods);
                    return 0;
                case VK_END:
                    push_key_event(win, 0x110011u, mods);
                    return 0;
                default:
                    if (ctrl && !alt && wp >= 'A' && wp <= 'Z') {
                        push_key_event(win, (uint32_t)('a' + (wp - 'A')), mods);
                        return 0;
                    }
                    break;
            }
            break;
        }
        case WM_CHAR: {
            uint16_t ch = (uint16_t)wp;
            if (ch >= 0xD800u && ch <= 0xDBFFu) {
                win->high_surrogate = ch;
                return 0;
            }
            uint32_t cp = ch;
            if (ch >= 0xDC00u && ch <= 0xDFFFu && win->high_surrogate != 0) {
                cp = 0x10000u + (((uint32_t)(win->high_surrogate - 0xD800u)) << 10) +
                     (uint32_t)(ch - 0xDC00u);
                win->high_surrogate = 0;
            } else {
                win->high_surrogate = 0;
            }
            /* Control chars (< 0x20) & DEL (0x7F) are handled in WM_KEYDOWN */
            if (cp >= 0x20u && cp != 0x7Fu) {
                uint8_t mods = query_win32_modifiers();
                /* Do not pass AltGr (Ctrl+Alt) as ESC-prefixed Alt */
                uint8_t char_mods = ((mods & 0x04u) && !(mods & 0x02u)) ? 0x04u : 0u;
                push_key_event(win, cp, char_mods);
            }
            return 0;
        }
        case WM_IME_STARTCOMPOSITION:
            apply_win32_ime_caret_rect(win);
            return 0;
        case WM_IME_COMPOSITION: {
            HIMC himc = ImmGetContext(hwnd);
            if (himc) {
                if ((lp & GCS_COMPSTR) != 0) {
                    win->ime_preedit_len =
                        query_win32_ime_utf8(himc, GCS_COMPSTR, win->ime_preedit, sizeof(win->ime_preedit));
                    win->ime_preedit_dirty = true;
                }
                if ((lp & GCS_RESULTSTR) != 0) {
                    char tmp[512];
                    size_t rlen = query_win32_ime_utf8(himc, GCS_RESULTSTR, tmp, sizeof(tmp));
                    if (rlen > 0 && win->ime_commit_len + rlen < sizeof(win->ime_commit)) {
                        memcpy(win->ime_commit + win->ime_commit_len, tmp, rlen);
                        win->ime_commit_len += rlen;
                        win->ime_commit[win->ime_commit_len] = '\0';
                    }
                    win->ime_preedit[0] = '\0';
                    win->ime_preedit_len = 0;
                    win->ime_preedit_dirty = true;
                }
                ImmReleaseContext(hwnd, himc);
            }
            apply_win32_ime_caret_rect(win);
            return 0;
        }
        case WM_IME_ENDCOMPOSITION:
            win->ime_preedit[0] = '\0';
            win->ime_preedit_len = 0;
            win->ime_preedit_dirty = true;
            return 0;
        case WM_MOUSEWHEEL: {
            int32_t delta = (int32_t)(int16_t)HIWORD(wp);
            win->wheel_accum += delta;
            /* 3 lines per standard 120-unit detent; accumulates sub-notch trackpad scrolls smoothly */
            while (win->wheel_accum >= 40) {
                win->pending_wheel_lines += 1;
                win->wheel_accum -= 40;
            }
            while (win->wheel_accum <= -40) {
                win->pending_wheel_lines -= 1;
                win->wheel_accum += 40;
            }
            POINT pt;
            pt.x = (LONG)(int16_t)LOWORD(lp);
            pt.y = (LONG)(int16_t)HIWORD(lp);
            ScreenToClient(hwnd, &pt);
            win->wheel_x = (int32_t)pt.x;
            win->wheel_y = (int32_t)pt.y;
            return 0;
        }
        case WM_LBUTTONDOWN: {
            win->click_x = (int32_t)(int16_t)LOWORD(lp);
            win->click_y = (int32_t)(int16_t)HIWORD(lp);
            win->click_pending = true;
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static wchar_t* utf8_to_wide_alloc(const char* utf8) {
    if (!utf8) utf8 = "Kova Terminal";
    int need = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (need <= 0) need = 1;
    wchar_t* out = (wchar_t*)calloc((size_t)need, sizeof(wchar_t));
    if (!out) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, need);
    return out;
}
#endif

kova_term_window_t* kova_term_window_create(const char* title_utf8, uint32_t width_px, uint32_t height_px) {
    kova_term_window_t* win = (kova_term_window_t*)calloc(1, sizeof(kova_term_window_t));
    if (!win) return NULL;
    win->client_w = width_px > 64u ? width_px : 1024u;
    win->client_h = height_px > 64u ? height_px : 640u;
    win->dpi_scale = 1.0f;
    win->bg_rgb = 0x0d1117u;

#if defined(_WIN32)
    enable_per_monitor_dpi_once();
    HINSTANCE hinst = GetModuleHandleW(NULL);
    const wchar_t* cls_name = L"KovaTerminalDesktopHostWindow";
    static bool class_registered = false;
    if (!class_registered) {
        WNDCLASSEXW wc;
        memset(&wc, 0, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
        wc.lpfnWndProc = kova_term_wndproc;
        wc.hInstance = hinst;
        wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32513));
        wc.hbrBackground = CreateSolidBrush(RGB(13, 17, 23));
        wc.lpszClassName = cls_name;
        if (RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            class_registered = true;
        }
    }

    RECT rc = {0, 0, (LONG)win->client_w, (LONG)win->client_h};
    DWORD style = WS_OVERLAPPEDWINDOW;
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    wchar_t* wtitle = utf8_to_wide_alloc(title_utf8);
    HWND hwnd = CreateWindowExW(0,
                                cls_name,
                                wtitle ? wtitle : L"Kova Terminal",
                                style,
                                CW_USEDEFAULT,
                                CW_USEDEFAULT,
                                rc.right - rc.left,
                                rc.bottom - rc.top,
                                NULL,
                                NULL,
                                hinst,
                                win);
    free(wtitle);
    if (!hwnd) {
        free(win);
        return NULL;
    }
    win->hwnd = hwnd;
    win->dpi_scale = query_hwnd_dpi_scale(hwnd);
    BOOL dark_mode = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &dark_mode, sizeof(dark_mode)))) {
        DwmSetWindowAttribute(hwnd, 19, &dark_mode, sizeof(dark_mode));
    }
    RECT client_rc;
    if (GetClientRect(hwnd, &client_rc)) {
        uint32_t cw = (uint32_t)(client_rc.right - client_rc.left);
        uint32_t ch = (uint32_t)(client_rc.bottom - client_rc.top);
        if (cw > 0 && ch > 0) {
            win->client_w = cw;
            win->client_h = ch;
        }
    }
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
#else
    (void)title_utf8;
#endif
    return win;
}

void kova_term_window_destroy(kova_term_window_t* win) {
    if (!win) return;
#if defined(_WIN32)
    if (win->hwnd) {
        DestroyWindow(win->hwnd);
        win->hwnd = NULL;
    }
#endif
    free(win->bgra_pixels);
    free(win);
}

void kova_term_window_set_title(kova_term_window_t* win, const char* title_utf8) {
    if (!win || !title_utf8 || !title_utf8[0]) return;
#if defined(_WIN32)
    if (win->hwnd) {
        wchar_t* wtitle = utf8_to_wide_alloc(title_utf8);
        if (wtitle) {
            SetWindowTextW(win->hwnd, wtitle);
            free(wtitle);
        }
    }
#else
    (void)title_utf8;
#endif
}

bool kova_term_window_should_close(const kova_term_window_t* win) {
    return !win || win->should_close;
}

bool kova_term_window_wait_events(kova_term_window_t* win, uint32_t timeout_ms) {
    if (!win) return false;
#if defined(_WIN32)
    MSG msg;
    bool had_msg = false;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        had_msg = true;
        if (msg.message == WM_QUIT) {
            win->should_close = true;
            return false;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (!had_msg && !win->should_close && timeout_ms > 0u) {
        MsgWaitForMultipleObjectsEx(0, NULL, timeout_ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                win->should_close = true;
                return false;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return !win->should_close;
#else
    if (timeout_ms > 0u) {
        kova_term_host_sleep_ms(timeout_ms);
    }
    return !win->should_close;
#endif
}

bool kova_term_window_poll_resize(kova_term_window_t* win,
                                  uint32_t* out_w_px,
                                  uint32_t* out_h_px,
                                  float* out_dpi_scale) {
    if (!win) return false;
    if (out_w_px) *out_w_px = win->client_w;
    if (out_h_px) *out_h_px = win->client_h;
    if (out_dpi_scale) *out_dpi_scale = win->dpi_scale;
    if (!win->resize_pending) return false;
    win->resize_pending = false;
    return true;
}

bool kova_term_window_poll_key(kova_term_window_t* win,
                               uint32_t* out_key_code,
                               uint8_t* out_modifiers) {
    if (!win || win->key_head == win->key_tail) return false;
    kova_term_key_event_t ev = win->keys[win->key_head];
    win->key_head = (win->key_head + 1u) & 255u;
    if (out_key_code) *out_key_code = ev.key_code;
    if (out_modifiers) *out_modifiers = ev.modifiers;
    return true;
}

bool kova_term_window_poll_wheel(kova_term_window_t* win,
                                 int32_t* out_delta_lines,
                                 int32_t* out_x,
                                 int32_t* out_y) {
    if (!win || win->pending_wheel_lines == 0) return false;
    if (out_delta_lines) *out_delta_lines = win->pending_wheel_lines;
    if (out_x) *out_x = win->wheel_x;
    if (out_y) *out_y = win->wheel_y;
    win->pending_wheel_lines = 0;
    return true;
}

bool kova_term_window_poll_click(kova_term_window_t* win,
                                 int32_t* out_x,
                                 int32_t* out_y) {
    if (!win || !win->click_pending) return false;
    win->click_pending = false;
    if (out_x) *out_x = win->click_x;
    if (out_y) *out_y = win->click_y;
    return true;
}

bool kova_term_window_present_rgba(kova_term_window_t* win,
                                   const uint8_t* rgba_pixels,
                                   uint32_t width_px,
                                   uint32_t height_px) {
    if (!win || !rgba_pixels || width_px == 0 || height_px == 0) return false;
    size_t pixel_count = (size_t)width_px * (size_t)height_px;
    size_t bytes = pixel_count * 4u;
    if (bytes > win->bgra_cap) {
        uint8_t* nb = (uint8_t*)realloc(win->bgra_pixels, bytes);
        if (!nb) return false;
        win->bgra_pixels = nb;
        win->bgra_cap = bytes;
    }
    /* Convert RGBA8 -> BGRA8 for Win32 32-bit BI_RGB DIB */
    for (size_t i = 0; i < pixel_count; ++i) {
        const size_t off = i * 4u;
        win->bgra_pixels[off + 0] = rgba_pixels[off + 2]; /* B */
        win->bgra_pixels[off + 1] = rgba_pixels[off + 1]; /* G */
        win->bgra_pixels[off + 2] = rgba_pixels[off + 0]; /* R */
        win->bgra_pixels[off + 3] = rgba_pixels[off + 3]; /* A */
    }
    win->frame_w = width_px;
    win->frame_h = height_px;
#if defined(_WIN32)
    if (win->hwnd) {
        HDC hdc = GetDC(win->hwnd);
        if (hdc) {
            blit_window_frame(win, hdc);
            ReleaseDC(win->hwnd, hdc);
        }
    }
#endif
    return true;
}

void kova_term_window_set_bg_rgb(kova_term_window_t* win, uint32_t bg_rgb) {
    if (!win) return;
    win->bg_rgb = bg_rgb & 0x00ffffffu;
}

void kova_term_window_set_ime_caret_rect(kova_term_window_t* win,
                                         float x,
                                         float y,
                                         float w,
                                         float h) {
    if (!win) return;
    win->ime_caret_x = x;
    win->ime_caret_y = y;
    win->ime_caret_w = w;
    win->ime_caret_h = h;
#if defined(_WIN32)
    apply_win32_ime_caret_rect(win);
#endif
}

bool kova_term_window_poll_ime_preedit(kova_term_window_t* win,
                                       char* out_utf8,
                                       size_t buf_cap,
                                       size_t* out_len) {
    if (!win || !win->ime_preedit_dirty) return false;
    win->ime_preedit_dirty = false;
    size_t len = win->ime_preedit_len;
    if (out_utf8 && buf_cap > 0) {
        size_t copy = len < (buf_cap - 1u) ? len : (buf_cap - 1u);
        if (copy > 0) memcpy(out_utf8, win->ime_preedit, copy);
        out_utf8[copy] = '\0';
    }
    if (out_len) *out_len = len;
    return true;
}

size_t kova_term_window_poll_ime_commit(kova_term_window_t* win,
                                        char* out_utf8,
                                        size_t buf_cap) {
    if (!win || win->ime_commit_len == 0) return 0;
    size_t len = win->ime_commit_len;
    if (out_utf8 && buf_cap > 0) {
        size_t copy = len < buf_cap ? len : buf_cap;
        memcpy(out_utf8, win->ime_commit, copy);
        if (copy < buf_cap) out_utf8[copy] = '\0';
        win->ime_commit_len = 0;
        win->ime_commit[0] = '\0';
        return copy;
    }
    return len;
}

int main(int argc, char** argv) {
    return (int)kova_terminal_app_main((int32_t)argc, (const char* const*)argv);
}
