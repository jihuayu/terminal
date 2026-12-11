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
        throw std::runtime_error(std::string("vt_editing_scroll check failed: ") + msg);
    }
}

void feed(kova_vt_session_t* s, std::string_view sv) {
    check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(sv.data()), sv.size()),
          "kova_vt_session_feed failed");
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

// Verify strict CJK double-width invariant:
// 1. No orphan ATTR_WIDE_CONT without an immediately preceding width==2 lead cell.
// 2. No dangling width==2 lead cell without an immediately following ATTR_WIDE_CONT cell.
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

void test_ich_dch_ech_rep_and_cjk_boundaries() {
    // 1. Basic ICH (CSI @), DCH (CSI P), ECH (CSI X) with BCE background
    {
        kova_vt_session_t* s = kova_vt_session_create(12, 4);
        feed(s, "ABCDEFGH");
        // Move to col 2 ('C'), set bg red (41 -> 0xcd3131 or ansi16), insert 2 blanks
        feed(s, "\x1b[1;3H\x1b[48;2;10;20;30m\x1b[2@");
        auto r0 = read_row_cells(s, 0, 12);
        check(read_row_text(s, 0) == "AB  CDEFGH", "ICH shifted right");
        check(r0[0].codepoint == 'A' && r0[1].codepoint == 'B', "ICH preserved prefix");
        check(r0[2].codepoint == ' ' && r0[2].bg_rgb == 0x000a141eu &&
                  r0[3].codepoint == ' ' && r0[3].bg_rgb == 0x000a141eu,
              "ICH filled blanks with current BCE bg_rgb");
        check(r0[4].codepoint == 'C' && r0[9].codepoint == 'H', "ICH shifted C..H right by 2");

        // DCH (CSI 3 P) at col 1 ('B'): deletes B + 2 blanks, shifts C..H left to col 1, fills right with BCE bg
        feed(s, "\x1b[1;2H\x1b[48;2;40;50;60m\x1b[3P");
        r0 = read_row_cells(s, 0, 12);
        check(read_row_text(s, 0) == "ACDEFGH", "DCH deleted 3 chars and shifted left");
        check(r0[9].codepoint == ' ' && r0[9].bg_rgb == 0x0028323cu &&
                  r0[11].codepoint == ' ' && r0[11].bg_rgb == 0x0028323cu,
              "DCH filled right edge with BCE bg_rgb");

        // ECH (CSI 3 X) at col 2 ('D'): erases D, E, F with BCE bg WITHOUT moving cursor!
        feed(s, "\x1b[1;3H\x1b[48;2;70;80;90m\x1b[3X");
        kova_vt_state_snapshot_c_t snap{};
        check(kova_vt_session_snapshot_state(s, &snap), "snapshot after ECH");
        check(snap.cursor_row == 0u && snap.cursor_col == 2u, "ECH does not move cursor");
        r0 = read_row_cells(s, 0, 12);
        check(r0[0].codepoint == 'A' && r0[1].codepoint == 'C' &&
                  r0[2].codepoint == ' ' && r0[2].bg_rgb == 0x0046505au &&
                  r0[4].codepoint == ' ' && r0[4].bg_rgb == 0x0046505au &&
                  r0[5].codepoint == 'G' && r0[6].codepoint == 'H',
              "ECH erased 3 cells in place with BCE bg");
        kova_vt_session_destroy(s);
    }

    // 2. Strict CJK double-width boundary sanitization across ICH, DCH, ECH
    {
        kova_vt_session_t* s = kova_vt_session_create(10, 4);
        // Row 0: "A中B好C" -> cols: 0='A', 1-2='中', 3='B', 4-5='好', 6='C', 7-8='世', 9='!'
        feed(s, "A中文B好C");
        // Cols: 0='A', 1-2='中', 3-4='文', 5='B', 6-7='好', 8='C', 9=' '
        assert_wide_invariants(s, 10, 4, "initial CJK layout");

        // A. ICH 1 at col 2 (right half of '中'!): must blank col 1 & 2, shift '文B好C' right by 1,
        //    and push 'C' to col 9 (fits!). Let's do ICH 2 so '好' splits across right margin (cols 8-9 -> 9)!
        feed(s, "\x1b[1;3H\x1b[2@");
        // Before shift: col 1-2 ('中') sanitized to blanks -> col 2..7 is ' ','文','B','好' -> shifted right by 2:
        // '文' moves to 5-6, 'B' moves to 7, '好' lead moves to 8-9 (fits!). Check invariants!
        assert_wide_invariants(s, 10, 4, "ICH splitting left wide char");
        auto r0 = read_row_cells(s, 0, 10);
        check(r0[0].codepoint == 'A' && r0[1].codepoint == ' ' && r0[2].codepoint == ' ',
              "ICH on wide right half cleared lead half cleanly");
        check(r0[5].codepoint == 0x6587u && r0[5].width == 2u && r0[7].codepoint == 'B' &&
                  r0[8].codepoint == 0x597du && r0[8].width == 2u,
              "ICH shifted intact wide chars cleanly");

        // Now ICH 1 at col 0: '好' lead half gets pushed to col 9 (right margin) -> MUST be cleared to blank!
        feed(s, "\x1b[1;1H\x1b[@");
        assert_wide_invariants(s, 10, 4, "ICH pushing wide char across right margin");
        r0 = read_row_cells(s, 0, 10);
        check(r0[9].codepoint == ' ' && r0[9].width == 1u,
              "ICH sanitized dangling wide lead half at right margin");

        // B. DCH splitting wide char on BOTH start and end boundaries
        feed(s, "\x1b[2;1H中文你好X");
        // Row 1 cols: 0-1='中', 2-3='文', 4-5='你', 6-7='好', 8='X'
        assert_wide_invariants(s, 10, 4, "row 1 initial CJK");
        // Move to col 1 (right half of '中') and DCH 2 (deletes col 1 & col 2 = lead half of '文'!)
        // Must sanitize BOTH '中' (col 0) AND '文' (col 3) so no orphan ATTR_WIDE_CONT is pulled left!
        feed(s, "\x1b[2;2H\x1b[2P");
        assert_wide_invariants(s, 10, 4, "DCH splitting wide chars on both left and right boundaries");
        auto r1 = read_row_cells(s, 1, 10);
        check(r1[0].codepoint == ' ' && r1[1].codepoint == ' ' &&
                  r1[2].codepoint == 0x4f60u && r1[2].width == 2u &&
                  r1[4].codepoint == 0x597du && r1[4].width == 2u &&
                  r1[6].codepoint == 'X',
              "DCH sanitized both split wide chars and shifted surviving wide chars cleanly");

        // C. ECH splitting wide chars on BOTH start and end boundaries
        feed(s, "\x1b[3;1H中文你好X");
        // Row 2 cols: 0-1='中', 2-3='文', 4-5='你', 6-7='好', 8='X'
        // ECH 4 at col 1 (right half of '中', ends at col 5 = right half of '你') -> blanks cols 0..5!
        feed(s, "\x1b[3;2H\x1b[4X");
        assert_wide_invariants(s, 10, 4, "ECH splitting wide chars on both boundaries");
        auto r2 = read_row_cells(s, 2, 10);
        for (uint32_t c = 0; c < 6; ++c) {
            check(r2[c].codepoint == ' ' && r2[c].width == 1u, "ECH cleared both partially overlapped wide chars");
        }
        check(r2[6].codepoint == 0x597du && r2[6].width == 2u && r2[8].codepoint == 'X',
              "ECH preserved unaffected cells after right boundary");
        kova_vt_session_destroy(s);
    }

    // 3. REP (CSI b) for ASCII fast-path, default arg, CJK wide char, wrap, and RIS reset
    {
        kova_vt_session_t* s = kova_vt_session_create(12, 4);
        feed(s, "Hi!\x1b[3b");
        check(read_row_text(s, 0) == "Hi!!!!", "REP repeated last fast-path ASCII char 3 times");
        feed(s, "\x1b[2;1HZ\x1b[b");
        check(read_row_text(s, 1) == "ZZ", "REP with default omitted arg repeated once");
        feed(s, "\x1b[3;1H中\x1b[2b");
        check(read_row_text(s, 2) == "中中中", "REP repeated CJK wide char cleanly");
        assert_wide_invariants(s, 12, 4, "REP CJK wide invariants");
        // RIS resets last_printed_cp so REP immediately after RIS is a no-op
        feed(s, "\x1b" "c\x1b[4b");
        check(read_row_text(s, 0).empty(), "REP after RIS is a no-op");
        kova_vt_session_destroy(s);
    }
}

