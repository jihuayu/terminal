// TERMINA-10 Verification Suite:
//   1. Box Drawing (U+2500..U+257F) pixel-grid seam closure (0 1px gaps) at 1.0x/1.2x/1.4x line height & 1.0x/1.5x/2.0x DPI
//   2. Block Elements & Shades (U+2580..U+259F): 1/8th fractions, quadrants, 25%/50%/75% exact coverage
//   3. Braille Patterns (U+2800..U+28FF): exact 2x4 bitmask symmetry
//   4. Powerline & Extra Symbols (U+E0B0..U+E0D4): top/bottom edge flushness & tip alignment
//   5. Opt-in Programming Ligatures + style-boundary check + single-cell cursor breakup + config toggles

#include "kova/ffi/kova_terminal_abi.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL [test_custom_glyphs_ligatures.cpp:%d]: %s\n", line, expr);
        std::exit(1);
    }
}
#define CHECK(expr) check_impl((expr), #expr, __LINE__)

std::vector<uint8_t> rasterize(uint32_t cp, uint32_t w, uint32_t h, float dpi) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * static_cast<size_t>(h), 0u);
    CHECK(kova_terminal_rasterize_custom_glyph_alpha(cp, w, h, dpi, buf.data(), buf.size()));
    return buf;
}

uint32_t count_lit(const std::vector<uint8_t>& buf) {
    uint32_t n = 0;
    for (uint8_t v : buf) {
        if (v > 0) ++n;
    }
    return n;
}

void test_classification() {
    CHECK(kova_terminal_classify_custom_glyph('A') == KOVA_CUSTOM_GLYPH_NONE);
    CHECK(kova_terminal_classify_custom_glyph(0x2500u) == KOVA_CUSTOM_GLYPH_BOX_DRAWING);
    CHECK(kova_terminal_classify_custom_glyph(0x257Fu) == KOVA_CUSTOM_GLYPH_BOX_DRAWING);
    CHECK(kova_terminal_classify_custom_glyph(0x2580u) == KOVA_CUSTOM_GLYPH_BLOCK_ELEMENT);
    CHECK(kova_terminal_classify_custom_glyph(0x259Fu) == KOVA_CUSTOM_GLYPH_BLOCK_ELEMENT);
    CHECK(kova_terminal_classify_custom_glyph(0x2800u) == KOVA_CUSTOM_GLYPH_BRAILLE);
    CHECK(kova_terminal_classify_custom_glyph(0x28FFu) == KOVA_CUSTOM_GLYPH_BRAILLE);
    CHECK(kova_terminal_classify_custom_glyph(0xE0B0u) == KOVA_CUSTOM_GLYPH_POWERLINE);
    CHECK(kova_terminal_classify_custom_glyph(0xE0D4u) == KOVA_CUSTOM_GLYPH_POWERLINE);
    std::cout << "[PASS] Custom glyph Unicode range classification\n";
}

