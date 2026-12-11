#include "kova/ffi/kova_terminal_abi.h"

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr uint8_t kAttrWideCont = 0x20u;

void check(bool cond, const char* msg) {
    if (!cond) {
        throw std::runtime_error(std::string("vt_dec_modes check failed: ") + msg);
    }
}

void feed(kova_vt_session_t* s, std::string_view sv) {
    check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(sv.data()), sv.size()),
          "kova_vt_session_feed failed");
}

std::string drain_reply(kova_vt_session_t* s) {
    uint8_t buf[256]{};
    const size_t n = kova_vt_session_drain_pty_reply(s, buf, sizeof(buf));
    return std::string(reinterpret_cast<const char*>(buf), n);
}

std::string read_row_text(kova_vt_session_t* s, uint32_t row) {
    char buf[512]{};
    (void)kova_terminal_project_a11y_row(s, row, buf, sizeof(buf));
    return std::string(buf);
}

std::vector<kova_vt_cell_c_t> read_row_cells(kova_vt_session_t* s, uint32_t row, uint32_t cols) {
    std::vector<kova_vt_cell_c_t> cells(cols);
    check(kova_vt_session_read_row(s, row, cells.data(), cols), "read_row");
    return cells;
}

void assert_wide_invariants(kova_vt_session_t* s, uint32_t cols, uint32_t rows, const char* ctx) {
    for (uint32_t r = 0; r < rows; ++r) {
        auto row = read_row_cells(s, r, cols);
        for (uint32_t c = 0; c < cols; ++c) {
            const bool is_cont = (row[c].attrs & kAttrWideCont) != 0;
            if (is_cont) {
                check(c > 0 && row[c - 1].width == 2u && (row[c - 1].attrs & kAttrWideCont) == 0, ctx);
            }
            if (row[c].width == 2u) {
                check(c + 1 < cols && (row[c + 1].attrs & kAttrWideCont) != 0 && row[c + 1].width == 0u, ctx);
            }
        }
    }
}

