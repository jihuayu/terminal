/* Ultra-thin C11 Native Desktop Window & Env/Exec Syscall PAL for kova-terminal.
 * Clock, sleep, file I/O, and dir-exists reuse kova-ui's sys_pal; all CLI parsing,
 * shell argv/path resolution, key/surrogate/selection/menu logic, wheel accumulation,
 * RGBA->BGRA swizzle, and VT/PTY event-loop logic live in Pure Kova.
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
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

extern int32_t kova_terminal_app_main(int32_t argc, const char* const* argv);
extern void kova_pal_sleep_ms(uint32_t ms);

typedef struct {
    uint32_t kind; /* 1=KEYDOWN 2=CHAR 3=WHEEL 4=LDOWN 5=MOVE 6=LUP 7=LDBLCLK 8=RUP 9=MDOWN */
    int32_t a, b;
    uint32_t c, d;
} kova_term_event_t;

typedef struct kova_term_window {
#if defined(_WIN32)
    HWND hwnd;
#endif
    uint32_t client_w, client_h, frame_w, frame_h, bg_rgb, ev_head, ev_tail;
    float dpi_scale, ime_x, ime_y, ime_w, ime_h;
    bool resize_pending, should_close, ime_preedit_dirty, mouse_track_active;
    uint8_t* bgra_pixels;
    size_t bgra_cap, ime_preedit_len, ime_commit_len;
    kova_term_event_t events[256];
    char ime_preedit[512];
    char ime_commit[1024];
} kova_term_window_t;

static size_t copy_cstr_bounded(const char* src, size_t len, char* dst, size_t cap) {
    if (dst && cap > 0) {
        size_t n = len < (cap - 1u) ? len : (cap - 1u);
        if (n > 0) memcpy(dst, src, n);
        dst[n] = '\0';
    }
    return len;
}

/* --- Thin OS Env & Executable Syscalls (not in kova-ui sys_pal) --- */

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
    if (need == 0) return copy_cstr_bounded("", 0, out_buf, buf_cap);
    if (out_buf && buf_cap > 0) {
        DWORD got = GetEnvironmentVariableA(name, out_buf, (DWORD)buf_cap);
        if (got >= buf_cap) out_buf[buf_cap - 1] = '\0';
    }
    return (size_t)(need - 1);
#else
    const char* v = getenv(name);
    return v ? copy_cstr_bounded(v, strlen(v), out_buf, buf_cap)
             : copy_cstr_bounded("", 0, out_buf, buf_cap);
#endif
}

bool kova_term_host_path_exec(const char* path) {
    if (!path || !path[0]) return false;
#if defined(_WIN32)
    DWORD attrs = GetFileAttributesA(path);
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) return true;
    char found[MAX_PATH];
    DWORD n = SearchPathA(NULL, path, NULL, MAX_PATH, found, NULL);
    return n > 0 && n < MAX_PATH;
#else
    return access(path, X_OK) == 0;
#endif
}

size_t kova_term_host_exe_dir(char* out_buf, size_t buf_cap) {
    char tmp[512] = {0};
#if defined(_WIN32)
    DWORD n = GetModuleFileNameA(NULL, tmp, (DWORD)sizeof(tmp));
    if (n > 0 && n < sizeof(tmp)) {
        char* s = strrchr(tmp, '\\');
        if (!s) s = strrchr(tmp, '/');
        if (s) *s = '\0';
    }
#elif defined(__APPLE__)
    uint32_t sz = (uint32_t)sizeof(tmp);
    if (_NSGetExecutablePath(tmp, &sz) == 0) {
        char* s = strrchr(tmp, '/');
        if (s) *s = '\0';
    }
#else
    ssize_t n = readlink("/proc/self/exe", tmp, sizeof(tmp) - 1);
    if (n > 0) {
        tmp[n] = '\0';
        char* s = strrchr(tmp, '/');
        if (s) *s = '\0';
    }
#endif
    return copy_cstr_bounded(tmp, strlen(tmp), out_buf, buf_cap);
}