void test_box_drawing_zero_1px_gaps_across_line_heights_and_dpi() {
    struct CellConfig {
        uint32_t w;
        uint32_t h;
        float dpi;
        const char* label;
    };
    const CellConfig configs[] = {
        {8, 16, 1.0f, "1.0x LH @ 1.0x DPI"},
        {8, 19, 1.0f, "1.2x LH @ 1.0x DPI"},
        {8, 22, 1.0f, "1.4x LH @ 1.0x DPI"},
        {12, 24, 1.5f, "1.0x LH @ 1.5x DPI"},
        {12, 29, 1.5f, "1.2x LH @ 1.5x DPI"},
        {12, 34, 1.5f, "1.4x LH @ 1.5x DPI"},
        {16, 32, 2.0f, "1.0x LH @ 2.0x DPI"},
        {16, 38, 2.0f, "1.2x LH @ 2.0x DPI"},
        {16, 45, 2.0f, "1.4x LH @ 2.0x DPI"},
    };

    // Adjacent horizontal pairs: right edge (x = w-1) of left cell MUST match left edge (x = 0) of right cell
    const uint32_t horiz_pairs[][2] = {
        {0x2500u, 0x2500u}, // ─ ─
        {0x250Cu, 0x2500u}, // ┌ ─
        {0x2500u, 0x2510u}, // ─ ┐
        {0x251Cu, 0x2500u}, // ├ ─
        {0x2500u, 0x2524u}, // ─ ┤
        {0x253Cu, 0x2500u}, // ┼ ─
        {0x2501u, 0x2501u}, // ━ ━ (heavy)
        {0x250Fu, 0x2501u}, // ┏ ━
        {0x2550u, 0x2550u}, // ═ ═ (double)
        {0x2554u, 0x2550u}, // ╔ ═
        {0x256Du, 0x2500u}, // ╭ ─ (rounded corner)
        {0x2500u, 0x256Eu}, // ─ ╮ (rounded corner)
    };

    // Adjacent vertical pairs: bottom edge (y = h-1) of top cell MUST match top edge (y = 0) of bottom cell
    const uint32_t vert_pairs[][2] = {
        {0x2502u, 0x2502u}, // │ │
        {0x250Cu, 0x2502u}, // ┌ │
        {0x2502u, 0x2514u}, // │ └
        {0x252Cu, 0x2502u}, // ┬ │
        {0x2502u, 0x2534u}, // │ ┴
        {0x253Cu, 0x2502u}, // ┼ │
        {0x2503u, 0x2503u}, // ┃ ┃ (heavy)
        {0x2551u, 0x2551u}, // ║ ║ (double)
        {0x2554u, 0x2551u}, // ╔ ║
        {0x256Du, 0x2502u}, // ╭ │ (rounded corner)
        {0x2502u, 0x2570u}, // │ ╰ (rounded corner)
    };

    for (const auto& cfg : configs) {
        for (const auto& p : horiz_pairs) {
            auto left = rasterize(p[0], cfg.w, cfg.h, cfg.dpi);
            auto right = rasterize(p[1], cfg.w, cfg.h, cfg.dpi);
            uint32_t edge_lit = 0;
            for (uint32_t y = 0; y < cfg.h; ++y) {
                uint8_t a = left[static_cast<size_t>(y) * cfg.w + (cfg.w - 1u)];
                uint8_t b = right[static_cast<size_t>(y) * cfg.w + 0u];
                CHECK(a == b);
                if (a > 0) ++edge_lit;
            }
            CHECK(edge_lit > 0);
        }
        for (const auto& p : vert_pairs) {
            auto top = rasterize(p[0], cfg.w, cfg.h, cfg.dpi);
            auto bot = rasterize(p[1], cfg.w, cfg.h, cfg.dpi);
            uint32_t edge_lit = 0;
            for (uint32_t x = 0; x < cfg.w; ++x) {
                uint8_t a = top[static_cast<size_t>(cfg.h - 1u) * cfg.w + x];
                uint8_t b = bot[x];
                CHECK(a == b);
                if (a > 0) ++edge_lit;
            }
            CHECK(edge_lit > 0);
        }
        // Diagonals & dashed lines
        CHECK(count_lit(rasterize(0x2571u, cfg.w, cfg.h, cfg.dpi)) > 0);
        CHECK(count_lit(rasterize(0x2572u, cfg.w, cfg.h, cfg.dpi)) > 0);
        CHECK(count_lit(rasterize(0x2573u, cfg.w, cfg.h, cfg.dpi)) > 0);
        CHECK(count_lit(rasterize(0x2504u, cfg.w, cfg.h, cfg.dpi)) > 0);
        CHECK(count_lit(rasterize(0x2506u, cfg.w, cfg.h, cfg.dpi)) > 0);
    }

    std::cout << "[PASS] Box Drawing 0 1px gaps verified across 9 (line-height x DPI) configs\n";
}