void test_decawm_pending_wrap_and_decom_and_irm() {
    // 1. DECAWM (?7h/l) + exact bottom-right cell zero-scroll pending_wrap + BS semantics
    {
        kova_vt_session_t* s = kova_vt_session_create(8, 3);
        // Write all 24 cells cleanly -> bottom-right cell MUST NOT scroll!
        feed(s, "AAAAAAAABBBBBBBBCCCCCCCC");
        kova_scrollback_stats_c_t sb{};
        check(kova_vt_session_scrollback_stats(s, &sb) && sb.active_lines == 0u,
              "writing bottom-right cell under DECAWM must not scroll immediately");
        check(read_row_text(s, 0) == "AAAAAAAA" && read_row_text(s, 1) == "BBBBBBBB" &&
                  read_row_text(s, 2) == "CCCCCCCC",
              "all 3 rows filled without premature scroll");
        kova_vt_state_snapshot_c_t snap{};
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 2u && snap.cursor_col == 7u,
              "cursor rests at bottom-right cell in pending_wrap state");

        // BS from pending_wrap clears pending_wrap without moving left -> next char overwrites col 7 without scrolling!
        feed(s, "\bZ");
        check(kova_vt_session_scrollback_stats(s, &sb) && sb.active_lines == 0u,
              "BS from pending_wrap + print overwrites last col without scrolling");
        check(read_row_text(s, 2) == "CCCCCCCZ", "BS from pending_wrap replaced col 7 cleanly");

        // Now print one more char 'Q' while pending_wrap is set -> triggers wrap & 1-line scroll!
        feed(s, "Q");
        check(kova_vt_session_scrollback_stats(s, &sb) && sb.active_lines == 1u,
              "next printable char after pending_wrap wraps and scrolls 1 row");
        check(read_row_text(s, 0) == "BBBBBBBB" && read_row_text(s, 1) == "CCCCCCCZ" &&
                  read_row_text(s, 2) == "Q",
              "wrapped char landed at col 0 of newly scrolled bottom row");

        // Disable DECAWM (?7l): writing past right margin overwrites col 7 in place, zero scroll!
        feed(s, "\x1b[?7l\x1b[3;1H0123456789XYZ");
        check(kova_vt_session_scrollback_stats(s, &sb) && sb.active_lines == 1u,
              "DECAWM off (?7l) never wraps or scrolls");
        check(read_row_text(s, 2) == "0123456Z", "DECAWM off overwrote right margin cell in place");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 2u && snap.cursor_col == 7u,
              "cursor clamped at right margin with DECAWM off");

        // Re-enable DECAWM (?7h) and verify CSI K clears pending_wrap cleanly
        feed(s, "\x1b[?7h\x1b[1;1H12345678\x1b[K!");
        check(read_row_text(s, 0) == "1234567!", "CSI K cleared pending_wrap so '!' overwrote col 7");
        kova_vt_session_destroy(s);
    }

    // 2. DECOM (?6h/l) Origin Mode
    {
        kova_vt_session_t* s = kova_vt_session_create(16, 6);
        feed(s, "\x1b[2;5r"); // scroll_top=1, scroll_bottom=4
        feed(s, "\x1b[?6h");  // DECOM on -> homes cursor to (scroll_top=1, col=0)
        kova_vt_state_snapshot_c_t snap{};
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 1u && snap.cursor_col == 0u,
              "DECOM on homes cursor to scroll_top");
        feed(s, "\x1b[1;4H"); // relative (1,4) -> absolute (row=1, col=3)
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 1u && snap.cursor_col == 3u,
              "CUP under DECOM is relative to scroll_top");
        feed(s, "\x1b[99;2H"); // clamped to scroll_bottom=4
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 4u && snap.cursor_col == 1u,
              "CUP under DECOM clamps to scroll_bottom");
        feed(s, "\x1b[2d"); // VPA relative -> row 2
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 2u && snap.cursor_col == 1u,
              "VPA under DECOM is relative to scroll_top");
        feed(s, "\x1b[99A"); // CUU clamped to scroll_top=1
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 1u,
              "CUU under DECOM clamps to scroll_top");
        feed(s, "\x1b[?6l"); // DECOM off -> homes to (0,0)
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 0u && snap.cursor_col == 0u,
              "DECOM off homes cursor to (0,0)");
        feed(s, "\x1b[6;1H");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 5u,
              "CUP reaches row 5 after DECOM off");
        kova_vt_session_destroy(s);
    }

    // 3. IRM (CSI 4h/l) Insert/Replace Mode + CJK wide boundary sanitization
    {
        kova_vt_session_t* s = kova_vt_session_create(10, 3);
        feed(s, "A中文B"); // 0='A', 1-2='中', 3-4='文', 5='B'
        // Cursor at col 2 (right half of '中'), enable IRM, insert 'X' -> sanitizes '中', shifts right!
        feed(s, "\x1b[1;3H\x1b[4hX");
        assert_wide_invariants(s, 10, 3, "IRM ASCII insert on wide right half");
        auto r0 = read_row_cells(s, 0, 10);
        check(r0[0].codepoint == 'A' && r0[1].codepoint == ' ' && r0[2].codepoint == 'X' &&
                  r0[4].codepoint == 0x6587u && r0[4].width == 2u && r0[6].codepoint == 'B',
              "IRM sanitized split wide char and shifted right cleanly");
        // Insert wide '你' at col 0 under IRM -> shifts entire row right by 2 with right-margin wide safety!
        feed(s, "\x1b[1;1H你");
        assert_wide_invariants(s, 10, 3, "IRM CJK insert at col 0");
        r0 = read_row_cells(s, 0, 10);
        check(r0[0].codepoint == 0x4f60u && r0[0].width == 2u && r0[2].codepoint == 'A' &&
                  r0[4].codepoint == 'X' && r0[6].codepoint == 0x6587u && r0[8].codepoint == 'B',
              "IRM inserted CJK wide char shifting existing cells right by 2");
        // Disable IRM -> normal overwrite
        feed(s, "\x1b[4l\x1b[1;3H!");
        r0 = read_row_cells(s, 0, 10);
        check(r0[2].codepoint == '!' && r0[4].codepoint == 'X', "IRM off (CSI 4l) restores replace mode");
        kova_vt_session_destroy(s);
    }
}

