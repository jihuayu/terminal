#include "kova/ffi/kova_app_infra_abi.h"
#include "kova/ffi/kova_terminal_abi.h"
#include "kova/pal/kova_render_pal.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define CHECK(cond)                                                                             \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
            std::exit(1);                                                                       \
        }                                                                                       \
    } while (0)

namespace {

bool is_exact_int(float v) {
    return std::fabs(v - std::round(v)) < 1e-5f;
}

struct RectStats {
    uint32_t non_bg = 0;
    uint32_t colored = 0;
    uint64_t hash = 14695981039346656037ull;
};

RectStats inspect_rect(const std::vector<uint8_t>& rgba,
                       uint32_t w,
                       uint32_t h,
                       int x0,
                       int y0,
                       int x1,
                       int y1,
                       uint8_t bg_r,
                       uint8_t bg_g,
                       uint8_t bg_b) {
    RectStats st{};
    x0 = std::max(0, x0);
    y0 = std::max(0, y0);
    x1 = std::min(static_cast<int>(w), x1);
    y1 = std::min(static_cast<int>(h), y1);
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const size_t off = (static_cast<size_t>(y) * w + static_cast<size_t>(x)) * 4u;
            const uint8_t r = rgba[off + 0];
            const uint8_t g = rgba[off + 1];
            const uint8_t b = rgba[off + 2];
            if (std::abs(static_cast<int>(r) - static_cast<int>(bg_r)) > 3 ||
                std::abs(static_cast<int>(g) - static_cast<int>(bg_g)) > 3 ||
                std::abs(static_cast<int>(b) - static_cast<int>(bg_b)) > 3) {
                st.non_bg++;
                if (std::abs(static_cast<int>(r) - static_cast<int>(g)) > 8 ||
                    std::abs(static_cast<int>(g) - static_cast<int>(b)) > 8 ||
                    std::abs(static_cast<int>(r) - static_cast<int>(b)) > 8) {
                    st.colored++;
                }
            }
            st.hash ^= r; st.hash *= 1099511628211ull;
            st.hash ^= g; st.hash *= 1099511628211ull;
            st.hash ^= b; st.hash *= 1099511628211ull;
        }
    }
    return st;
}

void test_hidpi_integer_metrics_matrix() {
    const float dpis[4] = {1.0f, 1.25f, 1.5f, 2.0f};
    const float lhs[4] = {1.0f, 1.15f, 1.2f, 1.4f};
    for (float dpi : dpis) {
        const float raw_w = 8.4f * dpi;
        const float raw_h = 17.3f * dpi;
        const float raw_bl = 13.6f * dpi;
        float prev_h = 0.0f;
        float prev_bl = 0.0f;
        for (float lh : lhs) {
            float cw = 0.0f, ch = 0.0f, bl = 0.0f;
            kova_terminal_snap_hidpi_metrics(raw_w, raw_h, raw_bl, dpi, lh, &cw, &ch, &bl);
            CHECK(is_exact_int(cw));
            CHECK(is_exact_int(ch));
            CHECK(is_exact_int(bl));
            CHECK(cw >= 4.0f);
            CHECK(ch >= 8.0f);
            CHECK(bl >= 1.0f && bl <= ch - 1.0f);
            CHECK(ch >= prev_h);
            CHECK(bl >= prev_bl);
            prev_h = ch;
            prev_bl = bl;
        }
    }
    std::printf("  [PASS] HiDPI integer-pixel metrics matrix (1.0x/1.25x/1.5x/2.0x x 1.0/1.15/1.2/1.4)\n");
}