void test_il_dl_decstbm_and_vertical_positioning() {
    // 1. VPA (CSI d), CNL (CSI E), CPL (CSI F), VPR (CSI e), HPR (CSI a)
    {
        kova_vt_session_t* s = kova_vt_session_create(20, 8);
        feed(s, "\x1b[2;6H"); // row 1, col 5
        feed(s, "\x1b[5d");   // VPA -> row 4, col stays 5
        kova_vt_state_snapshot_c_t snap{};
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 4u && snap.cursor_col == 5u,
              "VPA sets absolute row while preserving col");
        feed(s, "\x1b[2E"); // CNL -> row 6, col 0
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 6u && snap.cursor_col == 0u,
              "CNL moves down N rows and resets col to 0");
        feed(s, "\x1b[4a"); // HPR -> col 4, row stays 6
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 6u && snap.cursor_col == 4u,
              "HPR advances col while preserving row");
        feed(s, "\x1b[3F"); // CPL -> row 3, col 0
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 3u && snap.cursor_col == 0u,
              "CPL moves up N rows and resets col to 0");
        feed(s, "\x1b[7G\x1b[2e"); // CHA col 6, then VPR +2 -> row 5, col stays 6
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 5u && snap.cursor_col == 6u,
              "VPR moves down N rows while preserving col");
        // Clamp checks
        feed(s, "\x1b[99d\x1b[99a");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 7u && snap.cursor_col == 19u,
              "VPA/HPR clamp to terminal bounds");
        feed(s, "\x1b[99F");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 0u && snap.cursor_col == 0u,
              "CPL clamps to row 0");
        kova_vt_session_destroy(s);
    }

    // 2. IL (CSI L) and DL (CSI M) inside DECSTBM margins & outside margins + no scrollback push on DL
    {
        kova_vt_session_t* s = kova_vt_session_create(16, 6);
        feed(s, "R0\r\nR1\r\nR2\r\nR3\r\nR4\r\nR5");
        // Set scroll margins to rows 2..5 (1-based -> 0-based [1..4])
        feed(s, "\x1b[2;5r");
        // Cursor outside scroll region (row 0): IL/DL must be no-ops!
        feed(s, "\x1b[1;3H\x1b[2L\x1b[2M");
        check(read_row_text(s, 0) == "R0" && read_row_text(s, 1) == "R1" && read_row_text(s, 5) == "R5",
              "IL/DL outside DECSTBM margins are no-ops");

        // IL 2 at row 2 (1-based 3, col 5): shifts R2->R4, drops R3/R4, inserts 2 blanks at R2/R3, resets col=0
        feed(s, "\x1b[3;5H\x1b[48;2;11;22;33m\x1b[2L");
        kova_vt_state_snapshot_c_t snap{};
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 2u && snap.cursor_col == 0u,
              "IL resets cursor_col to 0");
        check(read_row_text(s, 0) == "R0" && read_row_text(s, 1) == "R1" &&
                  read_row_text(s, 2).empty() && read_row_text(s, 3).empty() &&
                  read_row_text(s, 4) == "R2" && read_row_text(s, 5) == "R5",
              "IL inside DECSTBM shifted only margin rows and kept R0/R1/R5 untouched");
        auto r2 = read_row_cells(s, 2, 16);
        check(r2[0].bg_rgb == 0x000b1621u, "IL applied BCE cur_bg to inserted blank line");

        // DL 1 at row 2 (1-based 3): shifts R3(blank)->R2, R4(R2)->R3, clears R4, keeps R0/R1/R5 untouched
        feed(s, "\x1b[0m\x1b[3;4H\x1b[1M");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 2u && snap.cursor_col == 0u,
              "DL resets cursor_col to 0");
        check(read_row_text(s, 0) == "R0" && read_row_text(s, 1) == "R1" &&
                  read_row_text(s, 2).empty() && read_row_text(s, 3) == "R2" &&
                  read_row_text(s, 4).empty() && read_row_text(s, 5) == "R5",
              "DL inside DECSTBM shifted margin rows up without touching outside rows");

        // DL on bottom row of scroll region (top == bot) clears that single row
        feed(s, "\x1b[5;1HBOTTOM_MARGIN\x1b[1M");
        check(read_row_text(s, 4).empty() && read_row_text(s, 5) == "R5",
              "DL on scroll_bottom (top == bot) clears that single row");

        // Reset full margins, verify DL on row 0 NEVER pushes to scrollback!
        feed(s, "\x1b[r\x1b[1;1H\x1b[2M");
        kova_scrollback_stats_c_t sb{};
        check(kova_vt_session_scrollback_stats(s, &sb) && sb.active_lines == 0u,
              "DL on full-screen row 0 must never push deleted lines to scrollback");
        kova_vt_session_destroy(s);
    }
}