void test_decscusr_cursor_shapes_and_rendering() {
    kova_ui_host_t* host = kova_ui_host_create(320.0f, 160.0f);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(256, 256);
    kova_gpu_texture_handle_c_t tex_inc{}, tex_full{};
    check(kova_gpu_texture_create(dev, 160, 80, &tex_inc), "create inc tex");
    check(kova_gpu_texture_create(dev, 160, 80, &tex_full), "create full tex");

    kova_vt_session_t* s = kova_vt_session_create(16, 4);
    check(kova_vt_session_cursor_style(s) == 0u, "default DECSCUSR is 0");
    for (uint32_t st = 0; st <= 6; ++st) {
        std::string seq = "\x1b[" + std::to_string(st) + " q";
        feed(s, seq);
        check(kova_vt_session_cursor_style(s) == st, "DECSCUSR parsed exact style 0..6");
    }
    feed(s, "\x1b[9 q");
    check(kova_vt_session_cursor_style(s) == 6u, "invalid DECSCUSR > 6 ignored");

    // Put cursor at (row=0, col=0) over 'M' and verify Block (2), Underline (4), Beam (6) geometry + inc==full!
    feed(s, "\x1b[1;1HM\x1b[1;1H");
    const kova_terminal_render_opts_c_t opts{10.0f, 20.0f, 13.0f, 0.0f, -1, -1, -1, -1};
    kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();
    std::vector<uint8_t> px_inc(160u * 80u * 4u), px_full(160u * 80u * 4u);

    auto pixel_is_cursor = [&](const std::vector<uint8_t>& buf, uint32_t x, uint32_t y) {
        const size_t off = (static_cast<size_t>(y) * 160u + x) * 4u;
        // Cursor RGB is 0xf1fa8c (bright yellow-green: R>200, G>200)
        return buf[off + 0] >= 200u && buf[off + 1] >= 200u;
    };

    // 1. Block cursor (DECSCUSR 2): cell (0,0) [0..9, 0..19] has yellow block background + inverted dark ink!
    feed(s, "\x1b[2 q");
    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex_inc, atlas, s, &opts, 1000, 100, 0, 1, nullptr),
          "render block inc");
    check(kova_terminal_render_to_texture(dev, tex_full, atlas, s, &opts, nullptr), "render block full");
    check(kova_gpu_texture_readback_rgba(dev, tex_inc, px_inc.data(), px_inc.size()) &&
              kova_gpu_texture_readback_rgba(dev, tex_full, px_full.data(), px_full.size()),
          "readback block");
    check(px_inc == px_full, "DECSCUSR Block incremental == full repaint");
    check(pixel_is_cursor(px_inc, 1, 1) && pixel_is_cursor(px_inc, 8, 18),
          "Block cursor fills cell corners with cursor color");

    // 2. Underline cursor (DECSCUSR 4): bottom 2px (y=18..19) yellow, top corners NOT yellow!
    feed(s, "\x1b[4 q");
    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex_inc, atlas, s, &opts, 1016, 100, 1, 2, nullptr),
          "render underline inc");
    check(kova_terminal_render_to_texture(dev, tex_full, atlas, s, &opts, nullptr), "render underline full");
    check(kova_gpu_texture_readback_rgba(dev, tex_inc, px_inc.data(), px_inc.size()) &&
              kova_gpu_texture_readback_rgba(dev, tex_full, px_full.data(), px_full.size()),
          "readback underline");
    check(px_inc == px_full, "DECSCUSR Underline incremental == full repaint (zero ghosting)");
    check(pixel_is_cursor(px_inc, 5, 19) && !pixel_is_cursor(px_inc, 1, 1) && !pixel_is_cursor(px_inc, 8, 1),
          "Underline cursor paints bottom 2px bar without filling top of cell");

    // 3. Beam cursor (DECSCUSR 6): left 2px (x=0..1) yellow, right half NOT yellow!
    feed(s, "\x1b[6 q");
    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex_inc, atlas, s, &opts, 1032, 100, 2, 3, nullptr),
          "render beam inc");
    check(kova_terminal_render_to_texture(dev, tex_full, atlas, s, &opts, nullptr), "render beam full");
    check(kova_gpu_texture_readback_rgba(dev, tex_inc, px_inc.data(), px_inc.size()) &&
              kova_gpu_texture_readback_rgba(dev, tex_full, px_full.data(), px_full.size()),
          "readback beam");
    check(px_inc == px_full, "DECSCUSR Beam incremental == full repaint (zero ghosting)");
    check(pixel_is_cursor(px_inc, 0, 2) && pixel_is_cursor(px_inc, 1, 18) && !pixel_is_cursor(px_inc, 8, 18),
          "Beam cursor paints left 2px bar without filling right side of cell");

    kova_terminal_renderer_v2_destroy(r2);
    kova_vt_session_destroy(s);
    (void)kova_gpu_texture_release(dev, tex_full);
    (void)kova_gpu_texture_release(dev, tex_inc);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
}

