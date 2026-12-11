#include <kova/ffi/kova_terminal_abi.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define CHECK(cond)                                                                             \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
            std::exit(1);                                                                       \
        }                                                                                       \
    } while (0)

static void feed_str(kova_vt_session_t* s, const std::string& data) {
    CHECK(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(data.data()), data.size()));
}

static std::string drain_reply(kova_vt_session_t* s) {
    uint8_t buf[1024];
    std::string out;
    for (;;) {
        size_t n = kova_vt_session_drain_pty_reply(s, buf, sizeof(buf));
        if (n == 0) break;
        out.append(reinterpret_cast<const char*>(buf), n);
    }
    return out;
}

static kova_vt_cell_c_t get_cell(kova_vt_session_t* s, uint32_t c, uint32_t r) {
    kova_vt_state_snapshot_c_t snap{};
    CHECK(kova_vt_session_snapshot_state(s, &snap));
    std::vector<kova_vt_cell_c_t> row(snap.cols);
    CHECK(kova_vt_session_read_row(s, r, row.data(), row.size()));
    return row[c];
}

static void test_cell_abi_size() {
    static_assert(sizeof(kova_vt_cell_c_t) == 16, "VtCellC must stay 16 bytes compact!");
    CHECK(sizeof(kova_vt_cell_c_t) == 16);
}

static void test_osc_10_11_12_and_reset() {
    kova_vt_session_t* s = kova_vt_session_create(40, 10);
    CHECK(s != nullptr);

    // Sync baseline theme colors
    CHECK(kova_vt_session_set_theme_colors(s, 0xe6edf3, 0x0d1117, 0xf1fa8c));

    // Query OSC 10 (ST), OSC 11 (BEL), OSC 12 (ST)
    feed_str(s, "\x1b]10;?\x1b\\\x1b]11;?\x07\x1b]12;?\x1b\\");
    std::string rep = drain_reply(s);
    std::string exp = "\x1b]10;rgb:e6e6/eded/f3f3\x1b\\"
                      "\x1b]11;rgb:0d0d/1111/1717\x07"
                      "\x1b]12;rgb:f1f1/fafa/8c8c\x1b\\";
    CHECK(rep == exp);

    // Single-frame duplicate query dedupe guard: identical OSC 11;? twice in one feed -> 1 reply
    feed_str(s, "\x1b]11;?\x07\x1b]11;?\x07");
    std::string dedup_rep = drain_reply(s);
    CHECK(dedup_rep == "\x1b]11;rgb:0d0d/1111/1717\x07");

    // Write default text, then dynamically change OSC 10/11/12
    feed_str(s, "Hello");
    CHECK(get_cell(s, 0, 0).fg_rgb == 0xe6edf3);
    CHECK(get_cell(s, 0, 0).bg_rgb == 0x0d1117);

    feed_str(s, "\x1b]10;#112233\x1b\\\x1b]11;rgb:4444/5555/6666\x07\x1b]12;rgb:aa/bb/cc\x1b\\");
    uint32_t fg = 0, bg = 0, cur = 0;
    CHECK(kova_vt_session_get_dynamic_colors(s, &fg, &bg, &cur));
    CHECK(fg == 0x112233);
    CHECK(bg == 0x445566);
    CHECK(cur == 0xaabbcc);

    // Active screen cells recolored dynamically
    CHECK(get_cell(s, 0, 0).fg_rgb == 0x112233);
    CHECK(get_cell(s, 0, 0).bg_rgb == 0x445566);

    // Query reflects new values
    feed_str(s, "\x1b]10;?\x07\x1b]11;?\x1b\\\x1b]12;?\x07");
    std::string rep2 = drain_reply(s);
    CHECK(rep2 == "\x1b]10;rgb:1111/2222/3333\x07"
                  "\x1b]11;rgb:4444/5555/6666\x1b\\"
                  "\x1b]12;rgb:aaaa/bbbb/cccc\x07");

    // Reset via OSC 110 / 111 / 112 (no trailing semicolon)
    feed_str(s, "\x1b]110\x1b\\\x1b]111\x07\x1b]112\x1b\\");
    CHECK(kova_vt_session_get_dynamic_colors(s, &fg, &bg, &cur));
    CHECK(fg == 0xe6edf3);
    CHECK(bg == 0x0d1117);
    CHECK(cur == 0xf1fa8c);
    CHECK(get_cell(s, 0, 0).fg_rgb == 0xe6edf3);
    CHECK(get_cell(s, 0, 0).bg_rgb == 0x0d1117);

    kova_vt_session_destroy(s);
}

