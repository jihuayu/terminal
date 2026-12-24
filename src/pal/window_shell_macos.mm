/*
 * Layer 4 macOS Bridge over `deps/kova-ui`'s Real `MacOsNativeHost` + `kova_scene` + `GpuViewHost`.
 *
 * ZERO hand-rolled NSWindow / NSView / <NSTextInputClient> classes, ZERO CoreGraphics drawing,
 * ZERO CoreText font rasterization!
 *   - Window lifecycle, AppKit view tree, Accessibility, and `<NSTextInputClient>` IME are
 *     owned 100% by `kova::ui_host::MacOsNativeHost` (`deps/kova-ui/src/ui_host/macos/macos_host.mm`).
 *   - Terminal framebuffer presentation mounts directly onto `MacOsNativeHost::set_gpu_view`
 *     using double-buffered `IOSurfaceRef` + `kova::ui_host::macos_gpu_surface` + `CADisplayLink`
 *     with ARM64 NEON SIMD dirty-band `RGBA8 -> BGRA8` swizzle.
 *   - A scoped local `NSEvent` monitor bridges raw keydown/mouse/wheel events not yet exposed
 *     by `MacOsNativeHost::next_desktop_event()`.
 */

#import <Cocoa/Cocoa.h>
#import <IOSurface/IOSurface.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include "kova/pal/kova_window_shell.h"
#include "kova/ui_host/macos_host.hpp"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include <algorithm>
#include <atomic>
#include <limits.h>
#include <math.h>
#include <memory>
#include <mutex>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

using kova::ui::FrameArena;
using kova::ui::GpuRenderer;
using kova::ui::GpuSurface;
using kova::ui::GpuViewHost;
using kova::ui::GpuViewport;
using kova::ui::NodeId;
using kova::ui::PrimitiveKind;
using kova::ui::Role;
using kova::ui::TextInputClient;
using kova::ui::TextPoint;
using kova::ui::TextSelection;
using kova::ui::Utf16Range;
using kova::ui_host::MacOsActivationPolicy;
using kova::ui_host::MacOsDesktopEvent;
using kova::ui_host::MacOsEventKind;
using kova::ui_host::MacOsHostOptions;
using kova::ui_host::MacOsNativeHost;