/* --- Native Desktop Window, DPI, IMM32 IME, Context Menu & Message Pump --- */

#if defined(_WIN32)
static void push_ev(kova_term_window_t* win, uint32_t kind, int32_t a, int32_t b, uint32_t c, uint32_t d) {
    uint32_t next = (win->ev_tail + 1u) & 255u;
    if (next == win->ev_head) win->ev_head = (win->ev_head + 1u) & 255u;
    win->events[win->ev_tail] = (kova_term_event_t){kind, a, b, c, d};
    win->ev_tail = next;
}

static uint32_t win32_mods(void) {
    return ((GetKeyState(VK_SHIFT) & 0x8000) ? 1u : 0u) |
           ((GetKeyState(VK_CONTROL) & 0x8000) ? 2u : 0u) |
           ((GetKeyState(VK_MENU) & 0x8000) ? 4u : 0u);
}

static wchar_t* utf8_to_wide_alloc(const char* utf8) {
    if (!utf8) utf8 = "Kova Terminal";
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    wchar_t* out = (wchar_t*)calloc((size_t)(n > 0 ? n : 1), sizeof(wchar_t));
    if (out && n > 0) MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, n);
    return out;
}

static void blit_window_frame(kova_term_window_t* win, HDC hdc) {
    if (!win || !hdc) return;
    COLORREF bg = RGB((win->bg_rgb >> 16) & 0xffu, (win->bg_rgb >> 8) & 0xffu, win->bg_rgb & 0xffu);
    HBRUSH br = CreateSolidBrush(bg);
    if (!win->bgra_pixels || win->frame_w == 0 || win->frame_h == 0) {
        RECT rc; GetClientRect(win->hwnd, &rc); FillRect(hdc, &rc, br); DeleteObject(br); return;
    }
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = (LONG)win->frame_w; bmi.bmiHeader.biHeight = -(LONG)win->frame_h;
    bmi.bmiHeader.biPlanes = 1; bmi.bmiHeader.biBitCount = 32; bmi.bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(hdc, 0, 0, win->frame_w, win->frame_h, 0, 0, 0, win->frame_h,
                      win->bgra_pixels, &bmi, DIB_RGB_COLORS);
    if (win->client_w > win->frame_w) {
        RECT r = {(LONG)win->frame_w, 0, (LONG)win->client_w, (LONG)win->client_h}; FillRect(hdc, &r, br);
    }
    if (win->client_h > win->frame_h) {
        RECT b = {0, (LONG)win->frame_h, (LONG)win->client_w, (LONG)win->client_h}; FillRect(hdc, &b, br);
    }
    DeleteObject(br);
}

static void apply_win32_ime_caret(kova_term_window_t* win) {
    HIMC himc = (win && win->hwnd) ? ImmGetContext(win->hwnd) : NULL;
    if (!himc) return;
    LONG cx = (LONG)(win->ime_x + 0.5f), cy = (LONG)(win->ime_y + 0.5f);
    LONG cw = (LONG)(win->ime_w > 1.0f ? win->ime_w : 8.0f), ch = (LONG)(win->ime_h > 1.0f ? win->ime_h : 17.0f);
    COMPOSITIONFORM cf = {CFS_POINT, {cx, cy}, {0, 0, 0, 0}};
    CANDIDATEFORM cd = {0, CFS_EXCLUDE, {cx, cy + ch}, {cx, cy, cx + cw, cy + ch}};
    ImmSetCompositionWindow(himc, &cf); ImmSetCandidateWindow(himc, &cd); ImmReleaseContext(win->hwnd, himc);
}