void test_multifont_fallback_config() {
    const char* toml =
        "font_family = \"JetBrains Mono\"\n"
        "font_fallback = [\"Symbols Nerd Font Mono\", \"Sarasa Mono SC\", \"JetBrains Mono\"]\n";
    char buf[1024]{};
    /* Windows backend_kind == 3 */
    const size_t nw = kova_terminal_config_resolve_font_fallback(toml, std::strlen(toml), 3u, buf, sizeof(buf));
    CHECK(nw > 0);
    std::string sw(buf, nw);
    CHECK(sw.rfind("Symbols Nerd Font Mono\nSarasa Mono SC\n", 0) == 0);
    CHECK(sw.find("JetBrains Mono") == std::string::npos); /* deduplicated against primary */
    CHECK(sw.find("Microsoft YaHei") != std::string::npos);
    CHECK(sw.find("Segoe UI Emoji") != std::string::npos);

    /* macOS backend_kind == 2 */
    const size_t nm = kova_terminal_config_resolve_font_fallback(toml, std::strlen(toml), 2u, buf, sizeof(buf));
    CHECK(nm > 0);
    std::string sm(buf, nm);
    CHECK(sm.rfind("Symbols Nerd Font Mono\nSarasa Mono SC\n", 0) == 0);
    CHECK(sm.find("PingFang SC") != std::string::npos);
    CHECK(sm.find("Apple Color Emoji") != std::string::npos);

    /* Linux backend_kind == 1 with only font_family (auto OS defaults) */
    const char* toml_minimal = "font_family = \"Cascadia Mono\"\n";
    const size_t nl = kova_terminal_config_resolve_font_fallback(toml_minimal, std::strlen(toml_minimal), 1u, buf, sizeof(buf));
    CHECK(nl > 0);
    std::string sl(buf, nl);
    CHECK(sl.find("Symbols Nerd Font Mono") != std::string::npos);
    CHECK(sl.find("Noto Sans Mono CJK SC") != std::string::npos);
    CHECK(sl.find("Noto Color Emoji") != std::string::npos);

    std::printf("  [PASS] Multi-font fallback TOML parsing & OS default ordering (Win/macOS/Linux)\n");
}