namespace {

constexpr NodeId kNodeTerminalCanvas = 1;
constexpr NodeId kNodeTitlebar = 10;
constexpr NodeId kNodeTabPill = 11;
constexpr NodeId kNodeTabText = 12;
constexpr NodeId kNodeModeBadge = 13;
constexpr NodeId kNodeModeText = 14;
constexpr NodeId kNodeBtnPalette = 15;
constexpr NodeId kNodeBtnPaletteText = 16;
constexpr NodeId kNodeBtnDrawer = 17;
constexpr NodeId kNodeBtnDrawerText = 18;
constexpr NodeId kNodeBtnTheme = 19;
constexpr NodeId kNodeBtnThemeText = 20;
constexpr NodeId kNodeDrawer = 30;
constexpr NodeId kNodeDrawerTitle = 31;
constexpr NodeId kNodeDrawerBody = 32;
constexpr NodeId kNodePaletteBackdrop = 40;
constexpr NodeId kNodePaletteDialog = 41;
constexpr NodeId kNodePaletteHeader = 42;
constexpr NodeId kNodePaletteRowBase = 43; /* 43..47 rows, 48..52 labels */
constexpr NodeId kNodePaletteLblBase = 48;
constexpr uint32_t kEvCap = 512;

struct EvRing {
    kova_win_event_c_t items[kEvCap] = {};
    uint32_t head = 0;
    uint32_t tail = 0;
    void push(const kova_win_event_c_t& ev) {
        uint32_t next = (head + 1u) % kEvCap;
        if (next == tail) tail = (tail + 1u) % kEvCap;
        items[head] = ev;
        head = next;
    }
    bool pop(kova_win_event_c_t* out) {
        if (head == tail) return false;
        *out = items[tail];
        tail = (tail + 1u) % kEvCap;
        return true;
    }
};

size_t clamp_utf8_len(const char* s, size_t n, size_t cap) {
    if (n <= cap) return n;
    size_t len = cap;
    while (len > 0 && ((uint8_t)s[len] & 0xc0u) == 0x80u) len--;
    return len;
}

/* Guarantees valid UTF-8 and bounded byte length so apple_common::copy_string & FrameArena never throw. */
std::string sanitize_utf8(const uint8_t* data, size_t len, size_t max_bytes) {
    if (!data || len == 0 || max_bytes == 0) return {};
    const size_t limit = std::min(len, max_bytes);
    std::string out;
    out.reserve(limit);
    size_t i = 0;
    while (i < limit) {
        const uint8_t b0 = data[i];
        if (b0 < 0x80u) {
            out.push_back(static_cast<char>(b0));
            i += 1;
        } else if ((b0 & 0xe0u) == 0xc0u && b0 >= 0xc2u && i + 1 < limit &&
                   (data[i + 1] & 0xc0u) == 0x80u) {
            out.append(reinterpret_cast<const char*>(data + i), 2);
            i += 2;
        } else if ((b0 & 0xf0u) == 0xe0u && i + 2 < limit &&
                   (data[i + 1] & 0xc0u) == 0x80u && (data[i + 2] & 0xc0u) == 0x80u &&
                   !(b0 == 0xe0u && data[i + 1] < 0xa0u) &&
                   !(b0 == 0xedu && data[i + 1] >= 0xa0u)) {
            out.append(reinterpret_cast<const char*>(data + i), 3);
            i += 3;
        } else if ((b0 & 0xf8u) == 0xf0u && b0 <= 0xf4u && i + 3 < limit &&
                   (data[i + 1] & 0xc0u) == 0x80u && (data[i + 2] & 0xc0u) == 0x80u &&
                   (data[i + 3] & 0xc0u) == 0x80u &&
                   !(b0 == 0xf0u && data[i + 1] < 0x90u) &&
                   !(b0 == 0xf4u && data[i + 1] >= 0x90u)) {
            out.append(reinterpret_cast<const char*>(data + i), 4);
            i += 4;
        } else {
            out.push_back('?');
            i += 1;
        }
    }
    return out;
}

uint32_t translate_mods(NSEventModifierFlags flags) {
    uint32_t m = 0;
    if (flags & NSEventModifierFlagShift)   m |= KOVA_WIN_MOD_SHIFT;
    if (flags & NSEventModifierFlagControl) m |= KOVA_WIN_MOD_CTRL;
    if (flags & NSEventModifierFlagOption)  m |= KOVA_WIN_MOD_ALT;
    if (flags & NSEventModifierFlagCommand) m |= KOVA_WIN_MOD_SUPER;
    return m;
}

uint32_t translate_vkey(NSEvent* event) {
    switch (event.keyCode) {
        case 36: case 76: return KOVA_WIN_VKEY_ENTER;
        case 48: return KOVA_WIN_VKEY_TAB;
        case 53: return KOVA_WIN_VKEY_ESC;
        case 51: return KOVA_WIN_VKEY_BACKSPACE;
        case 117: return KOVA_WIN_VKEY_DELETE;
        case 115: return KOVA_WIN_VKEY_HOME;
        case 119: return KOVA_WIN_VKEY_END;
        case 116: return KOVA_WIN_VKEY_PAGE_UP;
        case 121: return KOVA_WIN_VKEY_PAGE_DOWN;
        case 123: return KOVA_WIN_VKEY_LEFT;
        case 124: return KOVA_WIN_VKEY_RIGHT;
        case 126: return KOVA_WIN_VKEY_UP;
        case 125: return KOVA_WIN_VKEY_DOWN;
        default: break;
    }
    NSString* chars = event.charactersIgnoringModifiers;
    if (chars.length > 0) {
        unichar ch = [chars characterAtIndex:0];
        if (ch >= 0x20 && ch <= 0x7e) return (uint32_t)ch;
    }
    return 0;
}

std::string utf16_to_utf8(std::u16string_view u16) {
    if (u16.empty()) return {};
    @autoreleasepool {
        NSString* ns = [[NSString alloc] initWithCharacters:reinterpret_cast<const unichar*>(u16.data())
                                                     length:u16.size()];
        const char* c = ns ? ns.UTF8String : "";
        return c ? std::string(c) : std::string();
    }
}

/* Bridges double-buffered IOSurface frames into MacOsNativeHost's GpuViewHost / CADisplayLink. */
class TerminalGpuRenderer final : public GpuRenderer {
public:
    void publish_surface(std::shared_ptr<const GpuSurface> surf) {
        std::lock_guard<std::mutex> lk(mu_);
        latest_ = std::move(surf);
    }
    void resize(GpuViewport viewport) noexcept override {
        std::lock_guard<std::mutex> lk(mu_);
        vp_ = viewport;
    }
    std::shared_ptr<const GpuSurface> render(std::stop_token) noexcept override {
        std::lock_guard<std::mutex> lk(mu_);
        return latest_;
    }
private:
    std::mutex mu_;
    GpuViewport vp_{};
    std::shared_ptr<const GpuSurface> latest_;
};

void push_node(FrameArena& a, NodeId id, NodeId parent, PrimitiveKind prim, Role role,
               const char* name, float x, float y, float w, float h,
               uint32_t bg, uint32_t border_col, float border_w, float radius,
               uint32_t shadow, uint32_t backdrop, bool create_node) {
    if (create_node) {
        KovaMountOp cr{};
        cr.opcode = KOVA_MOUNT_CREATE_NODE;
        cr.node_id = id;
        cr.payload.create.placement = {parent, 0u};
        cr.payload.create.primitive = static_cast<uint8_t>(prim);
        cr.payload.create.role = static_cast<uint8_t>(role);
        cr.payload.create.name = a.copy_string(name ? name : "");
        a.push(cr);
    }
    KovaMountOp bnd{};
    bnd.opcode = KOVA_MOUNT_SET_BOUNDS;
    bnd.node_id = id;
    bnd.payload.bounds.rect = {x, y, w > 1.0f ? w : 1.0f, h > 1.0f ? h : 1.0f};
    bnd.payload.bounds.border_width = border_w;
    a.push(bnd);

    KovaMountOp pt{};
    pt.opcode = KOVA_MOUNT_SET_PAINT;
    pt.node_id = id;
    pt.payload.paint = {bg, 0u, border_col, shadow, backdrop, radius};
    a.push(pt);

    KovaMountOp comp{};
    comp.opcode = KOVA_MOUNT_SET_COMPOSITE;
    comp.node_id = id;
    comp.payload.composite = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    a.push(comp);
}

void push_text_node(FrameArena& a, NodeId id, NodeId parent, const char* name,
                    std::string_view text, float x, float y, float w, float h,
                    uint32_t fg_rgba, float font_size, bool create_node) {
    if (create_node) {
        KovaMountOp cr{};
        cr.opcode = KOVA_MOUNT_CREATE_NODE;
        cr.node_id = id;
        cr.payload.create.placement = {parent, 0u};
        cr.payload.create.primitive = static_cast<uint8_t>(PrimitiveKind::Text);
        cr.payload.create.role = static_cast<uint8_t>(Role::Text);
        cr.payload.create.name = a.copy_string(name ? name : "");
        a.push(cr);
    }
    KovaMountOp bnd{};
    bnd.opcode = KOVA_MOUNT_SET_BOUNDS;
    bnd.node_id = id;
    bnd.payload.bounds.rect = {x, y, w > 1.0f ? w : 1.0f, h > 1.0f ? h : 1.0f};
    a.push(bnd);

    KovaMountOp pt{};
    pt.opcode = KOVA_MOUNT_SET_PAINT;
    pt.node_id = id;
    pt.payload.paint = {0u, fg_rgba, 0u, 0u, 0u, 0.0f};
    a.push(pt);

    KovaMountOp tx{};
    tx.opcode = KOVA_MOUNT_SET_TEXT;
    tx.node_id = id;
    tx.payload.text.text = a.copy_string(text);
    tx.payload.text.font_token = static_cast<uint32_t>(kova::ui::FontToken::Mono);
    tx.payload.text.font_size = font_size;
    a.push(tx);

    KovaMountOp comp{};
    comp.opcode = KOVA_MOUNT_SET_COMPOSITE;
    comp.node_id = id;
    comp.payload.composite = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    a.push(comp);
}

void remove_node_op(FrameArena& a, NodeId id) {
    KovaMountOp rm{};
    rm.opcode = KOVA_MOUNT_REMOVE_NODE;
    rm.node_id = id;
    a.push(rm);
}

void apply_initial_tree(MacOsNativeHost& host, float log_w, float log_h) {
    FrameArena arena(16384);
    const float tb_h = 40.0f;
    push_node(arena, kNodeTitlebar, 0u, PrimitiveKind::View, Role::Group, "Titlebar",
              0.0f, 0.0f, log_w, tb_h, 0x0d1017e8u, 0x242e42ffu, 0.5f, 0.0f, 0u, 1u, true);
    push_node(arena, kNodeTabPill, kNodeTitlebar, PrimitiveKind::View, Role::Tab, "Active Tab",
              82.0f, 6.0f, 180.0f, 28.0f, 0x1a2130ffu, 0x242e42ffu, 1.0f, 7.0f, 0u, 0u, true);
    push_text_node(arena, kNodeTabText, kNodeTabPill, "Tab Label", "~",
                   14.0f, 6.0f, 156.0f, 18.0f, 0xe6edf6ffu, 12.0f, true);
    push_node(arena, kNodeModeBadge, kNodeTitlebar, PrimitiveKind::View, Role::Status, "Mode Badge",
              272.0f, 10.0f, 108.0f, 20.0f, 0x0f2e22ffu, 0u, 0.0f, 5.0f, 0u, 0u, true);
    push_text_node(arena, kNodeModeText, kNodeModeBadge, "Mode Text", "BLOCKS · IDLE",
                   7.0f, 3.0f, 96.0f, 15.0f, 0x34d399ffu, 10.5f, true);
    push_node(arena, kNodeBtnPalette, kNodeTitlebar, PrimitiveKind::View, Role::Button, "Command Palette",
              log_w - 222.0f, 8.0f, 72.0f, 24.0f, 0x171d29ffu, 0u, 0.0f, 6.0f, 0u, 0u, true);
    push_text_node(arena, kNodeBtnPaletteText, kNodeBtnPalette, "Palette Label", "Cmd+P",
                   14.0f, 5.0f, 50.0f, 16.0f, 0x7a89a0ffu, 11.0f, true);
    push_node(arena, kNodeBtnDrawer, kNodeTitlebar, PrimitiveKind::View, Role::Button, "Drive Drawer",
              log_w - 144.0f, 8.0f, 66.0f, 24.0f, 0x171d29ffu, 0u, 0.0f, 6.0f, 0u, 0u, true);
    push_text_node(arena, kNodeBtnDrawerText, kNodeBtnDrawer, "Drawer Label", "Drive",
                   15.0f, 5.0f, 44.0f, 16.0f, 0x7a89a0ffu, 11.0f, true);
    push_node(arena, kNodeBtnTheme, kNodeTitlebar, PrimitiveKind::View, Role::Button, "Theme Toggle",
              log_w - 72.0f, 8.0f, 60.0f, 24.0f, 0x171d29ffu, 0u, 0.0f, 6.0f, 0u, 0u, true);
    push_text_node(arena, kNodeBtnThemeText, kNodeBtnTheme, "Theme Label", "Dark",
                   15.0f, 5.0f, 40.0f, 16.0f, 0x7a89a0ffu, 11.0f, true);

    /* Embedded self-drawn terminal component node inside kova-ui's component tree! */
    push_node(arena, kNodeTerminalCanvas, 0u, PrimitiveKind::Canvas, Role::Group, "Terminal Drawn Surface",
              0.0f, tb_h, log_w, std::max(1.0f, log_h - tb_h), 0x10141dffu, 0u, 0.0f, 0.0f, 0u, 0u, true);

    host.apply(arena.seal());
}

} // namespace