static void test_osc_4_and_104() {
    kova_vt_session_t* s = kova_vt_session_create(40, 10);
    CHECK(s != nullptr);

    uint32_t orig1 = kova_vt_session_get_palette_color(s, 1);
    uint32_t orig200 = kova_vt_session_get_palette_color(s, 200);
    CHECK(orig1 == 0xff5555);

    // Multi-pair query
    feed_str(s, "\x1b]4;1;?;2;?\x1b\\");
    std::string rep = drain_reply(s);
    CHECK(rep == "\x1b]4;1;rgb:ffff/5555/5555\x1b\\\x1b]4;2;rgb:5050/fafa/7b7b\x1b\\");

    // Write text with ANSI red (31) and 256-color index 200
    feed_str(s, "\x1b[31mR\x1b[38;5;200mP\x1b[0m");
    CHECK(get_cell(s, 0, 0).fg_rgb == orig1);
    CHECK(get_cell(s, 1, 0).fg_rgb == orig200);

    // Multi-pair OSC 4 set (#rrggbb + rgb:rr/gg/bb)
    feed_str(s, "\x1b]4;1;#aa1122;200;rgb:12/34/56\x07");
    CHECK(kova_vt_session_get_palette_color(s, 1) == 0xaa1122);
    CHECK(kova_vt_session_get_palette_color(s, 200) == 0x123456);
    CHECK(get_cell(s, 0, 0).fg_rgb == 0xaa1122);
    CHECK(get_cell(s, 1, 0).fg_rgb == 0x123456);

    // Verify new SGR 31 picks up updated palette entry
    feed_str(s, "\x1b[31mQ");
    CHECK(get_cell(s, 2, 0).fg_rgb == 0xaa1122);

    // Reset single index 1 via OSC 104;1 (index 200 stays custom)
    feed_str(s, "\x1b]104;1\x1b\\");
    CHECK(kova_vt_session_get_palette_color(s, 1) == orig1);
    CHECK(kova_vt_session_get_palette_color(s, 200) == 0x123456);
    CHECK(get_cell(s, 0, 0).fg_rgb == orig1);

    // Reset ALL 256 entries via OSC 104 (no semicolon)
    feed_str(s, "\x1b]104\x1b\\");
    CHECK(kova_vt_session_get_palette_color(s, 200) == orig200);
    CHECK(get_cell(s, 1, 0).fg_rgb == orig200);

    kova_vt_session_destroy(s);
}