void test_block_elements_and_shades() {
    const uint32_t w = 16, h = 32;
    uint32_t prev_lit = 0;
    for (uint32_t cp = 0x2581u; cp <= 0x2588u; ++cp) {
        auto buf = rasterize(cp, w, h, 2.0f);
        uint32_t lit = count_lit(buf);
        CHECK(lit > prev_lit);
        prev_lit = lit;
    }
    CHECK(prev_lit == w * h); // Full block U+2588 covers 100%

    // Exact 25%, 50%, 75% shade coverage on even 16x32 grid
    CHECK(count_lit(rasterize(0x2591u, w, h, 2.0f)) == (w * h) / 4u);
    CHECK(count_lit(rasterize(0x2592u, w, h, 2.0f)) == (w * h) / 2u);
    CHECK(count_lit(rasterize(0x2593u, w, h, 2.0f)) == (w * h * 3u) / 4u);

    // Quadrants: UL (U+2598) + UR (U+259D) + LL (U+2596) + LR (U+2597) = 100% with 0 overlap/gap
    auto ul = rasterize(0x2598u, w, h, 2.0f);
    auto ur = rasterize(0x259Du, w, h, 2.0f);
    auto ll = rasterize(0x2596u, w, h, 2.0f);
    auto lr = rasterize(0x2597u, w, h, 2.0f);
    for (size_t i = 0; i < w * h; ++i) {
        int hits = (ul[i] > 0) + (ur[i] > 0) + (ll[i] > 0) + (lr[i] > 0);
        CHECK(hits == 1);
    }

    std::cout << "[PASS] Block Elements (1/8th fractions, quadrants) & exact 25%/50%/75% shades\n";
}

void test_braille_symmetry() {
    const uint32_t w = 16, h = 32;
    CHECK(count_lit(rasterize(0x2800u, w, h, 2.0f)) == 0u);

    auto full = rasterize(0x28FFu, w, h, 2.0f);
    CHECK(count_lit(full) > 0u);
    // Exact horizontal mirror symmetry across all rows
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            CHECK(full[static_cast<size_t>(y) * w + x] ==
                  full[static_cast<size_t>(y) * w + (w - 1u - x)]);
        }
    }

    // Left-top dot (0x01) vs Right-top dot (0x08) must be exact horizontal mirrors
    auto lt = rasterize(0x2801u, w, h, 2.0f);
    auto rt = rasterize(0x2808u, w, h, 2.0f);
    CHECK(count_lit(lt) > 0u && count_lit(lt) == count_lit(rt));
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            CHECK(lt[static_cast<size_t>(y) * w + x] ==
                  rt[static_cast<size_t>(y) * w + (w - 1u - x)]);
        }
    }

    std::cout << "[PASS] Braille 2x4 dot grid bitmask & mirror symmetry\n";
}

void test_powerline_edge_flushness() {
    const uint32_t sizes[][2] = {{8, 16}, {12, 26}, {16, 34}};
    const float dpis[] = {1.0f, 1.5f, 2.0f};
    for (int i = 0; i < 3; ++i) {
        uint32_t w = sizes[i][0], h = sizes[i][1];
        float dpi = dpis[i];

        // U+E0B0 solid right triangle: flush to top (y=0, x=0), bottom (y=h-1, x=0), and right tip (x=w-1, y=h/2)
        auto right_tri = rasterize(0xE0B0u, w, h, dpi);
        CHECK(right_tri[0] == 255u);
        CHECK(right_tri[static_cast<size_t>(h - 1u) * w + 0u] == 255u);
        CHECK(right_tri[static_cast<size_t>(h / 2u) * w + (w - 1u)] == 255u);

        // U+E0B2 solid left triangle: flush to top (y=0, x=w-1), bottom (y=h-1, x=w-1), and left tip (x=0, y=h/2)
        auto left_tri = rasterize(0xE0B2u, w, h, dpi);
        CHECK(left_tri[w - 1u] == 255u);
        CHECK(left_tri[static_cast<size_t>(h - 1u) * w + (w - 1u)] == 255u);
        CHECK(left_tri[static_cast<size_t>(h / 2u) * w + 0u] == 255u);

        // Thin chevrons, rounded arcs, diagonal corners, extra separators
        CHECK(count_lit(rasterize(0xE0B1u, w, h, dpi)) > 0u);
        CHECK(count_lit(rasterize(0xE0B3u, w, h, dpi)) > 0u);
        CHECK(count_lit(rasterize(0xE0B4u, w, h, dpi)) > 0u);
        CHECK(count_lit(rasterize(0xE0B6u, w, h, dpi)) > 0u);
        CHECK(count_lit(rasterize(0xE0B8u, w, h, dpi)) > 0u);
        CHECK(count_lit(rasterize(0xE0C0u, w, h, dpi)) > 0u);
    }

    std::cout << "[PASS] Powerline & Extra symbols flush to top/bottom cell edges\n";
}