struct kova_win_shell {
    static constexpr uint32_t kSurfaceCount = 3u;
    std::unique_ptr<MacOsNativeHost> host;
    std::shared_ptr<GpuViewHost> gpu_host;
    TerminalGpuRenderer* gpu_renderer = nullptr; /* owned by gpu_host */
    NSWindow* window = nil;
    id local_monitor = nil;
    EvRing queue;
    IOSurfaceRef surfaces[kSurfaceCount] = {NULL, NULL, NULL};
    std::shared_ptr<const GpuSurface> wrapped_surfaces[kSurfaceCount];
    uint32_t last_surf_idx = 0;
    uint32_t surf_w = 0;
    uint32_t surf_h = 0;
    uint32_t pending_y0[kSurfaceCount] = {0, 0, 0};
    uint32_t pending_y1[kSurfaceCount] = {0, 0, 0};
    bool surf_initialized[kSurfaceCount] = {false, false, false};
    uint32_t width_px = 0;
    uint32_t height_px = 0;
    float scale = 1.0f;
    bool resize_pending = false;
    bool closed = false;
    bool drawer_mounted = false;
    bool palette_mounted = false;
    float last_tb_h = 40.0f;
    float last_drawer_w = 0.0f;
    kova::ui::Rect ime_caret = {16.0f, 16.0f, 2.0f, 16.0f};
    std::u16string marked_u16;
    Utf16Range marked_sel = {0, 0};
};

static void push_utf8_event(kova_win_shell_t* win, uint32_t kind, const std::string& utf8, uint32_t preedit_cursor) {
    if (!win) return;
    size_t len = clamp_utf8_len(utf8.c_str(), utf8.size(), sizeof(((kova_win_event_c_t*)0)->utf8_bytes));
    if (preedit_cursor > (uint32_t)len) preedit_cursor = (uint32_t)len;
    kova_win_event_c_t ev{};
    ev.kind = kind;
    ev.utf8_len = (uint32_t)len;
    ev.preedit_cursor = preedit_cursor;
    if (len > 0) memcpy(ev.utf8_bytes, utf8.data(), len);
    win->queue.push(ev);
}

static bool ensure_iosurfaces(kova_win_shell_t* win, uint32_t w, uint32_t h) {
    if (w == 0 || h == 0 || w > 16384u || h > 16384u) return false;
    bool all_ready = (win->surf_w == w && win->surf_h == h);
    for (uint32_t i = 0; i < kova_win_shell::kSurfaceCount; ++i) {
        if (!win->surfaces[i]) all_ready = false;
    }
    if (all_ready) return true;
    for (uint32_t i = 0; i < kova_win_shell::kSurfaceCount; ++i) {
        win->wrapped_surfaces[i].reset();
        if (win->surfaces[i]) { CFRelease(win->surfaces[i]); win->surfaces[i] = NULL; }
        win->surf_initialized[i] = false;
        win->pending_y0[i] = 0;
        win->pending_y1[i] = h;
    }
    NSDictionary* props = @{
        (id)kIOSurfaceWidth: @(w),
        (id)kIOSurfaceHeight: @(h),
        (id)kIOSurfaceBytesPerElement: @(4),
        (id)kIOSurfaceBytesPerRow: @((uint64_t)w * 4ull),
        (id)kIOSurfacePixelFormat: @(kCVPixelFormatType_32BGRA),
    };
    for (uint32_t i = 0; i < kova_win_shell::kSurfaceCount; ++i) {
        win->surfaces[i] = IOSurfaceCreate((__bridge CFDictionaryRef)props);
        if (!win->surfaces[i]) {
            for (uint32_t j = 0; j < i; ++j) {
                win->wrapped_surfaces[j].reset();
                CFRelease(win->surfaces[j]);
                win->surfaces[j] = NULL;
            }
            win->surf_w = 0;
            win->surf_h = 0;
            return false;
        }
        win->wrapped_surfaces[i] = kova::ui_host::macos_gpu_surface(win->surfaces[i]);
    }
    win->surf_w = w;
    win->surf_h = h;
    win->last_surf_idx = 0;
    return true;
}

void kova_win_rgba_to_bgra_rows(const uint8_t* src_rgba, size_t src_stride, uint8_t* dst_bgra,
                                size_t dst_stride, uint32_t width_px, uint32_t rows) {
    if (!src_rgba || !dst_bgra || width_px == 0 || rows == 0) return;
    if (width_px > UINT32_MAX / 4u) return;
    const size_t min_stride = (size_t)width_px * 4u;
    if (src_stride < min_stride || dst_stride < min_stride) return;
    for (uint32_t y = 0; y < rows; ++y) {
        const uint8_t* sr = src_rgba + (size_t)y * src_stride;
        uint8_t* dr = dst_bgra + (size_t)y * dst_stride;
        uint32_t x = 0;
#if defined(__aarch64__)
        if (width_px >= 16u) {
            const uint32_t vec_end = width_px - 16u;
            for (; x <= vec_end; x += 16u) {
                uint8x16x4_t px = vld4q_u8(sr + (size_t)x * 4u);
                uint8x16_t tmp = px.val[0];
                px.val[0] = px.val[2];
                px.val[2] = tmp;
                vst4q_u8(dr + (size_t)x * 4u, px);
            }
        }
#endif
        for (; x < width_px; ++x) {
            const size_t off = (size_t)x * 4u;
            const uint8_t r = sr[off + 0];
            const uint8_t g = sr[off + 1];
            const uint8_t b = sr[off + 2];
            const uint8_t a = sr[off + 3];
            dr[off + 0] = b;
            dr[off + 1] = g;
            dr[off + 2] = r;
            dr[off + 3] = a;
        }
    }
}

bool kova_win_supported(void) { return true; }
bool kova_win_uses_kova_ui_host(void) { return true; }

uint32_t kova_win_host_scene_node_count(const kova_win_shell_t* win) {
    if (!win || !win->host) return 0u;
    return (uint32_t)win->host->node_count();
}