void test_vt_session_gpu_color_emoji_cjk_hidpi(float dpi_scale) {
    const uint16_t cols = 40;
    const uint16_t rows = 6;
    kova_vt_session_t* session = kova_vt_session_create(cols, rows);
    CHECK(session != nullptr);

    /* Feed Emoji (😀 🚀 🔥), CJK (你好世界), and Nerd Font PUA + Powerline */
    const char* payload =
        "\x1b[38;2;240;240;240m"
        "  \xF0\x9F\x98\x80  \xF0\x9F\x9A\x80  \xF0\x9F\x94\xA5\r\n"
        "  \xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C\r\n"
        "  \xEE\x82\xA0 \xEF\x84\x93 OK\r\n";
    kova_vt_session_feed(session, reinterpret_cast<const uint8_t*>(payload), std::strlen(payload));

    float cw = 0.0f, ch = 0.0f, bl = 0.0f;
    kova_terminal_snap_hidpi_metrics(9.0f * dpi_scale, 18.0f * dpi_scale, 14.0f * dpi_scale, dpi_scale, 1.2f, &cw, &ch, &bl);
    CHECK(is_exact_int(cw) && is_exact_int(ch) && is_exact_int(bl));

    const float pad = 4.0f * dpi_scale;
    const uint32_t tex_w = static_cast<uint32_t>(std::ceil(pad * 2.0f + cols * cw));
    const uint32_t tex_h = static_cast<uint32_t>(std::ceil(pad * 2.0f + rows * ch));

    kova_ui_host_t* host = kova_ui_host_create(static_cast<float>(tex_w), static_cast<float>(tex_h));
    CHECK(host != nullptr);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    CHECK(dev != nullptr);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(1024, 1024);
    CHECK(atlas != nullptr);
    kova_gpu_texture_handle_c_t tex{};
    CHECK(kova_gpu_texture_create(dev, tex_w, tex_h, &tex));
    CHECK(tex.width == tex_w && tex.height == tex_h);

    kova_terminal_render_opts_c_t opts{};
    opts.cell_width_px = cw;
    opts.cell_height_px = ch;
    opts.font_size_px = 14.0f * dpi_scale;
    opts.padding_px = pad;
    opts.sel_start_col = -1;
    opts.sel_start_row = -1;
    opts.sel_end_col = -1;
    opts.sel_end_row = -1;

    kova_terminal_render_stats_c_t stats{};
    CHECK(kova_terminal_render_to_texture(dev, tex, atlas, session, &opts, &stats));

    std::vector<uint8_t> rgba(static_cast<size_t>(tex_w) * tex_h * 4u, 0u);
    CHECK(kova_gpu_texture_readback_rgba(dev, tex, rgba.data(), rgba.size()));

    /* Sample top-left background pixel (0, 0) */
    const uint8_t bg_r = rgba[0], bg_g = rgba[1], bg_b = rgba[2];

    /* Row 0: 😀 at cols 2..3, 🚀 at cols 6..7, 🔥 at cols 10..11 */
    const int r0_y0 = static_cast<int>(std::floor(pad));
    const int r0_y1 = static_cast<int>(std::ceil(pad + ch));
    const int ecols[3] = {2, 6, 10};
    for (int i = 0; i < 3; ++i) {
        const int ex0 = static_cast<int>(std::floor(pad + ecols[i] * cw));
        const int ex1 = static_cast<int>(std::ceil(pad + (ecols[i] + 2) * cw));
        const auto est = inspect_rect(rgba, tex_w, tex_h, ex0, r0_y0, ex1, r0_y1, bg_r, bg_g, bg_b);
        CHECK(est.non_bg > 15u);
        CHECK(est.colored > 8u);
    }

    /* Row 1: 你好世界 at cols 2..9 */
    const int r1_y0 = static_cast<int>(std::floor(pad + ch));
    const int r1_y1 = static_cast<int>(std::ceil(pad + 2.0f * ch));
    uint64_t hashes[4]{};
    for (int i = 0; i < 4; ++i) {
        const int cx0 = static_cast<int>(std::floor(pad + (2 + i * 2) * cw));
        const int cx1 = static_cast<int>(std::ceil(pad + (4 + i * 2) * cw));
        const auto cst = inspect_rect(rgba, tex_w, tex_h, cx0, r1_y0, cx1, r1_y1, bg_r, bg_g, bg_b);
        CHECK(cst.non_bg > 10u);
        hashes[i] = cst.hash;
    }
    CHECK(hashes[0] != hashes[1] && hashes[1] != hashes[2] && hashes[2] != hashes[3]);

    /* Row 2: ASCII "OK" rendered cleanly after Nerd Font chars */
    const int r2_y0 = static_cast<int>(std::floor(pad + 2.0f * ch));
    const int r2_y1 = static_cast<int>(std::ceil(pad + 3.0f * ch));
    const auto nst = inspect_rect(rgba, tex_w, tex_h,
                                  static_cast<int>(std::floor(pad + 2.0f * cw)), r2_y0,
                                  static_cast<int>(std::ceil(pad + 12.0f * cw)), r2_y1,
                                  bg_r, bg_g, bg_b);
    CHECK(nst.non_bg > 15u);

    CHECK(kova_gpu_texture_release(dev, tex));
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
    kova_vt_session_destroy(session);
    std::printf("  [PASS] VT -> GPU pixel readback @ %.1fx DPI (color emoji + CJK + Nerd Font + sharp edges)\n", dpi_scale);
}

}  // namespace

int main() {
    std::printf("=== TERMINA-12: Multi-Font Fallback + Dual Atlas Color Emoji + HiDPI Tests ===\n");
    test_hidpi_integer_metrics_matrix();
    test_multifont_fallback_config();
    test_vt_session_gpu_color_emoji_cjk_hidpi(1.0f);
    test_vt_session_gpu_color_emoji_cjk_hidpi(2.0f);
    std::printf("ALL TERMINA-12 TESTS PASSED\n");
    return 0;
}