void test_ligatures_style_equality_and_cursor_breakup() {
    kova_vt_session_t* vt = kova_vt_session_create(40, 4);
    CHECK(vt != nullptr);

    // Row 0: "a -> b === c <!-- d |> e"
    // Indices: -> at 2, === at 7, <!-- at 13, |> at 20
    const char* line0 = "a -> b === c <!-- d |> e\r\n";
    CHECK(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(line0), std::strlen(line0)));

    // Row 1: style boundary inside "==" (first '=' red, second '=' green) -> MUST NOT coalesce!
    const char* line1 = "\x1b[31m=\x1b[32m=\x1b[0m\r\n";
    CHECK(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(line1), std::strlen(line1)));

    // Cursor is currently on row 2, so all row-0 ligatures coalesce cleanly
    CHECK(kova_terminal_match_ligature_at(vt, 0, 2) == 2u);  // ->
    CHECK(kova_terminal_match_ligature_at(vt, 0, 7) == 3u);  // ===
    CHECK(kova_terminal_match_ligature_at(vt, 0, 13) == 4u); // <!--
    CHECK(kova_terminal_match_ligature_at(vt, 0, 20) == 2u); // |>
    // Style boundary on row 1 col 0 breaks ligature
    CHECK(kova_terminal_match_ligature_at(vt, 1, 0) == 0u);

    // Single-cell cursor breakup: move cursor into each cell of "===" (cols 7, 8, 9 -> 1-based 8, 9, 10)
    const char* move_c7 = "\x1b[1;8H";
    CHECK(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(move_c7), std::strlen(move_c7)));
    CHECK(kova_terminal_match_ligature_at(vt, 0, 7) == 0u);
    CHECK(kova_terminal_match_ligature_at(vt, 0, 2) == 2u); // Other ligatures unaffected!

    const char* move_c8 = "\x1b[1;9H";
    CHECK(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(move_c8), std::strlen(move_c8)));
    CHECK(kova_terminal_match_ligature_at(vt, 0, 7) == 0u);

    const char* move_c9 = "\x1b[1;10H";
    CHECK(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(move_c9), std::strlen(move_c9)));
    CHECK(kova_terminal_match_ligature_at(vt, 0, 7) == 0u);

    // Hide cursor -> ligature coalesces again!
    const char* hide_cur = "\x1b[?25l";
    CHECK(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(hide_cur), std::strlen(hide_cur)));
    CHECK(kova_terminal_match_ligature_at(vt, 0, 7) == 3u);

    // Config toggles: custom_glyphs & ligatures
    const std::string toml = "custom_glyphs = false\nligatures = true\n";
    kova_terminal_config_snapshot_c_t cfg{};
    uint32_t err_line = 0;
    char err_buf[128]{};
    CHECK(kova_terminal_config_parse_toml(toml.data(), toml.size(), &cfg, nullptr, 0, nullptr, 0,
                                          &err_line, err_buf, sizeof(err_buf)));
    CHECK(!cfg.custom_glyphs);
    CHECK(cfg.ligatures);

    kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();
    CHECK(r2 != nullptr);
    CHECK(kova_terminal_renderer_v2_set_glyph_opts(r2, cfg.custom_glyphs, cfg.ligatures));
    kova_terminal_renderer_v2_destroy(r2);
    kova_vt_session_destroy(vt);

    std::cout << "[PASS] Programming ligatures (2/3/4-char), style boundaries, cursor breakup & config toggles\n";
}

} // namespace

int main() {
    test_classification();
    test_box_drawing_zero_1px_gaps_across_line_heights_and_dpi();
    test_block_elements_and_shades();
    test_braille_symmetry();
    test_powerline_edge_flushness();
    test_ligatures_style_equality_and_cursor_breakup();
    std::cout << "ALL TERMINA-10 CUSTOM GLYPHS & LIGATURES TESTS PASSED!\n";
    return 0;
}