kova_win_shell_t* kova_win_create(const uint8_t* title_utf8, size_t title_len,
                                  uint32_t width_px, uint32_t height_px) {
    if (width_px == 0 || height_px == 0 || width_px > 16384u || height_px > 16384u) return NULL;
    @autoreleasepool {
        CGFloat sc = NSScreen.mainScreen ? NSScreen.mainScreen.backingScaleFactor : 2.0;
        if (sc <= 0.0) sc = 1.0;
        uint32_t log_w = (uint32_t)std::max<long>(1L, std::lround((double)width_px / sc));
        uint32_t log_h = (uint32_t)std::max<long>(1L, std::lround((double)height_px / sc));

        kova_win_shell_t* win = new (std::nothrow) kova_win_shell();
        if (!win) return NULL;

        MacOsHostOptions opts{};
        opts.title = (title_utf8 && title_len > 0)
            ? std::string(reinterpret_cast<const char*>(title_utf8), title_len)
            : std::string("Kova Terminal");
        opts.width = log_w;
        opts.height = log_h;
        opts.activation_policy = MacOsActivationPolicy::Regular;

        try {
            win->host = std::make_unique<MacOsNativeHost>(opts);
            void* raw_win = win->host->create_window();
            if (!raw_win) { delete win; return NULL; }
            win->window = (__bridge NSWindow*)raw_win;
            win->window.titlebarAppearsTransparent = YES;
            win->window.titleVisibility = NSWindowTitleHidden;
            win->window.styleMask |= NSWindowStyleMaskFullSizeContentView;
            win->window.acceptsMouseMovedEvents = YES;
            [win->window center];
            [NSApp activateIgnoringOtherApps:YES];

            CGFloat actual_sc = win->window.backingScaleFactor > 0.0 ? win->window.backingScaleFactor : sc;
            NSRect bounds = win->window.contentView.bounds;
            apply_initial_tree(*win->host, (float)bounds.size.width, (float)bounds.size.height);

            /* Mount real GpuViewHost onto kNodeTerminalCanvas (embedded drawn terminal component in kova-ui tree). */
            auto renderer = std::make_unique<TerminalGpuRenderer>();
            win->gpu_renderer = renderer.get();
            win->gpu_host = std::make_shared<GpuViewHost>(std::move(renderer));
            win->host->set_gpu_view(kNodeTerminalCanvas, win->gpu_host);

            /* Bind kova-ui's native <NSTextInputClient> (KovaTextInputView) for CJK IME preedit & text commit. */
            auto client = std::make_shared<TextInputClient>();
            client->replace_text = [win](std::optional<Utf16Range>, std::u16string_view u16) {
                win->marked_u16.clear();
                win->marked_sel = {0, 0};
                push_utf8_event(win, KOVA_WIN_EV_IME_PREEDIT, "", 0);
                std::string u8 = utf16_to_utf8(u16);
                if (!u8.empty()) push_utf8_event(win, KOVA_WIN_EV_TEXT, u8, 0);
            };
            client->set_marked_text = [win](std::optional<Utf16Range>, std::u16string_view u16, Utf16Range sel) {
                win->marked_u16.assign(u16.begin(), u16.end());
                win->marked_sel = sel;
                std::string full_u8 = utf16_to_utf8(win->marked_u16);
                uint32_t pref_end = std::min<uint32_t>(sel.start, (uint32_t)win->marked_u16.size());
                std::string pref_u8 = utf16_to_utf8(std::u16string_view(win->marked_u16).substr(0, pref_end));
                push_utf8_event(win, KOVA_WIN_EV_IME_PREEDIT, full_u8, (uint32_t)pref_u8.size());
            };
            client->unmark_text = [win]() {
                win->marked_u16.clear();
                win->marked_sel = {0, 0};
                push_utf8_event(win, KOVA_WIN_EV_IME_PREEDIT, "", 0);
            };
            client->insert_newline = [win]() {
                kova_win_event_c_t ev{}; ev.kind = KOVA_WIN_EV_KEYDOWN; ev.key_code = KOVA_WIN_VKEY_ENTER;
                win->queue.push(ev);
            };
            client->delete_backward = [win]() {
                kova_win_event_c_t ev{}; ev.kind = KOVA_WIN_EV_KEYDOWN; ev.key_code = KOVA_WIN_VKEY_BACKSPACE;
                win->queue.push(ev);
            };
            client->delete_forward = [win]() {
                kova_win_event_c_t ev{}; ev.kind = KOVA_WIN_EV_KEYDOWN; ev.key_code = KOVA_WIN_VKEY_DELETE;
                win->queue.push(ev);
            };
            client->selection = []() { return TextSelection{0, 0}; };
            client->marked_range = [win]() -> std::optional<Utf16Range> {
                if (win->marked_u16.empty()) return std::nullopt;
                return Utf16Range{0, (uint32_t)win->marked_u16.size()};
            };
            client->text_for_range = [win](Utf16Range r) -> std::u16string {
                if (r.start >= win->marked_u16.size() || r.start >= r.end) return {};
                return win->marked_u16.substr(r.start, std::min<size_t>(r.end - r.start, win->marked_u16.size() - r.start));
            };
            client->bounds_for_range = [win](Utf16Range) -> std::optional<kova::ui::Rect> { return win->ime_caret; };
            client->character_index_at = [](TextPoint) -> std::optional<uint32_t> { return 0u; };
            client->document_length = [win]() { return win->marked_u16.size(); };

            win->host->bind_text_input(kNodeTerminalCanvas, client);
            win->host->focus_text_input(kNodeTerminalCanvas);

            /* Bridge raw desktop events (arrows/Tab/Esc/Ctrl/Cmd shortcuts, mouse, wheel) not yet in MacOsEventKind. */
            NSEventMask mask = NSEventMaskKeyDown | NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp |
                               NSEventMaskRightMouseDown | NSEventMaskMouseMoved | NSEventMaskLeftMouseDragged |
                               NSEventMaskScrollWheel;
            win->local_monitor = [NSEvent addLocalMonitorForEventsMatchingMask:mask handler:^NSEvent*(NSEvent* e) {
                if (!win || !win->window || e.window != win->window) return e;
                NSView* root = (__bridge NSView*)win->host->native_view();
                if (e.type == NSEventTypeScrollWheel) {
                    kova_win_event_c_t ev{};
                    ev.kind = KOVA_WIN_EV_WHEEL;
                    ev.mods = translate_mods(e.modifierFlags);
                    ev.delta_x = (int32_t)llround(e.scrollingDeltaX);
                    ev.delta_y = (int32_t)llround(e.scrollingDeltaY);
                    win->queue.push(ev);
                    return nil;
                }
                if (e.type == NSEventTypeLeftMouseDown || e.type == NSEventTypeLeftMouseUp ||
                    e.type == NSEventTypeRightMouseDown || e.type == NSEventTypeMouseMoved ||
                    e.type == NSEventTypeLeftMouseDragged) {
                    NSPoint p = root ? [root convertPoint:e.locationInWindow fromView:nil] : e.locationInWindow;
                    kova_win_event_c_t ev{};
                    if (e.type == NSEventTypeLeftMouseDown) { ev.kind = KOVA_WIN_EV_MOUSE_DOWN; ev.mouse_button = 0; }
                    else if (e.type == NSEventTypeRightMouseDown) { ev.kind = KOVA_WIN_EV_MOUSE_DOWN; ev.mouse_button = 1; }
                    else if (e.type == NSEventTypeLeftMouseUp) { ev.kind = KOVA_WIN_EV_MOUSE_UP; ev.mouse_button = 0; }
                    else { ev.kind = KOVA_WIN_EV_MOUSE_MOVE; ev.mouse_button = 0; }
                    ev.mods = translate_mods(e.modifierFlags);
                    ev.mouse_x = (float)p.x;
                    ev.mouse_y = (float)p.y;
                    ev.click_count = (uint32_t)e.clickCount;
                    win->queue.push(ev);
                    if (e.type == NSEventTypeLeftMouseDown) win->host->focus_text_input(kNodeTerminalCanvas);
                    return e;
                }
                if (e.type == NSEventTypeKeyDown) {
                    uint32_t mods = translate_mods(e.modifierFlags);
                    uint32_t vkey = translate_vkey(e);
                    uint32_t vkey_low = (vkey >= 'A' && vkey <= 'Z') ? (vkey + 32u) : vkey;
                    /* Always let macOS AppKit handle standard system shortcuts (Cmd+Q/H/M/W/Tab/Space/`). */
                    bool is_sys_shortcut = MacOsNativeHost::is_system_shortcut(vkey_low, static_cast<uint8_t>(mods)) ||
                                           (mods == KOVA_WIN_MOD_SUPER && vkey_low == 'w');
                    if (is_sys_shortcut) return e;
                    bool composing = !win->marked_u16.empty();
                    bool has_ctrl_cmd = (mods & (KOVA_WIN_MOD_CTRL | KOVA_WIN_MOD_SUPER)) != 0;
                    bool is_nav_key = (vkey == KOVA_WIN_VKEY_UP || vkey == KOVA_WIN_VKEY_DOWN ||
                                       vkey == KOVA_WIN_VKEY_LEFT || vkey == KOVA_WIN_VKEY_RIGHT ||
                                       vkey == KOVA_WIN_VKEY_HOME || vkey == KOVA_WIN_VKEY_END ||
                                       vkey == KOVA_WIN_VKEY_PAGE_UP || vkey == KOVA_WIN_VKEY_PAGE_DOWN ||
                                       vkey == KOVA_WIN_VKEY_TAB || vkey == KOVA_WIN_VKEY_ESC);
                    bool is_mod_edit = ((mods & (KOVA_WIN_MOD_SHIFT | KOVA_WIN_MOD_ALT)) != 0) &&
                                       (vkey == KOVA_WIN_VKEY_ENTER || vkey == KOVA_WIN_VKEY_BACKSPACE);
                    if (!composing && (has_ctrl_cmd || is_nav_key || is_mod_edit)) {
                        if (vkey != 0) {
                            kova_win_event_c_t ev{};
                            ev.kind = KOVA_WIN_EV_KEYDOWN;
                            ev.key_code = vkey;
                            ev.mods = mods;
                            win->queue.push(ev);
                        }
                        return nil;
                    }
                    /* Let KovaTextInputView (<NSTextInputClient>) handle plain text, IME, Enter, Backspace, Delete. */
                    return e;
                }
                return e;
            }];

            win->width_px = (uint32_t)std::max(1L, std::lround(bounds.size.width * actual_sc));
            win->height_px = (uint32_t)std::max(1L, std::lround(bounds.size.height * actual_sc));
            win->scale = (float)actual_sc;
            win->resize_pending = true;
            return win;
        } catch (...) {
            delete win;
            return NULL;
        }
    }
}