static size_t query_ime_utf8(HIMC himc, DWORD idx, char* out, size_t cap) {
    LONG bytes = ImmGetCompositionStringW(himc, idx, NULL, 0);
    if (bytes <= 0) { out[0] = '\0'; return 0; }
    size_t wch = (size_t)bytes / sizeof(wchar_t);
    wchar_t* wb = (wchar_t*)calloc(wch + 1u, sizeof(wchar_t));
    if (!wb) return 0;
    ImmGetCompositionStringW(himc, idx, wb, (DWORD)bytes);
    int n = WideCharToMultiByte(CP_UTF8, 0, wb, (int)wch, out, (int)(cap - 1u), NULL, NULL);
    free(wb);
    if (n < 0) n = 0;
    out[n] = '\0';
    return (size_t)n;
}

static LRESULT CALLBACK kova_term_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    kova_term_window_t* win = (kova_term_window_t*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        win = (kova_term_window_t*)((const CREATESTRUCTW*)lp)->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)win);
        if (win) win->hwnd = hwnd;
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!win) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
        case WM_CLOSE: win->should_close = true; return 0;
        case WM_DESTROY: win->should_close = true; PostQuitMessage(0); return 0;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED && LOWORD(lp) > 0 && HIWORD(lp) > 0 &&
                (LOWORD(lp) != win->client_w || HIWORD(lp) != win->client_h)) {
                win->client_w = LOWORD(lp); win->client_h = HIWORD(lp); win->resize_pending = true;
            }
            return 0;
        case WM_DPICHANGED: {
            if (HIWORD(wp) >= 48u && HIWORD(wp) <= 960u) win->dpi_scale = (float)HIWORD(wp) / 96.0f;
            const RECT* r = (const RECT*)lp;
            if (r) SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                                SWP_NOZORDER | SWP_NOACTIVATE);
            win->resize_pending = true; return 0;
        }
        case WM_ERASEBKGND: if (win->bgra_pixels) return 1; break;
        case WM_PAINT: {
            PAINTSTRUCT ps; HDC hdc = BeginPaint(hwnd, &ps); blit_window_frame(win, hdc); EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            uint32_t m = win32_mods();
            push_ev(win, 1u, (int32_t)wp, 0, m, 0u);
            if (wp == VK_RETURN || wp == VK_TAB || wp == VK_ESCAPE || wp == VK_BACK ||
                (wp >= VK_PRIOR && wp <= VK_DOWN) ||
                ((m & 2u) && !(m & 4u) && ((wp >= 'A' && wp <= 'Z') || wp == VK_SPACE))) return 0;
            break;
        }
        case WM_CHAR: push_ev(win, 2u, (int32_t)(uint16_t)wp, 0, win32_mods(), 0u); return 0;
        case WM_IME_STARTCOMPOSITION: apply_win32_ime_caret(win); return 0;
        case WM_IME_COMPOSITION: {
            HIMC h = ImmGetContext(hwnd);
            if (h) {
                if (lp & GCS_COMPSTR) {
                    win->ime_preedit_len = query_ime_utf8(h, GCS_COMPSTR, win->ime_preedit, sizeof(win->ime_preedit));
                    win->ime_preedit_dirty = true;
                }
                if (lp & GCS_RESULTSTR) {
                    char tmp[512]; size_t rl = query_ime_utf8(h, GCS_RESULTSTR, tmp, sizeof(tmp));
                    if (rl > 0 && win->ime_commit_len + rl < sizeof(win->ime_commit)) {
                        memcpy(win->ime_commit + win->ime_commit_len, tmp, rl);
                        win->ime_commit_len += rl; win->ime_commit[win->ime_commit_len] = '\0';
                    }
                    win->ime_preedit[0] = '\0'; win->ime_preedit_len = 0; win->ime_preedit_dirty = true;
                }
                ImmReleaseContext(hwnd, h);
            }
            apply_win32_ime_caret(win); return 0;
        }
        case WM_IME_ENDCOMPOSITION:
            win->ime_preedit[0] = '\0'; win->ime_preedit_len = 0; win->ime_preedit_dirty = true; return 0;
        case WM_MOUSEWHEEL: {
            POINT pt = {(LONG)(int16_t)LOWORD(lp), (LONG)(int16_t)HIWORD(lp)};
            ScreenToClient(hwnd, &pt);
            push_ev(win, 3u, (int32_t)(int16_t)HIWORD(wp), (int32_t)pt.x, (uint32_t)(int32_t)pt.y, win32_mods());
            return 0;
        }
        case WM_LBUTTONDOWN:
            SetCapture(hwnd);
            push_ev(win, 4u, (int32_t)(int16_t)LOWORD(lp), (int32_t)(int16_t)HIWORD(lp), win32_mods(), 0u);
            return 0;
        case WM_MOUSEMOVE: {
            uint32_t m = win32_mods();
            if (GetCapture() == hwnd || (m & 2u) || win->mouse_track_active) {
                push_ev(win, 5u, (int32_t)(int16_t)LOWORD(lp), (int32_t)(int16_t)HIWORD(lp), m, 0u);
            }
            return 0;
        }
        case WM_LBUTTONUP:
            if (GetCapture() == hwnd) ReleaseCapture();
            push_ev(win, 6u, (int32_t)(int16_t)LOWORD(lp), (int32_t)(int16_t)HIWORD(lp), win32_mods(), 0u);
            return 0;
        case WM_LBUTTONDBLCLK:
            push_ev(win, 7u, (int32_t)(int16_t)LOWORD(lp), (int32_t)(int16_t)HIWORD(lp), win32_mods(), 0u);
            return 0;
        case WM_RBUTTONUP:
            push_ev(win, 8u, (int32_t)(int16_t)LOWORD(lp), (int32_t)(int16_t)HIWORD(lp), win32_mods(), 0u);
            return 0;
        case WM_MBUTTONDOWN:
            push_ev(win, 9u, (int32_t)(int16_t)LOWORD(lp), (int32_t)(int16_t)HIWORD(lp), win32_mods(), 0u);
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void attach_parent_console_if_cli(int argc, char** argv) {
    bool want_cli = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "--smoke") == 0 ||
            strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0 ||
            strcmp(argv[i], "--headless") == 0) {
            want_cli = true; break;
        }
    }
    if (!want_cli) return;
    HANDLE ho = GetStdHandle(STD_OUTPUT_HANDLE);
    if (ho && ho != INVALID_HANDLE_VALUE && GetFileType(ho) != FILE_TYPE_UNKNOWN) return;
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* fp = NULL;
        (void)freopen_s(&fp, "CONOUT$", "w", stdout);
        (void)freopen_s(&fp, "CONOUT$", "w", stderr);
    }
}
#endif