static void test_colon_rich_sgr_and_hyperlink_coexistence() {
    kova_vt_session_t* s = kova_vt_session_create(60, 10);
    CHECK(s != nullptr);

    // Colon 38:2::r:g:b, 48:2::r:g:b, 4:3 undercurl, 58:2::255:0:0, 9 strike, 53 overline
    feed_str(s, "\x1b[38:2::10:20:30;48:2::40:50:60;4:3;58:2::255:16:32;9;53mA\x1b[0m");
    kova_vt_cell_c_t c0 = get_cell(s, 0, 0);
    CHECK(c0.codepoint == 'A');
    CHECK(c0.fg_rgb == 0x0a141e);
    CHECK(c0.bg_rgb == 0x28323c);
    CHECK((c0.attrs & 8) != 0); // ATTR_UNDERLINE
    CHECK((c0.attrs & KOVA_VT_ATTR_STRIKETHROUGH) != 0);
    uint8_t ul_st = 0;
    bool has_ul_c = false;
    uint32_t ul_rgb = 0;
    bool overline = false;
    CHECK(kova_vt_session_get_cell_decor(s, 0, 0, &ul_st, &has_ul_c, &ul_rgb, &overline));
    CHECK(ul_st == KOVA_VT_UL_CURLY);
    CHECK(has_ul_c == true);
    CHECK(ul_rgb == 0xff1020);
    CHECK(overline == true);

    // Test all underline variants 4:0, 4:1, 4:2, 21, 4:4, 4:5, 24 + 58:5:n + 58;2;r;g;b + 59 reset
    feed_str(s, "\x1b[4:1m1\x1b[4:2m2\x1b[24;21mD\x1b[4:4;58:5:196m.\x1b[4:5;58;2;0;200;100m-\x1b[59mR\x1b[4:0m0");
    CHECK(kova_vt_session_get_cell_decor(s, 1, 0, &ul_st, &has_ul_c, &ul_rgb, &overline));
    CHECK(ul_st == KOVA_VT_UL_SINGLE && !has_ul_c && !overline);

    CHECK(kova_vt_session_get_cell_decor(s, 2, 0, &ul_st, &has_ul_c, &ul_rgb, &overline));
    CHECK(ul_st == KOVA_VT_UL_DOUBLE);

    CHECK(kova_vt_session_get_cell_decor(s, 3, 0, &ul_st, &has_ul_c, &ul_rgb, &overline));
    CHECK(ul_st == KOVA_VT_UL_DOUBLE);

    CHECK(kova_vt_session_get_cell_decor(s, 4, 0, &ul_st, &has_ul_c, &ul_rgb, &overline));
    CHECK(ul_st == KOVA_VT_UL_DOTTED && has_ul_c && ul_rgb == kova_vt_session_get_palette_color(s, 196));

    CHECK(kova_vt_session_get_cell_decor(s, 5, 0, &ul_st, &has_ul_c, &ul_rgb, &overline));
    CHECK(ul_st == KOVA_VT_UL_DASHED && has_ul_c && ul_rgb == 0x00c864);

    CHECK(kova_vt_session_get_cell_decor(s, 6, 0, &ul_st, &has_ul_c, &ul_rgb, &overline));
    CHECK(ul_st == KOVA_VT_UL_DASHED && !has_ul_c);

    CHECK(kova_vt_session_get_cell_decor(s, 7, 0, &ul_st, &has_ul_c, &ul_rgb, &overline));
    CHECK(ul_st == KOVA_VT_UL_NONE && (get_cell(s, 7, 0).attrs & 8) == 0);

    // Dim (2/22), Hidden (8/28), Strike (9/29), Overline (53/55)
    feed_str(s, "\r\n\x1b[2mD\x1b[22mN\x1b[8mS\x1b[28mV\x1b[9mK\x1b[29mU\x1b[53mO\x1b[55mP");
    CHECK((get_cell(s, 0, 1).attrs & 2) != 0);
    CHECK((get_cell(s, 1, 1).attrs & 2) == 0);
    CHECK((get_cell(s, 2, 1).attrs & KOVA_VT_ATTR_HIDDEN) != 0 && get_cell(s, 2, 1).codepoint == 'S');
    CHECK((get_cell(s, 3, 1).attrs & KOVA_VT_ATTR_HIDDEN) == 0);
    CHECK((get_cell(s, 4, 1).attrs & KOVA_VT_ATTR_STRIKETHROUGH) != 0);
    CHECK((get_cell(s, 5, 1).attrs & KOVA_VT_ATTR_STRIKETHROUGH) == 0);
    CHECK(kova_vt_session_get_cell_decor(s, 6, 1, &ul_st, &has_ul_c, &ul_rgb, &overline));
    CHECK(overline == true);
    CHECK(kova_vt_session_get_cell_decor(s, 7, 1, &ul_st, &has_ul_c, &ul_rgb, &overline));
    CHECK(overline == false);

    // Coexistence with OSC 8 hyperlink (VtCellC.reserved stays pure hyperlink slot!)
    feed_str(s, "\r\n\x1b]8;;https://example.com\x1b\\\x1b[4:3;58:2::255:0:0mL\x1b[0m\x1b]8;;\x1b\\");
    char uri_buf[128] = {};
    size_t uri_len = kova_vt_session_cell_hyperlink(s, 0, 2, uri_buf, sizeof(uri_buf));
    CHECK(uri_len == std::strlen("https://example.com"));
    CHECK(std::strcmp(uri_buf, "https://example.com") == 0);
    CHECK(kova_vt_session_get_cell_decor(s, 0, 2, &ul_st, &has_ul_c, &ul_rgb, &overline));
    CHECK(ul_st == KOVA_VT_UL_CURLY && has_ul_c && ul_rgb == 0xff0000);

    kova_vt_session_destroy(s);
}

static bool px_near(const uint8_t* px, uint8_t r, uint8_t g, uint8_t b, int tol = 18) {
    int dr = static_cast<int>(px[0]) - static_cast<int>(r);
    int dg = static_cast<int>(px[1]) - static_cast<int>(g);
    int db = static_cast<int>(px[2]) - static_cast<int>(b);
    return (dr >= -tol && dr <= tol) && (dg >= -tol && dg <= tol) && (db >= -tol && db <= tol);
}