void kova_win_destroy(kova_win_shell_t* win) {
    if (!win) return;
    @autoreleasepool {
        if (win->local_monitor) {
            [NSEvent removeMonitor:win->local_monitor];
            win->local_monitor = nil;
        }
        if (win->host) {
            win->host->bind_text_input(kNodeTerminalCanvas, nullptr);
            win->host->set_gpu_view(kNodeTerminalCanvas, nullptr);
            win->host->close_window();
            win->host.reset();
        }
        win->gpu_renderer = nullptr;
        win->gpu_host.reset();
        win->window = nil;
        for (uint32_t i = 0; i < kova_win_shell::kSurfaceCount; ++i) {
            win->wrapped_surfaces[i].reset();
            if (win->surfaces[i]) { CFRelease(win->surfaces[i]); win->surfaces[i] = NULL; }
        }
        delete win;
    }
}

void kova_win_set_title(kova_win_shell_t* win, const uint8_t* title_utf8, size_t title_len) {
    if (!win || !win->window || !title_utf8 || title_len == 0) return;
    @autoreleasepool {
        NSString* t = [[NSString alloc] initWithBytes:title_utf8 length:title_len encoding:NSUTF8StringEncoding];
        if (t) win->window.title = t;
    }
}

void kova_win_sync_ui_tree(kova_win_shell_t* win, const kova_win_chrome_state_c_t* st) {
    if (!win || !win->host || !st) return;
    @autoreleasepool {
        try {
            const float log_w = std::max(160.0f, st->logical_w);
            const float log_h = std::max(120.0f, st->logical_h);
            const float tb_h = st->titlebar_h > 10.0f ? st->titlebar_h : 40.0f;
            const float dw = (st->drawer_open && st->drawer_w > 20.0f) ? st->drawer_w : 0.0f;
            const float main_w = std::max(120.0f, log_w - dw);
            const float work_h = std::max(60.0f, log_h - tb_h);
            win->last_tb_h = tb_h;
            win->last_drawer_w = dw;

            const bool dark = st->is_dark;
            const uint32_t bar_bg = dark ? 0x0d1017e0u : 0xe9eef5e0u;
            const uint32_t tab_bg = dark ? 0x1a2130ffu : 0xffffffffu;
            const uint32_t border_c = dark ? 0x242e42ffu : 0xcbd5e1ffu;
            const uint32_t chip_bg = dark ? 0x171d29ffu : 0xdce4f0ffu;
            const uint32_t text_fg = dark ? 0xe6edf6ffu : 0x0f172affu;
            const uint32_t muted_fg = dark ? 0x7a89a0ffu : 0x64748bffu;
            const uint32_t accent_fg = dark ? 0x38bdf8ffu : 0x0284c7ffu;
            const uint32_t canvas_bg = dark ? 0x10141dffu : 0xf1f5f9ffu;

            uint32_t badge_bg = dark ? 0x0f2e22ffu : 0xdcfce7ffu;
            uint32_t badge_fg = dark ? 0x34d399ffu : 0x15803dffu;
            if (st->mode_tone == 1u) {
                badge_bg = dark ? 0x2d2410ffu : 0xfef3c7ffu;
                badge_fg = dark ? 0xfbbf24ffu : 0xb45309ffu;
            } else if (st->mode_tone == 2u) {
                badge_bg = dark ? 0x3a141affu : 0xfee2e2ffu;
                badge_fg = dark ? 0xf87171ffu : 0xb91c1cffu;
            }

            std::string tab_str = (st->tab_utf8 && st->tab_len > 0)
                ? sanitize_utf8(st->tab_utf8, st->tab_len, 256u)
                : std::string("~");
            std::string badge_str = (st->badge_utf8 && st->badge_len > 0)
                ? sanitize_utf8(st->badge_utf8, st->badge_len, 128u)
                : std::string("BLOCKS · IDLE");
            std::string body_str = (st->drawer_body_utf8 && st->drawer_body_len > 0)
                ? sanitize_utf8(st->drawer_body_utf8, st->drawer_body_len, 4096u)
                : std::string("Renderer: kova-ui MacOsNativeHost");
            std::string query_str = (st->palette_query_utf8 && st->palette_query_len > 0)
                ? sanitize_utf8(st->palette_query_utf8, st->palette_query_len, 512u)
                : std::string();
            float tab_w = std::clamp(float(tab_str.size()) * 7.2f + 32.0f, 136.0f, 260.0f);
            float badge_w = std::clamp(float(badge_str.size()) * 6.5f + 16.0f, 68.0f, 160.0f);

            const size_t arena_cap = 32768u + tab_str.size() + badge_str.size() + body_str.size() + query_str.size();
            FrameArena arena(arena_cap);
            bool next_drawer_mounted = win->drawer_mounted;
            bool next_palette_mounted = win->palette_mounted;

            push_node(arena, kNodeTitlebar, 0u, PrimitiveKind::View, Role::Group, "Titlebar",
                      0.0f, 0.0f, log_w, tb_h, bar_bg, border_c, 0.5f, 0.0f, 0u, 1u, false);
            push_node(arena, kNodeTabPill, kNodeTitlebar, PrimitiveKind::View, Role::Tab, "Active Tab",
                      82.0f, 6.0f, tab_w, 28.0f, tab_bg, border_c, 1.0f, 7.0f, 0u, 0u, false);
            push_text_node(arena, kNodeTabText, kNodeTabPill, "Tab Label", tab_str,
                           14.0f, 6.0f, tab_w - 20.0f, 18.0f, text_fg, 12.0f, false);
            push_node(arena, kNodeModeBadge, kNodeTitlebar, PrimitiveKind::View, Role::Status, "Mode Badge",
                      82.0f + tab_w + 10.0f, 10.0f, badge_w, 20.0f, badge_bg, 0u, 0.0f, 5.0f, 0u, 0u, false);
            push_text_node(arena, kNodeModeText, kNodeModeBadge, "Mode Text", badge_str,
                           7.0f, 3.0f, badge_w - 10.0f, 15.0f, badge_fg, 10.5f, false);
            push_node(arena, kNodeBtnPalette, kNodeTitlebar, PrimitiveKind::View, Role::Button, "Command Palette",
                      log_w - 222.0f, 8.0f, 72.0f, 24.0f, chip_bg, 0u, 0.0f, 6.0f, 0u, 0u, false);
            push_text_node(arena, kNodeBtnPaletteText, kNodeBtnPalette, "Palette Label", "Cmd+P",
                           14.0f, 5.0f, 50.0f, 16.0f, muted_fg, 11.0f, false);
            push_node(arena, kNodeBtnDrawer, kNodeTitlebar, PrimitiveKind::View, Role::Button, "Drive Drawer",
                      log_w - 144.0f, 8.0f, 66.0f, 24.0f, chip_bg, 0u, 0.0f, 6.0f, 0u, 0u, false);
            push_text_node(arena, kNodeBtnDrawerText, kNodeBtnDrawer, "Drawer Label", "Drive",
                           15.0f, 5.0f, 44.0f, 16.0f, st->drawer_open ? accent_fg : muted_fg, 11.0f, false);
            push_node(arena, kNodeBtnTheme, kNodeTitlebar, PrimitiveKind::View, Role::Button, "Theme Toggle",
                      log_w - 72.0f, 8.0f, 60.0f, 24.0f, chip_bg, 0u, 0.0f, 6.0f, 0u, 0u, false);
            push_text_node(arena, kNodeBtnThemeText, kNodeBtnTheme, "Theme Label", dark ? "Dark" : "Light",
                           15.0f, 5.0f, 40.0f, 16.0f, muted_fg, 11.0f, false);

            /* Position the embedded self-drawn terminal component strictly inside the main viewport rect! */
            push_node(arena, kNodeTerminalCanvas, 0u, PrimitiveKind::Canvas, Role::Group, "Terminal Drawn Surface",
                      0.0f, tb_h, main_w, work_h, canvas_bg, 0u, 0.0f, 0.0f, 0u, 0u, false);

            /* Preserve Z-order: if drawer is newly mounting while palette is mounted, temporarily unmount palette so palette re-mounts on top. */
            const bool creating_drawer = (dw > 20.0f && !next_drawer_mounted);
            if (creating_drawer && next_palette_mounted) {
                for (int i = 4; i >= 0; --i) {
                    remove_node_op(arena, kNodePaletteLblBase + (NodeId)i);
                    remove_node_op(arena, kNodePaletteRowBase + (NodeId)i);
                }
                remove_node_op(arena, kNodePaletteHeader);
                remove_node_op(arena, kNodePaletteDialog);
                remove_node_op(arena, kNodePaletteBackdrop);
                next_palette_mounted = false;
            }

            /* Right-hand OBS & Drive native backdrop sidebar (mounted/unmounted in kova-ui scene tree) */
            if (dw > 20.0f) {
                bool cr = !next_drawer_mounted;
                const uint32_t dr_bg = dark ? 0x121722e8u : 0xf8fafce8u;
                push_node(arena, kNodeDrawer, 0u, PrimitiveKind::View, Role::Group, "OBS & Drive Sidebar",
                          main_w, tb_h, dw, work_h, dr_bg, border_c, 0.5f, 0.0f, 0u, 2u, cr);
                push_text_node(arena, kNodeDrawerTitle, kNodeDrawer, "Sidebar Title", "OBS & KOVA-UI TELEMETRY",
                               14.0f, 12.0f, dw - 24.0f, 18.0f, accent_fg, 11.0f, cr);
                push_text_node(arena, kNodeDrawerBody, kNodeDrawer, "Sidebar Metrics", body_str,
                               14.0f, 38.0f, dw - 24.0f, std::max(80.0f, work_h - 48.0f), text_fg, 11.0f, cr);
                next_drawer_mounted = true;
            } else if (next_drawer_mounted) {
                remove_node_op(arena, kNodeDrawerBody);
                remove_node_op(arena, kNodeDrawerTitle);
                remove_node_op(arena, kNodeDrawer);
                next_drawer_mounted = false;
            }

            /* Top-level Command Palette native Overlay Dialog (stacks cleanly above Terminal Drawn Surface & Drawer) */
            if (st->palette_open) {
                bool cr = !next_palette_mounted;
                const float pw = log_w > 560.0f ? 480.0f : std::max(240.0f, log_w - 40.0f);
                const float ph = 252.0f;
                const float px = (log_w - pw) * 0.5f;
                const float py = tb_h + 42.0f;
                const uint32_t dlg_bg = dark ? 0x161d2af2u : 0xfffffffau;
                const uint32_t row_hi = dark ? 0x22304affu : 0xe0f2feffu;
                std::string hdr = !query_str.empty()
                    ? (std::string("> ") + query_str)
                    : std::string("> Command Palette (Up/Down + Enter, Esc to close)");
                static const char* kItems[5] = {
                    "Toggle Dark / Light Theme              Cmd+Shift+T",
                    "Toggle OBS & Retained Cache Drawer     Cmd+Shift+I",
                    "Toggle Raw VT Full-Screen Mode            --raw-vt",
                    "Fold / Expand Selected Block                 Cmd+L",
                    "Pin / Unpin Selected Block                   Cmd+B",
                };
                push_node(arena, kNodePaletteBackdrop, 0u, PrimitiveKind::Overlay, Role::Group, "Palette Scrim",
                          0.0f, 0.0f, log_w, log_h, 0x00000055u, 0u, 0.0f, 0.0f, 0u, 0u, cr);
                push_node(arena, kNodePaletteDialog, kNodePaletteBackdrop, PrimitiveKind::Overlay, Role::Dialog,
                          "Command Palette Dialog", px, py, pw, ph, dlg_bg, accent_fg, 1.5f, 10.0f, 3u, 0u, cr);
                push_text_node(arena, kNodePaletteHeader, kNodePaletteDialog, "Palette Input", hdr,
                               16.0f, 14.0f, pw - 32.0f, 22.0f, text_fg, 12.0f, cr);
                const int sel_idx = std::clamp<int>(st->palette_idx, 0, 4);
                for (int i = 0; i < 5; ++i) {
                    const bool sel = (sel_idx == i);
                    push_node(arena, kNodePaletteRowBase + (NodeId)i, kNodePaletteDialog, PrimitiveKind::View,
                              Role::Option, "Palette Option", 10.0f, 54.0f + (float)i * 36.0f, pw - 20.0f, 32.0f,
                              sel ? row_hi : 0u, 0u, 0.0f, 6.0f, 0u, 0u, cr);
                    push_text_node(arena, kNodePaletteLblBase + (NodeId)i, kNodePaletteRowBase + (NodeId)i,
                                   "Option Label", kItems[i], 10.0f, 7.0f, pw - 40.0f, 18.0f, text_fg, 12.0f, cr);
                }
                next_palette_mounted = true;
            } else if (next_palette_mounted) {
                for (int i = 4; i >= 0; --i) {
                    remove_node_op(arena, kNodePaletteLblBase + (NodeId)i);
                    remove_node_op(arena, kNodePaletteRowBase + (NodeId)i);
                }
                remove_node_op(arena, kNodePaletteHeader);
                remove_node_op(arena, kNodePaletteDialog);
                remove_node_op(arena, kNodePaletteBackdrop);
                next_palette_mounted = false;
            }

            win->host->apply(arena.seal());
            win->drawer_mounted = next_drawer_mounted;
            win->palette_mounted = next_palette_mounted;
        } catch (...) {
        }
    }
}