#if defined(_WIN32) || !defined(__APPLE__)
kova_term_window_t* kova_term_window_create(const char* title_utf8, uint32_t width_px, uint32_t height_px) {
    kova_term_window_t* win = (kova_term_window_t*)calloc(1, sizeof(kova_term_window_t));
    if (!win) return NULL;
    win->client_w = width_px > 64u ? width_px : 1024u;
    win->client_h = height_px > 64u ? height_px : 640u;
    win->dpi_scale = 1.0f; win->bg_rgb = 0x0d1117u;
#if defined(_WIN32)
    static bool init = false;
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (!init) {
        init = true;
        typedef BOOL(WINAPI* dpi_ctx_fn)(DPI_AWARENESS_CONTEXT);
        dpi_ctx_fn fn = u32 ? (dpi_ctx_fn)GetProcAddress(u32, "SetProcessDpiAwarenessContext") : NULL;
        if (fn) fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        WNDCLASSEXW wc = {sizeof(wc), CS_HREDRAW | CS_VREDRAW | CS_OWNDC | CS_DBLCLKS, kova_term_wndproc,
                          0, 0, GetModuleHandleW(NULL), NULL, LoadCursorW(NULL, MAKEINTRESOURCEW(32513)),
                          CreateSolidBrush(RGB(13, 17, 23)), NULL, L"KovaTerminalDesktopHostWindow", NULL};
        RegisterClassExW(&wc);
    }
    RECT rc = {0, 0, (LONG)win->client_w, (LONG)win->client_h};
    AdjustWindowRectEx(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0);
    wchar_t* wt = utf8_to_wide_alloc(title_utf8);
    HWND hwnd = CreateWindowExW(0, L"KovaTerminalDesktopHostWindow", wt ? wt : L"Kova Terminal",
                                WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                rc.right - rc.left, rc.bottom - rc.top, NULL, NULL,
                                GetModuleHandleW(NULL), win);
    free(wt);
    if (!hwnd) { free(win); return NULL; }
    win->hwnd = hwnd;
    typedef UINT(WINAPI* get_dpi_fn)(HWND);
    get_dpi_fn gfn = u32 ? (get_dpi_fn)GetProcAddress(u32, "GetDpiForWindow") : NULL;
    UINT dpi = gfn ? gfn(hwnd) : 96u;
    if (dpi >= 48u && dpi <= 960u) win->dpi_scale = (float)dpi / 96.0f;
    BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark))))
        DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
    if (GetClientRect(hwnd, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
        win->client_w = (uint32_t)(rc.right - rc.left); win->client_h = (uint32_t)(rc.bottom - rc.top);
    }
    ShowWindow(hwnd, SW_SHOW); UpdateWindow(hwnd);
#elif !defined(__APPLE__)
    (void)title_utf8;
#endif
    return win;
}