void test_reverse_scroll_ri_sd_ind_nel_and_ring_wrap() {
    // 1. Full-screen O(1) ring_top forward + reverse wrap with ESC M (RI), CSI T (SD), ESC D (IND), ESC E (NEL)
    {
        kova_vt_session_t* s = kova_vt_session_create(20, 5);
        // Push 12 lines so ring_top has wrapped multiple times!
        for (int i = 0; i < 12; ++i) {
            feed(s, "LINE_" + std::to_string(i) + "\r\n");
        }
        // Visible rows: 0=LINE_8, 1=LINE_9, 2=LINE_10, 3=LINE_11, 4="" (cursor at row 4, col 0)
        check(read_row_text(s, 0) == "LINE_8" && read_row_text(s, 3) == "LINE_11",
              "initial ring-wrapped state");

        // Move to row 0 col 3 and emit ESC M (RI) twice -> O(1) reverse ring_top rotation!
        feed(s, "\x1b[1;4H\x1bM\x1bM");
        kova_vt_state_snapshot_c_t snap{};
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 0u && snap.cursor_col == 3u,
              "RI at scroll_top preserves cursor_row and cursor_col");
        check(read_row_text(s, 0).empty() && read_row_text(s, 1).empty() &&
                  read_row_text(s, 2) == "LINE_8" && read_row_text(s, 3) == "LINE_9" &&
                  read_row_text(s, 4) == "LINE_10",
              "RI rotated ring_top backward cleanly and exposed 2 blank top rows");

        // RI when cursor_row > scroll_top simply moves cursor up 1 without scrolling
        feed(s, "\x1b[4;6H\x1bM");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 2u && snap.cursor_col == 5u,
              "RI below scroll_top moves cursor up 1 preserving col");
        check(read_row_text(s, 2) == "LINE_8", "RI below scroll_top does not scroll content");

        // CSI 2 T (SD): scroll down 2 lines without moving cursor; ignore 5-param mouse highlight CSI T
        feed(s, "\x1b[2T\x1b[1;2;3;4;5T");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 2u && snap.cursor_col == 5u,
              "SD preserves cursor position and ignores 5-param mouse tracking");
        check(read_row_text(s, 0).empty() && read_row_text(s, 3).empty() && read_row_text(s, 4) == "LINE_8",
              "SD scrolled full screen down 2 rows via O(1) ring_top");

        // ESC D (IND) at row 2 col 5 moves to row 3 col 5; at row 4 col 5 scrolls up preserving col 5
        feed(s, "\x1b" "D");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 3u && snap.cursor_col == 5u,
              "IND moves down 1 preserving col");
        feed(s, "\x1b[5;6H\x1b" "D");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 4u && snap.cursor_col == 5u &&
                  read_row_text(s, 3) == "LINE_8",
              "IND at scroll_bottom scrolls up 1 while preserving col");

        // ESC E (NEL) moves to col 0 and advances down (or scrolls at bottom)
        feed(s, "\x1b[2;8H\x1b" "E");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 2u && snap.cursor_col == 0u,
              "NEL moves to col 0 of next row");
        feed(s, "\x1b[5;8H\x1b" "E");
        check(kova_vt_session_snapshot_state(s, &snap) && snap.cursor_row == 4u && snap.cursor_col == 0u &&
                  read_row_text(s, 2) == "LINE_8",
              "NEL at scroll_bottom resets col to 0 and scrolls up 1");

        // Also test RI & SD inside DECSTBM sub-region
        feed(s, "\x1b[2J\x1b[1;1HA0\r\nA1\r\nA2\r\nA3\r\nA4");
        feed(s, "\x1b[2;4r"); // margins [1..3]
        feed(s, "\x1b[2;1H\x1bM"); // RI at scroll_top=1 -> shifts A1->row2, A2->row3, clears row1, keeps A0 & A4!
        check(read_row_text(s, 0) == "A0" && read_row_text(s, 1).empty() &&
                  read_row_text(s, 2) == "A1" && read_row_text(s, 3) == "A2" &&
                  read_row_text(s, 4) == "A4",
              "RI inside DECSTBM scrolled only margin sub-region");
        feed(s, "\x1b[1T"); // SD 1 inside margins [1..3]
        check(read_row_text(s, 0) == "A0" && read_row_text(s, 1).empty() &&
                  read_row_text(s, 2).empty() && read_row_text(s, 3) == "A1" &&
                  read_row_text(s, 4) == "A4",
              "SD inside DECSTBM scrolled only margin sub-region");
        kova_vt_session_destroy(s);
    }
}

} // namespace

int main() {
    try {
        test_ich_dch_ech_rep_and_cjk_boundaries();
        test_il_dl_decstbm_and_vertical_positioning();
        test_reverse_scroll_ri_sd_ind_nel_and_ring_wrap();
        std::puts("PASS: Kova Terminal VT Editing & Reverse Scroll tests (TERMINA-6) all passed");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