static void drain_host_events(kova_win_shell_t* win) {
    if (!win || !win->host) return;
    while (auto hev = win->host->next_desktop_event()) {
        if (hev->kind == MacOsEventKind::CloseRequested) {
            win->closed = true;
            kova_win_event_c_t ev{}; ev.kind = KOVA_WIN_EV_CLOSE;
            win->queue.push(ev);
        } else if (hev->kind == MacOsEventKind::Resize && hev->backing_w > 0 && hev->backing_h > 0) {
            win->width_px = hev->backing_w;
            win->height_px = hev->backing_h;
            win->scale = hev->backing_scale > 0.1f ? hev->backing_scale : 1.0f;
            win->resize_pending = true;
            kova_win_event_c_t ev{};
            ev.kind = KOVA_WIN_EV_RESIZE;
            ev.width_px = hev->backing_w;
            ev.height_px = hev->backing_h;
            ev.scale = win->scale;
            win->queue.push(ev);
        } else if (hev->kind == MacOsEventKind::Focus) {
            kova_win_event_c_t ev{}; ev.kind = KOVA_WIN_EV_FOCUS;
            win->queue.push(ev);
        }
    }
}

bool kova_win_wait_events(kova_win_shell_t* win, uint32_t timeout_ms) {
    if (!win) return false;
    @autoreleasepool {
        NSDate* limit = timeout_ms == 0
            ? [NSDate distantPast]
            : [NSDate dateWithTimeIntervalSinceNow:(double)timeout_ms / 1000.0];
        NSEvent* ev = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:limit inMode:NSDefaultRunLoopMode dequeue:YES];
        bool any = false;
        while (ev) {
            any = true;
            [NSApp sendEvent:ev];
            ev = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate distantPast] inMode:NSDefaultRunLoopMode dequeue:YES];
        }
        [NSApp updateWindows];
        drain_host_events(win);
        return any || (win->queue.head != win->queue.tail);
    }
}