void kova_term_window_destroy(kova_term_window_t* win) {
    if (!win) return;
#if defined(_WIN32)
    if (win->hwnd) DestroyWindow(win->hwnd);
#endif
    free(win->bgra_pixels); free(win);
}

void kova_term_window_set_title(kova_term_window_t* win, const char* title_utf8) {
#if defined(_WIN32)
    if (win && win->hwnd && title_utf8 && title_utf8[0]) {
        wchar_t* wt = utf8_to_wide_alloc(title_utf8);
        if (wt) { SetWindowTextW(win->hwnd, wt); free(wt); }
    }
#else
    (void)win; (void)title_utf8;
#endif
}

void kova_term_window_set_mouse_tracking(kova_term_window_t* win, bool active) {
    if (win) win->mouse_track_active = active;
}

uint32_t kova_term_window_show_context_menu(kova_term_window_t* win, int32_t client_x, int32_t client_y,
                                            bool has_selection, bool scrolled_back) {
#if defined(_WIN32)
    if (!win || !win->hwnd) return 0u;
    HMENU menu = CreatePopupMenu();
    if (!menu) return 0u;
    AppendMenuW(menu, MF_STRING | (has_selection ? 0u : MF_GRAYED), 1u, L"Copy\tCtrl+Shift+C");
    AppendMenuW(menu, MF_STRING, 2u, L"Paste\tCtrl+Shift+V");
    AppendMenuW(menu, MF_SEPARATOR, 0u, NULL);
    AppendMenuW(menu, MF_STRING, 3u, L"Select All");
    AppendMenuW(menu, MF_STRING, 4u, L"Clear Screen\tCtrl+L");
    AppendMenuW(menu, MF_STRING | (scrolled_back ? 0u : MF_GRAYED), 5u, L"Scroll to Bottom");
    AppendMenuW(menu, MF_SEPARATOR, 0u, NULL);
    AppendMenuW(menu, MF_STRING, 6u, L"Toggle Vi Copy Mode\tCtrl+Shift+Space");
    AppendMenuW(menu, MF_STRING, 7u, L"Quick Hints\tCtrl+Shift+H");
    AppendMenuW(menu, MF_SEPARATOR, 0u, NULL);
    AppendMenuW(menu, MF_STRING, 8u, L"Close Window");
    POINT pt = {client_x, client_y};
    ClientToScreen(win->hwnd, &pt);
    SetForegroundWindow(win->hwnd);
    UINT cmd = (UINT)TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, win->hwnd, NULL);
    DestroyMenu(menu);
    return (uint32_t)cmd;