void test_dec_special_graphics_and_dynamic_tabs_and_queries() {
    // 1. DEC Special Graphics: ESC ( 0 / ESC ( B / ESC ) 0 / ESC ) B + SO (0x0E) / SI (0x0F)
    {
        kova_vt_session_t* s = kova_vt_session_create(24, 4);
        feed(s, "\x1b(0lqqk\r\nxntu\r\nmvwj\x1b(B OK");
        auto r0 = read_row_cells(s, 0, 24);
        auto r1 = read_row_cells(s, 1, 24);
        auto r2 = read_row_cells(s, 2, 24);
        check(r0[0].codepoint == 0x250cu && r0[1].codepoint == 0x2500u && r0[2].codepoint == 0x2500u &&
                  r0[3].codepoint == 0x2510u,
              "ESC ( 0 mapped lqqk -> ┌──┐");
        check(r1[0].codepoint == 0x2502u && r1[1].codepoint == 0x253cu && r1[2].codepoint == 0x251cu &&
                  r1[3].codepoint == 0x2524u,
              "ESC ( 0 mapped xntu -> │┼├┤");
        check(r2[0].codepoint == 0x2514u && r2[1].codepoint == 0x2534u && r2[2].codepoint == 0x252cu &&
                  r2[3].codepoint == 0x2518u && r2[5].codepoint == 'O' && r2[6].codepoint == 'K',
              "ESC ( 0 mapped mvwj -> └┴┬┘ and ESC ( B restored ASCII");

        // G1 designation ESC ) 0 + SO (0x0E) / SI (0x0F)
        feed(s, "\x1b[4;1H\x1b)0A\x0e" "qfg~\x0f" "q");
        auto r3 = read_row_cells(s, 3, 24);
        check(r3[0].codepoint == 'A' && r3[1].codepoint == 0x2500u && r3[2].codepoint == 0x00b0u &&
                  r3[3].codepoint == 0x00b1u && r3[4].codepoint == 0x00b7u && r3[5].codepoint == 'q',
              "ESC ) 0 + SO/SI toggled G1 DEC Special Graphics and back to G0 ASCII");
        kova_vt_session_destroy(s);
    }

    // 2. Dynamic Tab Stops: default 8-col, TBC (CSI 3 g / 0 g), HTS (ESC H), CHT (CSI I), CBT (CSI Z), resize
    {
        kova_vt_session_t* s = kova_vt_session_create(24, 3);
        kova_vt_state_snapshot_c_t snap{};
        feed(s, "\t");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_col == 8u, "default HT 0 -> 8");
        feed(s, "\t");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_col == 16u, "default HT 8 -> 16");

        // Clear ALL tab stops (CSI 3 g) -> HT from 0 jumps to cols-1 (23)
        feed(s, "\x1b[3g\r\t");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_col == 23u, "TBC 3 cleared all stops");

        // Set custom tab stops at cols 5, 11, 19 via ESC H (HTS)
        feed(s, "\x1b[1;6H\x1bH\x1b[1;12H\x1bH\x1b[1;20H\x1bH");
        feed(s, "\r\t");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_col == 5u, "custom HTS stop at col 5");
        feed(s, "\x1b[2I"); // CHT 2: 5 -> 11 -> 19
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_col == 19u, "CHT 2 jumped 5 -> 11 -> 19");
        feed(s, "\x1b[1Z"); // CBT 1: 19 -> 11
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_col == 11u, "CBT 1 jumped 19 -> 11");
        feed(s, "\x1b[2Z"); // CBT 2: 11 -> 5 -> 0
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_col == 0u, "CBT 2 jumped 11 -> 5 -> 0");

        // Clear stop at col 11 via CSI 0 g (TBC 0) -> HT from 5 skips 11 to 19
        feed(s, "\x1b[1;12H\x1b[0g\x1b[1;6H\t");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_col == 19u, "TBC 0 cleared only col 11");

        // Resize 24 -> 40 preserves custom stops at 5 & 19 and adds default 8-col stops at 24 & 32
        check(kova_vt_session_resize(s, 40, 3), "resize 24 -> 40");
        feed(s, "\r\t");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_col == 5u, "resize kept custom stop 5");
        feed(s, "\x1b[2I"); // 5 -> 19 -> 24
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_col == 24u, "resize added default stop 24");
        kova_vt_session_destroy(s);
    }

    // 3. Device & Window Queries: DA2, XTVERSION, DECRQM, XTWINOPS
    {
        kova_vt_session_t* s = kova_vt_session_create(80, 24);
        check(kova_vt_session_set_cell_pixel_size(s, 9, 18), "set cell pixel size 9x18");

        feed(s, "\x1b[>c");
        check(drain_reply(s) == "\x1b[>0;20;0c", "DA2 CSI > c reply");
        feed(s, "\x1b[>0c");
        check(drain_reply(s) == "\x1b[>0;20;0c", "DA2 CSI > 0 c reply");

        feed(s, "\x1b[>0q");
        check(drain_reply(s) == "\x1bP>|KovaTerminal(0.2)\x1b\\", "XTVERSION CSI > 0 q reply");
        feed(s, "\x1b[>q");
        check(drain_reply(s) == "\x1bP>|KovaTerminal(0.2)\x1b\\", "XTVERSION CSI > q reply");

        // DECRQM private modes + ANSI IRM + unknown mode
        feed(s, "\x1b[?7$p");
        check(drain_reply(s) == "\x1b[?7;1$y", "DECRQM ?7 (DECAWM) initially set (Pm=1)");
        feed(s, "\x1b[?7l\x1b[?7$p");
        check(drain_reply(s) == "\x1b[?7;2$y", "DECRQM ?7 after ?7l reset (Pm=2)");
        feed(s, "\x1b[?999$p");
        check(drain_reply(s) == "\x1b[?999;0$y", "DECRQM ?999 unrecognized (Pm=0)");
        feed(s, "\x1b[4h\x1b[4$p");
        check(drain_reply(s) == "\x1b[4;1$y", "ANSI DECRQM 4 (IRM) set (Pm=1)");

        // XTWINOPS 14t (window px), 16t (cell px), 18t (text area rows;cols)
        feed(s, "\x1b[14t");
        check(drain_reply(s) == "\x1b[4;432;720t", "XTWINOPS 14t window pixel size 432x720");
        feed(s, "\x1b[16t");
        check(drain_reply(s) == "\x1b[6;18;9t", "XTWINOPS 16t cell pixel size 18x9");
        feed(s, "\x1b[18t");
        check(drain_reply(s) == "\x1b[8;24;80t", "XTWINOPS 18t text area 24x80");
        kova_vt_session_destroy(s);
    }
}

} // namespace

int main() {
    try {
        test_decawm_pending_wrap_and_decom_and_irm();
        test_decscusr_cursor_shapes_and_rendering();
        test_dec_special_graphics_and_dynamic_tabs_and_queries();
        std::puts("PASS: Kova Terminal DEC Modes, Charsets, Tabs & Queries tests (TERMINA-7) all passed");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