bool kova_win_poll_event(kova_win_shell_t* win, kova_win_event_c_t* out_ev) {
    if (!win || !out_ev) return false;
    drain_host_events(win);
    return win->queue.pop(out_ev);
}

bool kova_win_poll_resize(kova_win_shell_t* win, uint32_t* out_w_px, uint32_t* out_h_px, float* out_scale) {
    if (!win || !win->resize_pending) return false;
    win->resize_pending = false;
    if (out_w_px) *out_w_px = win->width_px;
    if (out_h_px) *out_h_px = win->height_px;
    if (out_scale) *out_scale = win->scale;
    return true;
}

bool kova_win_present_subrect_dirty(kova_win_shell_t* win, const uint8_t* fb_rgba, uint32_t fb_w_px,
                                    uint32_t fb_h_px, uint32_t src_x_px, uint32_t src_y_px,
                                    uint32_t rect_w_px, uint32_t rect_h_px,
                                    uint32_t dirty_y0_px, uint32_t dirty_y1_px) {
    if (!win || !win->host || !win->gpu_renderer || !win->gpu_host || !fb_rgba ||
        fb_w_px == 0 || fb_h_px == 0 || rect_w_px == 0 || rect_h_px == 0 ||
        (uint64_t)src_x_px + (uint64_t)rect_w_px > (uint64_t)fb_w_px ||
        (uint64_t)src_y_px + (uint64_t)rect_h_px > (uint64_t)fb_h_px) {
        return false;
    }
    @autoreleasepool {
        /* Match GpuMount::present()'s exact GpuViewport::from_logical(std::ceil) dimensions so frames are never dropped. */
        uint32_t target_w = rect_w_px;
        uint32_t target_h = rect_h_px;
        NSView* canvas = (__bridge NSView*)win->host->native_view_of(kNodeTerminalCanvas);
        if (canvas) {
            const CGFloat sc = canvas.window ? canvas.window.backingScaleFactor
                                             : (win->window ? win->window.backingScaleFactor : 1.0);
            const auto vp = GpuViewport::from_logical((float)canvas.bounds.size.width,
                                                      (float)canvas.bounds.size.height,
                                                      (float)(sc > 0.0 ? sc : 1.0));
            if (vp.pixel_width > 0 && vp.pixel_height > 0) {
                target_w = vp.pixel_width;
                target_h = vp.pixel_height;
            }
        }
        if (!ensure_iosurfaces(win, target_w, target_h)) return false;

        const uint32_t copy_w = std::min(rect_w_px, target_w);
        const uint32_t copy_h = std::min(rect_h_px, target_h);
        uint32_t local_y0 = dirty_y0_px > src_y_px ? (dirty_y0_px - src_y_px) : 0u;
        uint32_t local_y1 = dirty_y1_px > src_y_px ? (dirty_y1_px - src_y_px) : copy_h;
        local_y0 = std::min(local_y0, copy_h);
        local_y1 = std::min(local_y1, copy_h);
        if (local_y1 <= local_y0) { local_y0 = 0; local_y1 = copy_h; }

        /* Pick an unreferenced surface from the 3-surface ring so we never overwrite a live front buffer or in-flight frame. */
        uint32_t idx = (win->last_surf_idx + 1u) % kova_win_shell::kSurfaceCount;
        bool picked = false;
        for (uint32_t k = 1u; k <= kova_win_shell::kSurfaceCount; ++k) {
            const uint32_t cand = (win->last_surf_idx + k) % kova_win_shell::kSurfaceCount;
            if (win->wrapped_surfaces[cand] && win->wrapped_surfaces[cand].use_count() == 1) {
                idx = cand;
                picked = true;
                break;
            }
        }
        if (!picked && canvas) {
            id live_contents = canvas.layer.contents;
            for (uint32_t k = 1u; k <= kova_win_shell::kSurfaceCount; ++k) {
                const uint32_t cand = (win->last_surf_idx + k) % kova_win_shell::kSurfaceCount;
                if ((__bridge id)win->surfaces[cand] != live_contents) {
                    idx = cand;
                    break;
                }
            }
        }
        IOSurfaceRef surf = win->surfaces[idx];

        uint32_t copy_y0 = 0u;
        uint32_t copy_y1 = copy_h;
        if (win->surf_initialized[idx]) {
            copy_y0 = local_y0;
            copy_y1 = local_y1;
            if (win->pending_y1[idx] > win->pending_y0[idx]) {
                copy_y0 = std::min(copy_y0, win->pending_y0[idx]);
                copy_y1 = std::max(copy_y1, win->pending_y1[idx]);
            }
            if (copy_y1 > copy_h) copy_y1 = copy_h;
        }

        if (IOSurfaceLock(surf, 0, NULL) != kIOReturnSuccess) {
            win->surf_initialized[idx] = false;
            return false;
        }
        uint8_t* dst = (uint8_t*)IOSurfaceGetBaseAddress(surf);
        size_t dst_stride = IOSurfaceGetBytesPerRow(surf);
        size_t src_stride = (size_t)fb_w_px * 4u;
        if (!dst || dst_stride < (size_t)target_w * 4u) {
            IOSurfaceUnlock(surf, 0, NULL);
            win->surf_initialized[idx] = false;
            return false;
        }
        if (copy_y1 > copy_y0) {
            const uint8_t* src_base = fb_rgba + (size_t)(src_y_px + copy_y0) * src_stride + (size_t)src_x_px * 4u;
            kova_win_rgba_to_bgra_rows(
                src_base, src_stride,
                dst + (size_t)copy_y0 * dst_stride, dst_stride,
                copy_w, copy_y1 - copy_y0);
            /* Zero-fill any 1px fractional-scale ceiling pad along right edge. */
            if (target_w > copy_w) {
                const size_t pad_bytes = (size_t)(target_w - copy_w) * 4u;
                const size_t x_off = (size_t)copy_w * 4u;
                for (uint32_t y = copy_y0; y < copy_y1; ++y) {
                    memset(dst + (size_t)y * dst_stride + x_off, 0, pad_bytes);
                }
            }
        }
        /* Zero-fill any 1px fractional-scale ceiling pad along bottom edge on first fill. */
        if (!win->surf_initialized[idx] && target_h > copy_h) {
            const size_t row_bytes = (size_t)target_w * 4u;
            for (uint32_t y = copy_h; y < target_h; ++y) {
                memset(dst + (size_t)y * dst_stride, 0, row_bytes);
            }
        }
        IOSurfaceUnlock(surf, 0, NULL);

        win->last_surf_idx = idx;
        win->surf_initialized[idx] = true;
        win->pending_y0[idx] = copy_h;
        win->pending_y1[idx] = 0u;
        for (uint32_t j = 0; j < kova_win_shell::kSurfaceCount; ++j) {
            if (j == idx || !win->surf_initialized[j]) continue;
            if (win->pending_y1[j] > win->pending_y0[j]) {
                win->pending_y0[j] = std::min(win->pending_y0[j], local_y0);
                win->pending_y1[j] = std::max(win->pending_y1[j], local_y1);
            } else {
                win->pending_y0[j] = local_y0;
                win->pending_y1[j] = local_y1;
            }
        }

        win->gpu_renderer->publish_surface(win->wrapped_surfaces[idx]);
        win->gpu_host->request_frame();
        (void)win->host->present_gpu_frames();
        return true;
    }
}

bool kova_win_present_rgba_dirty(kova_win_shell_t* win, const uint8_t* rgba, uint32_t width_px,
                                 uint32_t height_px, uint32_t dirty_y0_px, uint32_t dirty_y1_px) {
    return kova_win_present_subrect_dirty(win, rgba, width_px, height_px, 0u, 0u, width_px, height_px,
                                          dirty_y0_px, dirty_y1_px);
}

bool kova_win_present_rgba(kova_win_shell_t* win, const uint8_t* rgba, uint32_t width_px, uint32_t height_px) {
    return kova_win_present_rgba_dirty(win, rgba, width_px, height_px, 0u, height_px);
}