#else
    (void)win; (void)client_x; (void)client_y; (void)has_selection; (void)scrolled_back;
    return 0u;
#endif
}

bool kova_term_window_wait_events(kova_term_window_t* win, uint32_t timeout_ms) {
    if (!win) return false;
#if defined(_WIN32)
    MSG msg;
    for (int pass = 0; pass < 2; ++pass) {
        bool had = false;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            had = true;
            if (msg.message == WM_QUIT) { win->should_close = true; return false; }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if (pass == 0 && !had && !win->should_close && timeout_ms > 0u) {
            MsgWaitForMultipleObjectsEx(0, NULL, timeout_ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        } else break;
    }
#else
    if (timeout_ms > 0u) kova_pal_sleep_ms(timeout_ms);
#endif
    return !win->should_close;
}

bool kova_term_window_poll_resize(kova_term_window_t* win, uint32_t* w, uint32_t* h, float* dpi) {
    if (!win) return false;
    if (w) *w = win->client_w;
    if (h) *h = win->client_h;
    if (dpi) *dpi = win->dpi_scale;
    if (!win->resize_pending) return false;
    win->resize_pending = false;
    return true;
}

bool kova_term_window_poll_event(kova_term_window_t* win, kova_term_event_t* out_ev) {
    if (!win || !out_ev || win->ev_head == win->ev_tail) return false;
    *out_ev = win->events[win->ev_head];
    win->ev_head = (win->ev_head + 1u) & 255u;
    return true;
}

bool kova_term_window_present_bgra(kova_term_window_t* win, const uint8_t* bgra, uint32_t w, uint32_t h, uint32_t bg_rgb) {
    if (!win || !bgra || w == 0 || h == 0) return false;
    win->bg_rgb = bg_rgb & 0x00ffffffu;
    size_t bytes = (size_t)w * (size_t)h * 4u;
    if (bytes > win->bgra_cap) {
        uint8_t* nb = (uint8_t*)realloc(win->bgra_pixels, bytes);
        if (!nb) return false;
        win->bgra_pixels = nb; win->bgra_cap = bytes;
    }
    memcpy(win->bgra_pixels, bgra, bytes);
    win->frame_w = w; win->frame_h = h;
#if defined(_WIN32)
    if (win->hwnd) {
        HDC hdc = GetDC(win->hwnd);
        if (hdc) { blit_window_frame(win, hdc); ReleaseDC(win->hwnd, hdc); }
    }
#endif
    return true;
}

void kova_term_window_set_ime_caret_rect(kova_term_window_t* win, float x, float y, float w, float h) {
    if (!win) return;
    win->ime_x = x; win->ime_y = y; win->ime_w = w; win->ime_h = h;
#if defined(_WIN32)
    apply_win32_ime_caret(win);
#endif
}

bool kova_term_window_poll_ime(kova_term_window_t* win, bool is_commit, char* out, size_t cap, size_t* out_len) {
    if (!win) return false;
    if (!is_commit) {
        if (!win->ime_preedit_dirty) return false;
        win->ime_preedit_dirty = false;
        size_t len = copy_cstr_bounded(win->ime_preedit, win->ime_preedit_len, out, cap);
        if (out_len) *out_len = len;
        return true;
    }
    if (win->ime_commit_len == 0) return false;
    size_t cp = (out && cap > 0) ? (win->ime_commit_len < cap ? win->ime_commit_len : cap) : 0;
    if (cp > 0) memcpy(out, win->ime_commit, cp);
    if (out && cp < cap) out[cp] = '\0';
    win->ime_commit_len = 0; win->ime_commit[0] = '\0';
    if (out_len) *out_len = cp;
    return cp > 0;
}
#endif

int main(int argc, char** argv) {
#if defined(_WIN32)
    attach_parent_console_if_cli(argc, argv);
#endif
    return (int)kova_terminal_app_main((int32_t)argc, (const char* const*)argv);
}