static void test_gpu_pixel_rendering() {
    kova_ui_host_t* host = kova_ui_host_create(320.0f, 200.0f);
    CHECK(host != nullptr);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    CHECK(dev != nullptr);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(512, 512);
    CHECK(atlas != nullptr);

    const uint32_t cols = 20;
    const uint32_t rows = 8;
    const uint32_t cw = 10;
    const uint32_t ch = 16;
    const uint32_t pad = 4;
    const uint32_t tex_w = pad * 2 + cols * cw;
    const uint32_t tex_h = pad * 2 + rows * ch;

    kova_gpu_texture_handle_c_t tex{};
    CHECK(kova_gpu_texture_create(dev, tex_w, tex_h, &tex));

    kova_vt_session_t* s = kova_vt_session_create(cols, rows);
    CHECK(s != nullptr);
    kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();
    CHECK(r2 != nullptr);

    // Hide cursor so cursor never overlaps tested decoration pixels
    feed_str(s, "\x1b[?25l");
    // Row 0: Red undercurl across 4 space cells (clean wave readback with zero glyph overlap)
    feed_str(s, "\x1b[1;1H\x1b[4:3;58:2::255:0:0m    \x1b[0m");
    // Row 1: Yellow double underline across 4 space cells
    feed_str(s, "\x1b[2;1H\x1b[4:2;58:2::255:220:0m    \x1b[0m");
    // Row 2: Cyan dotted (cols 0..3) and Magenta dashed (cols 5..8)
    feed_str(s, "\x1b[3;1H\x1b[4:4;58:2::0:220:255m    \x1b[0m \x1b[4:5;58:2::255:0:255m    \x1b[0m");
    // Row 3: Green strikethrough on space cells
    feed_str(s, "\x1b[4;1H\x1b[38:2::0:255:0;9m    \x1b[0m");
    // Row 4: Blue overline on space cells
    feed_str(s, "\x1b[5;1H\x1b[38:2::64:160:255;53m    \x1b[0m");
    // Row 5: Normal white 'H' at col 0 vs Dim white 'H' at col 2
    feed_str(s, "\x1b[6;1H\x1b[38:2::255:255:255mH\x1b[0m \x1b[2;38:2::255:255:255mH\x1b[0m");
    // Row 6: Hidden white 'X' at col 0 on dark bg
    feed_str(s, "\x1b[7;1H\x1b[8;38:2::255:255:255mX\x1b[0m");

    kova_terminal_render_opts_c_t opts{};
    opts.cell_width_px = static_cast<float>(cw);
    opts.cell_height_px = static_cast<float>(ch);
    opts.font_size_px = 13.0f;
    opts.padding_px = static_cast<float>(pad);
    opts.sel_start_col = -1;
    opts.sel_start_row = -1;
    opts.sel_end_col = -1;
    opts.sel_end_row = -1;

    kova_terminal_render_v2_stats_c_t stats{};
    CHECK(kova_terminal_renderer_v2_render_incremental(
        r2, dev, tex, atlas, s, &opts, 100, 50, 1, 1, &stats));

    std::vector<uint8_t> rgba(static_cast<size_t>(tex_w) * tex_h * 4);
    CHECK(kova_gpu_texture_readback_rgba(dev, tex, rgba.data(), rgba.size()));

    auto pixel_at = [&](uint32_t x, uint32_t y) -> const uint8_t* {
        return rgba.data() + (static_cast<size_t>(y) * tex_w + x) * 4;
    };

    // 1. Row 0: Red Undercurl must hit >= 3 distinct Y pixel rows (sinusoidal wave, not flat bar!)
    int red_rows_hit = 0;
    for (uint32_t dy = ch - 5; dy < ch; ++dy) {
        uint32_t py = pad + 0 * ch + dy;
        int red_cnt = 0;
        for (uint32_t px = pad; px < pad + 4 * cw; ++px) {
            if (px_near(pixel_at(px, py), 255, 0, 0)) red_cnt++;
        }
        if (red_cnt > 0) red_rows_hit++;
    }
    CHECK(red_rows_hit >= 3);

    // 2. Row 1: Yellow Double Underline must have top band, clear gap row, and bottom band
    uint32_t r1_top_y = pad + 1 * ch + ch - 4;
    uint32_t r1_gap_y = pad + 1 * ch + ch - 3;
    uint32_t r1_bot_y = pad + 1 * ch + ch - 2;
    CHECK(px_near(pixel_at(pad + 5, r1_top_y), 255, 220, 0));
    CHECK(px_near(pixel_at(pad + 5, r1_gap_y), 0x0d, 0x11, 0x17));
    CHECK(px_near(pixel_at(pad + 5, r1_bot_y), 255, 220, 0));

    // 3. Row 2: Dotted & Dashed must have BOTH colored pixels and background gaps along the underline row
    uint32_t r2_ul_y = pad + 2 * ch + ch - 2;
    int cyan_on = 0, cyan_off = 0;
    for (uint32_t px = pad; px < pad + 4 * cw; ++px) {
        if (px_near(pixel_at(px, r2_ul_y), 0, 220, 255)) cyan_on++;
        else if (px_near(pixel_at(px, r2_ul_y), 0x0d, 0x11, 0x17)) cyan_off++;
    }
    CHECK(cyan_on > 4 && cyan_off > 4);

    int mag_on = 0, mag_off = 0;
    for (uint32_t px = pad + 5 * cw; px < pad + 9 * cw; ++px) {
        if (px_near(pixel_at(px, r2_ul_y), 255, 0, 255)) mag_on++;
        else if (px_near(pixel_at(px, r2_ul_y), 0x0d, 0x11, 0x17)) mag_off++;
    }
    CHECK(mag_on > 4 && mag_off > 4);

    // 4. Row 3: Green Strikethrough at vertical middle
    uint32_t r3_mid_y = pad + 3 * ch + ch / 2;
    CHECK(px_near(pixel_at(pad + 5, r3_mid_y), 0, 255, 0));

    // 5. Row 4: Blue Overline at top of cell
    uint32_t r4_top_y = pad + 4 * ch + 1;
    CHECK(px_near(pixel_at(pad + 5, r4_top_y), 64, 160, 255));

    // 6. Row 5: Dim 'H' max brightness strictly < Normal 'H' max brightness, and strictly > bg
    auto max_r_in_cell = [&](uint32_t c, uint32_t r) -> int {
        int mx = 0;
        for (uint32_t dy = 0; dy < ch; ++dy) {
            for (uint32_t dx = 0; dx < cw; ++dx) {
                int v = pixel_at(pad + c * cw + dx, pad + r * ch + dy)[0];
                if (v > mx) mx = v;
            }
        }
        return mx;
    };
    int norm_mx = max_r_in_cell(0, 5);
    int dim_mx = max_r_in_cell(2, 5);
    CHECK(norm_mx > 180);
    CHECK(dim_mx > 60 && dim_mx < norm_mx - 30);

    // 7. Row 6: Hidden 'X' must have ZERO foreground pixels, yet cell codepoint stays 'X'
    CHECK(get_cell(s, 0, 6).codepoint == 'X');
    for (uint32_t dy = 0; dy < ch; ++dy) {
        for (uint32_t dx = 0; dx < cw; ++dx) {
            CHECK(px_near(pixel_at(pad + dx, pad + 6 * ch + dy), 0x0d, 0x11, 0x17, 2));
        }
    }

    // 8. Incremental == Full Repaint Pixel Parity
    kova_gpu_texture_handle_c_t full_tex{};
    CHECK(kova_gpu_texture_create(dev, tex_w, tex_h, &full_tex));
    kova_terminal_render_stats_c_t fstats{};
    CHECK(kova_terminal_render_to_texture(dev, full_tex, atlas, s, &opts, &fstats));
    std::vector<uint8_t> full_rgba(rgba.size());
    CHECK(kova_gpu_texture_readback_rgba(dev, full_tex, full_rgba.data(), full_rgba.size()));
    CHECK(std::memcmp(rgba.data(), full_rgba.data(), rgba.size()) == 0);

    // 9. OSC 11 live background change + OSC 111 reset reflected on GPU texture
    feed_str(s, "\x1b]11;#204060\x1b\\");
    CHECK(kova_terminal_renderer_v2_render_incremental(
        r2, dev, tex, atlas, s, &opts, 110, 50, 2, 2, &stats));
    CHECK(kova_gpu_texture_readback_rgba(dev, tex, rgba.data(), rgba.size()));
    CHECK(px_near(pixel_at(pad + 15 * cw, pad + 7 * ch + 4), 0x20, 0x40, 0x60, 2));

    feed_str(s, "\x1b]111\x1b\\");
    CHECK(kova_terminal_renderer_v2_render_incremental(
        r2, dev, tex, atlas, s, &opts, 120, 50, 3, 3, &stats));
    CHECK(kova_gpu_texture_readback_rgba(dev, tex, rgba.data(), rgba.size()));
    CHECK(px_near(pixel_at(pad + 15 * cw, pad + 7 * ch + 4), 0x0d, 0x11, 0x17, 2));

    kova_gpu_texture_release(dev, full_tex);
    kova_gpu_texture_release(dev, tex);
    kova_terminal_renderer_v2_destroy(r2);
    kova_vt_session_destroy(s);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
}

int main() {
    test_cell_abi_size();
    test_osc_10_11_12_and_reset();
    test_osc_4_and_104();
    test_colon_rich_sgr_and_hyperlink_coexistence();
    test_gpu_pixel_rendering();
    std::printf("ALL TERMINA-8 DYNAMIC COLORS & RICH SGR TESTS PASSED!\n");
    return 0;
}