void kova_win_set_ime_caret_rect(kova_win_shell_t* win, float x, float y, float w, float h) {
    if (!win) return;
    const kova::ui::Rect next = {x, y, w > 1.0f ? w : 2.0f, h > 1.0f ? h : 16.0f};
    const bool changed = (fabsf(next.x - win->ime_caret.x) > 0.5f ||
                          fabsf(next.y - win->ime_caret.y) > 0.5f ||
                          fabsf(next.w - win->ime_caret.w) > 0.5f ||
                          fabsf(next.h - win->ime_caret.h) > 0.5f);
    win->ime_caret = next;
    if (changed && win->host) {
        @autoreleasepool {
            NSView* canvas = (__bridge NSView*)win->host->native_view_of(kNodeTerminalCanvas);
            if (canvas && canvas.inputContext) {
                [canvas.inputContext invalidateCharacterCoordinates];
            }
        }
    }
}

bool kova_win_save_png_rgba(const uint8_t* rgba, uint32_t width_px, uint32_t height_px,
                            const uint8_t* path_utf8, size_t path_len) {
    if (!rgba || width_px == 0 || height_px == 0 || !path_utf8 || path_len == 0) return false;
    if ((uint64_t)width_px > (uint64_t)LONG_MAX / 4u / (uint64_t)height_px) return false;
    @autoreleasepool {
        NSString* path = [[NSString alloc] initWithBytes:path_utf8 length:path_len encoding:NSUTF8StringEncoding];
        if (!path || path.length == 0) return false;
        NSString* parent = [path stringByDeletingLastPathComponent];
        if (parent.length > 0) {
            [[NSFileManager defaultManager] createDirectoryAtPath:parent
                                      withIntermediateDirectories:YES attributes:nil error:nil];
        }
        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        if (!cs) return false;
        NSData* data = [NSData dataWithBytes:rgba length:(size_t)width_px * (size_t)height_px * 4u];
        CGDataProviderRef prov = CGDataProviderCreateWithCFData((__bridge CFDataRef)data);
        CGBitmapInfo bmi = (CGBitmapInfo)kCGBitmapByteOrder32Big | (CGBitmapInfo)kCGImageAlphaLast;
        CGImageRef img = CGImageCreate(width_px, height_px, 8, 32, (size_t)width_px * 4u,
                                       cs, bmi, prov, NULL, false, kCGRenderingIntentDefault);
        CGDataProviderRelease(prov);
        CGColorSpaceRelease(cs);
        if (!img) return false;
        NSURL* url = [NSURL fileURLWithPath:path];
        CGImageDestinationRef dest = CGImageDestinationCreateWithURL(
            (__bridge CFURLRef)url, (__bridge CFStringRef)UTTypePNG.identifier, 1, NULL);
        if (!dest) { CGImageRelease(img); return false; }
        CGImageDestinationAddImage(dest, img, NULL);
        bool ok = CGImageDestinationFinalize(dest);
        CFRelease(dest);
        CGImageRelease(img);
        return ok;
    }
}

uint64_t kova_win_monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

uint64_t kova_win_monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void kova_win_sleep_ms(uint32_t ms) { usleep((useconds_t)ms * 1000u); }

size_t kova_win_get_cwd(uint8_t* out_buf, size_t cap) {
    if (!out_buf || cap == 0) return 0;
    char tmp[PATH_MAX];
    if (!getcwd(tmp, sizeof(tmp))) return 0;
    size_t n = clamp_utf8_len(tmp, strlen(tmp), cap);
    memcpy(out_buf, tmp, n);
    return n;
}

static size_t read_git_head_file(const char* head_path, uint8_t* out_buf, size_t cap) {
    FILE* f = fopen(head_path, "rb");
    if (!f) return 0;
    char line[256];
    size_t n = fread(line, 1, sizeof(line) - 1, f);
    fclose(f);
    line[n] = '\0';
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
    const char* p = line;
    const char* pfx = "ref: refs/heads/";
    if (strncmp(line, pfx, strlen(pfx)) == 0) p = line + strlen(pfx);
    else if (n > 8) line[8] = '\0';
    size_t plen = clamp_utf8_len(p, strlen(p), cap);
    memcpy(out_buf, p, plen);
    return plen;
}

size_t kova_win_get_git_branch(const uint8_t* cwd_utf8, size_t cwd_len, uint8_t* out_buf, size_t cap) {
    if (!cwd_utf8 || cwd_len == 0 || !out_buf || cap == 0 || cwd_len >= PATH_MAX - 32) return 0;
    char cur[PATH_MAX];
    memcpy(cur, cwd_utf8, cwd_len);
    cur[cwd_len] = '\0';
    for (int depth = 0; depth < 12; ++depth) {
        char dotgit[PATH_MAX + 16];
        snprintf(dotgit, sizeof(dotgit), "%s/.git", cur);
        struct stat st;
        if (stat(dotgit, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                char head[PATH_MAX + 32];
                snprintf(head, sizeof(head), "%s/HEAD", dotgit);
                return read_git_head_file(head, out_buf, cap);
            }
            if (S_ISREG(st.st_mode)) {
                FILE* gf = fopen(dotgit, "rb");
                if (gf) {
                    char gl[PATH_MAX + 16];
                    size_t gn = fread(gl, 1, sizeof(gl) - 1, gf);
                    fclose(gf);
                    gl[gn] = '\0';
                    while (gn > 0 && (gl[gn - 1] == '\n' || gl[gn - 1] == '\r')) gl[--gn] = '\0';
                    const char* gpx = "gitdir: ";
                    if (strncmp(gl, gpx, strlen(gpx)) == 0) {
                        const char* gdir = gl + strlen(gpx);
                        char head[PATH_MAX * 2 + 32];
                        if (gdir[0] == '/') snprintf(head, sizeof(head), "%s/HEAD", gdir);
                        else snprintf(head, sizeof(head), "%s/%s/HEAD", cur, gdir);
                        return read_git_head_file(head, out_buf, cap);
                    }
                }
            }
        }
        char* slash = strrchr(cur, '/');
        if (!slash || slash == cur) break;
        *slash = '\0';
    }
    return 0;
}

void kova_win_clipboard_copy(const uint8_t* utf8, size_t len) {
    if (!utf8 || len == 0) return;
    @autoreleasepool {
        NSString* s = [[NSString alloc] initWithBytes:utf8 length:len encoding:NSUTF8StringEncoding];
        if (!s) return;
        NSPasteboard* pb = [NSPasteboard generalPasteboard];
        [pb clearContents];
        [pb setString:s forType:NSPasteboardTypeString];
    }
}

size_t kova_win_clipboard_paste(uint8_t* out_buf, size_t cap) {
    if (!out_buf || cap == 0) return 0;
    @autoreleasepool {
        NSString* s = [[NSPasteboard generalPasteboard] stringForType:NSPasteboardTypeString];
        if (!s || s.length == 0) return 0;
        const char* utf8 = s.UTF8String;
        if (!utf8) return 0;
        size_t n = clamp_utf8_len(utf8, strlen(utf8), cap);
        memcpy(out_buf, utf8, n);
        return n;
    }
}

size_t kova_win_find_shell_integration_dir(uint8_t* out_buf, size_t cap) {
    if (!out_buf || cap == 0) return 0;
    const char* env_dir = getenv("KOVA_SHELL_INTEGRATION_DIR");
    if (env_dir && env_dir[0]) {
        struct stat st;
        if (stat(env_dir, &st) == 0 && S_ISDIR(st.st_mode)) {
            size_t n = clamp_utf8_len(env_dir, strlen(env_dir), cap);
            memcpy(out_buf, env_dir, n);
            return n;
        }
    }
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd))) {
        char cand[PATH_MAX + 64];
        snprintf(cand, sizeof(cand), "%s/assets/shell-integration", cwd);
        struct stat st;
        if (stat(cand, &st) == 0 && S_ISDIR(st.st_mode)) {
            size_t n = clamp_utf8_len(cand, strlen(cand), cap);
            memcpy(out_buf, cand, n);
            return n;
        }
    }
    return 0;
}
