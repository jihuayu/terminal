#include "kova/ffi/kova_terminal_abi.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_checks = 0;

void check_impl(bool cond, const char* expr, const char* msg, int line) {
    ++g_checks;
    if (!cond) {
        std::fprintf(stderr, "[FAIL] test_terminal_d03_tabs_splits.cpp:%d: %s (%s)\n", line, msg, expr);
        std::exit(1);
    }
}

#define CHECK(cond, msg) check_impl((cond), #cond, (msg), __LINE__)

void feed_str(kova_vt_session_t* s, std::string_view sv) {
    CHECK(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(sv.data()), sv.size()), "feed vt stream");
}

const kova_terminal_pane_layout_c_t* find_rect(const kova_terminal_pane_layout_c_t* rects,
                                               size_t n,
                                               uint32_t pane_id) {
    for (size_t i = 0; i < n; ++i) {
        if (rects[i].pane_id == pane_id) {
            return &rects[i];
        }
    }
    return nullptr;
}

void test_recursive_split_tree_reflow_and_directional_focus() {
    kova_terminal_split_wb_t* wb = kova_terminal_split_wb_create();
    CHECK(wb != nullptr, "create split workbench");

    kova_vt_session_t* s1 = kova_vt_session_create(80, 24);
    kova_vt_session_t* s2 = kova_vt_session_create(80, 24);
    kova_vt_session_t* s3 = kova_vt_session_create(80, 24);
    kova_vt_session_t* s4 = kova_vt_session_create(80, 24);
    kova_vt_session_t* s5 = kova_vt_session_create(80, 24);

    // Tab 1: pane 1 (top-left), split H -> pane 2 (top-right),
    // split V on pane 2 -> pane 3 (bottom-right), split V on pane 1 -> pane 4 (bottom-left),
    // deeper recursive split H on pane 4 -> pane 5 (bottom-left-right).
    CHECK(kova_terminal_split_wb_open_tab(wb, 1, 1, s1, "/repo/root"), "open tab 1 pane 1");
    uint32_t split_root = 0, split_right = 0, split_left = 0, split_deep = 0;
    CHECK(kova_terminal_split_wb_split_pane(wb, 1, 2, s2, KOVA_SPLIT_DIR_HORIZONTAL, 500, &split_root),
          "H-split 1 -> 1|2");
    CHECK(kova_terminal_split_wb_split_pane(wb, 2, 3, s3, KOVA_SPLIT_DIR_VERTICAL, 500, &split_right),
          "V-split 2 -> 2/3");
    CHECK(kova_terminal_split_wb_split_pane(wb, 1, 4, s4, KOVA_SPLIT_DIR_VERTICAL, 500, &split_left),
          "V-split 1 -> 1/4");
    CHECK(kova_terminal_split_wb_split_pane(wb, 4, 5, s5, KOVA_SPLIT_DIR_HORIZONTAL, 500, &split_deep),
          "recursive H-split 4 -> 4|5");
    CHECK(split_root != 0 && split_right != 0 && split_left != 0 && split_deep != 0, "unique split node IDs");

    kova_terminal_pane_layout_c_t rects[16]{};
    const size_t n = kova_terminal_split_wb_compute_layout(
        wb, 1, 1204.0f, 804.0f, 8.0f, 16.0f, 8.0f, 4.0f, true, rects, 16);
    CHECK(n == 5, "5 leaf panes in recursive split tree");

    const auto* r1 = find_rect(rects, n, 1);
    const auto* r2 = find_rect(rects, n, 2);
    const auto* r3 = find_rect(rects, n, 3);
    const auto* r4 = find_rect(rects, n, 4);
    const auto* r5 = find_rect(rects, n, 5);
    CHECK(r1 && r2 && r3 && r4 && r5, "all 5 panes present in layout");
    CHECK(std::fabs(r1->w - 600.0f) < 1.0f && std::fabs(r2->w - 600.0f) < 1.0f, "equal 50/50 root H-split");
    CHECK(std::fabs(r1->h - 400.0f) < 1.0f && std::fabs(r4->h - 400.0f) < 1.0f, "equal 50/50 left V-split");
    CHECK(r4->cols < r1->cols && r5->cols < r1->cols, "deeply split bottom-left panes narrower than top-left");

    // Verify live VtSessionObj resized to match computed cols x rows!
    kova_vt_state_snapshot_c_t snap1{}, snap4{};
    CHECK(kova_vt_session_snapshot_state(s1, &snap1) && snap1.cols == r1->cols && snap1.rows == r1->rows,
          "pane 1 VT session resized to layout cols x rows");
    CHECK(kova_vt_session_snapshot_state(s4, &snap4) && snap4.cols == r4->cols && snap4.rows == r4->rows,
          "pane 4 VT session resized to layout cols x rows");

    // Drag root splitter from 500 -> 700 and verify reflow recalculates cols cleanly!
    const uint32_t old_cols1 = r1->cols;
    const uint32_t old_cols2 = r2->cols;
    CHECK(kova_terminal_split_wb_resize_splitter(wb, split_root, 700), "drag root splitter to 70%");
    const size_t n2 = kova_terminal_split_wb_compute_layout(
        wb, 1, 1204.0f, 804.0f, 8.0f, 16.0f, 8.0f, 4.0f, true, rects, 16);
    CHECK(n2 == 5, "still 5 panes after splitter drag");
    r1 = find_rect(rects, n2, 1);
    r2 = find_rect(rects, n2, 2);
    CHECK(r1->cols > old_cols1 && r2->cols < old_cols2, "drag reflow widened left pane and narrowed right pane");
    CHECK(kova_vt_session_snapshot_state(s1, &snap1) && snap1.cols == r1->cols, "VT session updated after drag");

    // Clamp extreme ratio inputs (5 -> 100, 9999 -> 900)
    CHECK(kova_terminal_split_wb_resize_splitter(wb, split_root, 5), "clamp low ratio");
    (void)kova_terminal_split_wb_compute_layout(wb, 1, 1204.0f, 804.0f, 8.0f, 16.0f, 8.0f, 4.0f, false, rects, 16);
    r1 = find_rect(rects, 5, 1);
    CHECK(std::fabs(r1->w - 120.0f) < 1.0f, "ratio clamped to 10% min");
    CHECK(kova_terminal_split_wb_resize_splitter(wb, split_root, 500), "restore 50% ratio");

    // Directional focus navigation across 2D split geometry: 1 -> Right(2) -> Down(3) -> Left(5) -> Left(4) -> Up(1)
    CHECK(kova_terminal_split_wb_focus_pane(wb, 1), "focus pane 1");
    CHECK(kova_terminal_split_wb_focus_direction(wb, KOVA_FOCUS_DIR_RIGHT, 1204.0f, 804.0f, 8.0f, 16.0f, 8.0f, 4.0f) == 2,
          "focus Right from 1 -> 2");
    CHECK(kova_terminal_split_wb_focus_direction(wb, KOVA_FOCUS_DIR_DOWN, 1204.0f, 804.0f, 8.0f, 16.0f, 8.0f, 4.0f) == 3,
          "focus Down from 2 -> 3");
    CHECK(kova_terminal_split_wb_focus_direction(wb, KOVA_FOCUS_DIR_LEFT, 1204.0f, 804.0f, 8.0f, 16.0f, 8.0f, 4.0f) == 5,
          "focus Left from 3 -> 5");
    CHECK(kova_terminal_split_wb_focus_direction(wb, KOVA_FOCUS_DIR_LEFT, 1204.0f, 804.0f, 8.0f, 16.0f, 8.0f, 4.0f) == 4,
          "focus Left from 5 -> 4");
    CHECK(kova_terminal_split_wb_focus_direction(wb, KOVA_FOCUS_DIR_UP, 1204.0f, 804.0f, 8.0f, 16.0f, 8.0f, 4.0f) == 1,
          "focus Up from 4 -> 1");

    kova_terminal_split_wb_destroy(wb);
    kova_vt_session_destroy(s5);
    kova_vt_session_destroy(s4);
    kova_vt_session_destroy(s3);
    kova_vt_session_destroy(s2);
    kova_vt_session_destroy(s1);
}

void test_zoom_close_guard_cwd_inheritance_and_bg_tab_drain() {
    kova_ui_host_t* host = kova_ui_host_create(800.0f, 600.0f);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(512, 512);
    kova_gpu_texture_handle_c_t tex1{}, tex2{}, tex3{};
    CHECK(kova_gpu_texture_create(dev, 320, 200, &tex1), "tex1");
    CHECK(kova_gpu_texture_create(dev, 320, 200, &tex2), "tex2");
    CHECK(kova_gpu_texture_create(dev, 320, 200, &tex3), "tex3");

    kova_vt_session_t* s1 = kova_vt_session_create(80, 24);
    kova_vt_session_t* s2 = kova_vt_session_create(80, 24);
    kova_vt_session_t* s3 = kova_vt_session_create(80, 24);
    kova_vt_session_set_shell_integration(s1, true);
    feed_str(s1, "\x1b]7;file://devbox/workspace/kova-terminal/src\x07ready");

    kova_terminal_split_wb_t* wb = kova_terminal_split_wb_create();
    CHECK(kova_terminal_split_wb_open_tab(wb, 1, 10, s1, "~"), "open tab 1 pane 10");

    // Split pane 10 -> pane 20: MUST inherit live OSC 7 CWD from s1!
    CHECK(kova_terminal_split_wb_split_pane(wb, 10, 20, s2, KOVA_SPLIT_DIR_HORIZONTAL, 500, nullptr),
          "split pane 10 -> 20");
    char cwd_buf[128]{};
    CHECK(kova_terminal_split_wb_pane_cwd(wb, 20, cwd_buf, sizeof(cwd_buf)) > 0 &&
              std::string_view(cwd_buf) == "/workspace/kova-terminal/src",
          "split pane inherited focused pane OSC 7 cwd");

    // Open Tab 2 inheriting focused pane's CWD (NULL initial_cwd)
    CHECK(kova_terminal_split_wb_open_tab(wb, 2, 30, s3, nullptr), "open tab 2 inheriting cwd");
    std::memset(cwd_buf, 0, sizeof(cwd_buf));
    CHECK(kova_terminal_split_wb_pane_cwd(wb, 30, cwd_buf, sizeof(cwd_buf)) > 0 &&
              std::string_view(cwd_buf) == "/workspace/kova-terminal/src",
          "new tab inherited focused pane OSC 7 cwd");

    // Background tab PTY drain with 0 frame renders via MultiPane visibility sync
    kova_terminal_multipane_t* mp = kova_terminal_multipane_create(dev, atlas);
    CHECK(kova_terminal_multipane_add_pane(mp, 10, s1, tex1, true), "mp add 10");
    CHECK(kova_terminal_multipane_add_pane(mp, 20, s2, tex2, true), "mp add 20");
    CHECK(kova_terminal_multipane_add_pane(mp, 30, s3, tex3, false), "mp add 30");

    CHECK(kova_terminal_split_wb_switch_tab(wb, 1), "switch to tab 1");
    CHECK(kova_terminal_multipane_sync_split_wb_visibility(mp, wb) == 2, "2 visible panes on tab 1");
    const std::string_view tab1_out = "tab1_output";
    const std::string_view tab2_out = "bg_tab2_drained_data";
    CHECK(kova_terminal_multipane_feed_pane(mp, 10, reinterpret_cast<const uint8_t*>(tab1_out.data()), tab1_out.size()),
          "feed tab1 pane 10");
    CHECK(kova_terminal_multipane_feed_pane(mp, 30, reinterpret_cast<const uint8_t*>(tab2_out.data()), tab2_out.size()),
          "feed bg tab2 pane 30");

    const kova_terminal_render_opts_c_t ropts{8.0f, 16.0f, 12.0f, 4.0f, -1, -1, -1, -1};
    CHECK(kova_terminal_multipane_render_visible(mp, &ropts) == 2, "only active tab 1 panes rendered");
    CHECK(kova_terminal_multipane_pane_frames(mp, 10) == 1 && kova_terminal_multipane_pane_frames(mp, 20) == 1,
          "tab 1 panes rendered 1 frame");
    CHECK(kova_terminal_multipane_pane_frames(mp, 30) == 0,
          "background tab 2 skipped rendering (0 frames) while draining PTY");
    // Verify background tab 2's VT session actually drained the text!
    char row_txt[128]{};
    CHECK(kova_terminal_project_a11y_row(s3, 0, row_txt, sizeof(row_txt)) > 0 &&
              std::string_view(row_txt) == "bg_tab2_drained_data",
          "background tab drained PTY into live VT grid");

    // Zoom Toggle on tab 1 pane 20 -> fills 100% viewport and pauses sibling pane 10 renders!
    CHECK(kova_terminal_split_wb_focus_pane(wb, 20), "focus pane 20");
    CHECK(kova_terminal_split_wb_toggle_zoom(wb) == 20, "zoom pane 20");
    kova_terminal_pane_layout_c_t rects[8]{};
    const size_t zn = kova_terminal_split_wb_compute_layout(
        wb, 1, 1000.0f, 600.0f, 8.0f, 16.0f, 4.0f, 4.0f, false, rects, 8);
    CHECK(zn == 1 && rects[0].pane_id == 20 && rects[0].zoomed &&
              std::fabs(rects[0].w - 1000.0f) < 0.5f && std::fabs(rects[0].h - 600.0f) < 0.5f,
          "zoomed pane fills 100% of tab viewport");
    CHECK(kova_terminal_multipane_sync_split_wb_visibility(mp, wb) == 1, "only zoomed pane visible in multipane");
    CHECK(kova_terminal_split_wb_toggle_zoom(wb) == 0, "unzoom restores split tree");
    CHECK(kova_terminal_split_wb_compute_layout(wb, 1, 1000.0f, 600.0f, 8.0f, 16.0f, 4.0f, 4.0f, false, rects, 8) == 2,
          "2 panes restored after unzoom");

    // Active-process close guard & binary tree collapse
    CHECK(kova_terminal_split_wb_close_pane(wb, 20, true, false) == KOVA_CLOSE_PANE_BLOCKED_FOREGROUND,
          "active foreground process blocks unconfirmed pane close");
    CHECK(kova_terminal_split_wb_close_pane(wb, 20, true, true) == KOVA_CLOSE_PANE_OK,
          "confirmed close succeeds and collapses parent split");
    CHECK(kova_terminal_split_wb_focused_pane(wb) == 10, "focus moved cleanly to surviving sibling pane 10");
    CHECK(kova_terminal_split_wb_compute_layout(wb, 1, 1000.0f, 600.0f, 8.0f, 16.0f, 4.0f, 4.0f, false, rects, 8) == 1 &&
              rects[0].pane_id == 10 && std::fabs(rects[0].w - 1000.0f) < 0.5f,
          "surviving sibling expanded to full tab width after split collapse");

    kova_terminal_multipane_destroy(mp);
    kova_terminal_split_wb_destroy(wb);
    kova_vt_session_destroy(s3);
    kova_vt_session_destroy(s2);
    kova_vt_session_destroy(s1);
    (void)kova_gpu_texture_release(dev, tex3);
    (void)kova_gpu_texture_release(dev, tex2);
    (void)kova_gpu_texture_release(dev, tex1);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
}

void test_smart_selection_word_logical_line_rect_and_autoscroll() {
    // 1. Double-click configurable word-boundary selection (identifier, Unix/Win path, URL)
    kova_vt_session_t* s = kova_vt_session_create(90, 8);
    feed_str(s, "run foo_bar123 /src/vt_engine.kova D:\\oss\\term\\main.cpp https://kova.dev/a?x=1.\r\n");

    uint32_t cs = 0, ce = 0;
    CHECK(kova_terminal_select_word_at(s, 6, 0, true, true, &cs, &ce) && cs == 4 && ce == 14,
          "double-click identifier 'foo_bar123' [4..14)");
    // Path mode ON -> selects entire Unix path "/src/vt_engine.kova" [15..34)
    CHECK(kova_terminal_select_word_at(s, 22, 0, true, true, &cs, &ce) && cs == 15 && ce == 34,
          "double-click Unix path '/src/vt_engine.kova' [15..34)");
    // Path mode OFF -> selects only "vt_engine" [20..29)
    CHECK(kova_terminal_select_word_at(s, 22, 0, false, false, &cs, &ce) && cs == 20 && ce == 29,
          "double-click path disabled selects strict identifier 'vt_engine' [20..29)");
    // Windows path "D:\oss\term\main.cpp" [35..55)
    CHECK(kova_terminal_select_word_at(s, 42, 0, true, true, &cs, &ce) && cs == 35 && ce == 55,
          "double-click Windows path 'D:\\oss\\term\\main.cpp' [35..55)");
    // URL "https://kova.dev/a?x=1" (trailing '.' trimmed!) [56..78)
    CHECK(kova_terminal_select_word_at(s, 65, 0, true, true, &cs, &ce) && cs == 56 && ce == 78,
          "double-click URL trims trailing period [56..78)");

    // 2. Triple-click logical-line selection across soft-wrapped rows
    kova_vt_session_t* sw = kova_vt_session_create(20, 8);
    feed_str(sw, "header_line\r\n");                                      // row 0 (unwrapped)
    feed_str(sw, "0123456789abcdefghij0123456789abcdefghijTAIL_END\r\n"); // wraps across rows 1, 2, 3
    feed_str(sw, "footer_line");                                          // row 4 (unwrapped)
    uint32_t sr = 99, er = 99;
    CHECK(kova_terminal_select_logical_line_at(sw, 0, &sr, &er) && sr == 0 && er == 0,
          "triple-click unwrapped row 0 -> [0..0]");
    CHECK(kova_terminal_select_logical_line_at(sw, 2, &sr, &er) && sr == 1 && er == 3,
          "triple-click middle soft-wrapped row 2 -> logical line [1..3]");
    CHECK(kova_terminal_select_logical_line_at(sw, 3, &sr, &er) && sr == 1 && er == 3,
          "triple-click tail soft-wrapped row 3 -> logical line [1..3]");
    CHECK(kova_terminal_select_logical_line_at(sw, 4, &sr, &er) && sr == 4 && er == 4,
          "triple-click unwrapped row 4 -> [4..4]");

    // 3. Alt+drag rectangular block selection + UTF-8/CJK extraction (forward & reversed coords)
    kova_vt_session_t* rect_s = kova_vt_session_create(40, 6);
    feed_str(rect_s,
             "AA|COL1  |ZZ\r\n"
             "BB|1234  |YY\r\n"
             "CC|\xe4\xb8\xad\xe6\x96\x87  |XX\r\n" // CC|中文  |XX
             "DD|end   |WW");
    char rbuf[128]{};
    const size_t rlen = kova_terminal_extract_rect_selection_utf8(rect_s, 0, 3, 3, 8, rbuf, sizeof(rbuf));
    const std::string expected_rect = "COL1\n1234\n\xe4\xb8\xad\xe6\x96\x87\nend";
    CHECK(rlen == expected_rect.size() && std::string_view(rbuf) == expected_rect,
          "rectangular block extraction preserves CJK and trims trailing spaces per row");
    // Reversed drag coordinates (bottom-right -> top-left) produce identical text!
    char rbuf_rev[128]{};
    CHECK(kova_terminal_extract_rect_selection_utf8(rect_s, 3, 8, 0, 3, rbuf_rev, sizeof(rbuf_rev)) == rlen &&
              std::string_view(rbuf_rev) == expected_rect,
          "reversed Alt+drag rectangular extraction matches forward extraction");

    // 4. Viewport edge auto-scroll
    CHECK(kova_terminal_drag_edge_autoscroll(100.0f, 20.0f, 300.0f, 16.0f, 6) == 0,
          "pointer inside viewport -> 0 autoscroll");
    CHECK(kova_terminal_drag_edge_autoscroll(10.0f, 20.0f, 300.0f, 16.0f, 6) == 1,
          "pointer slightly above top -> +1 scroll up");
    CHECK(kova_terminal_drag_edge_autoscroll(-200.0f, 20.0f, 300.0f, 16.0f, 6) == 6,
          "pointer far above top -> clamped +6 scroll up");
    CHECK(kova_terminal_drag_edge_autoscroll(335.0f, 20.0f, 300.0f, 16.0f, 6) == -3,
          "pointer below bottom -> proportional scroll down");
    CHECK(kova_terminal_drag_edge_autoscroll(900.0f, 20.0f, 300.0f, 16.0f, 6) == -6,
          "pointer far below bottom -> clamped -6 scroll down");

    kova_vt_session_destroy(rect_s);
    kova_vt_session_destroy(sw);
    kova_vt_session_destroy(s);
}

void test_zero_alloc_hover_url_and_compiler_error_coords() {
    kova_vt_session_t* s = kova_vt_session_create(120, 8);
    feed_str(s, "See (https://github.com/jihuayu/terminal/pull/9). plain_word 12:30:45\r\n");
    feed_str(s, "error: x/terminal/core/vt_engine.kova:128:15: type mismatch\r\n");
    feed_str(s, "src/render.cpp(42,8): warning C4100\r\n");
    feed_str(s, "D:\\oss\\terminal\\src\\main.cpp(99,4): fatal error\r\n");
    feed_str(s, "panicked at src/lib.rs:10:5 and D:\\oss\\kova\\opt.keel:77:3\r\n");
    feed_str(s, "\x1b]8;;https://kova.dev/docs/osc8\x07LINK_LABEL\x1b]8;;\x07");

    kova_terminal_hover_target_c_t meta{};
    char target[256]{};

    // Without Cmd/Ctrl held -> no click action!
    CHECK(!kova_terminal_scan_hover_at(s, 15, 0, false, &meta, target, sizeof(target)) &&
              meta.kind == KOVA_HOVER_TARGET_NONE,
          "hover without Cmd/Ctrl returns None");

    // 1. Implicit https:// URL (strips outer parens and trailing period)
    CHECK(kova_terminal_scan_hover_at(s, 20, 0, true, &meta, target, sizeof(target)) &&
              meta.kind == KOVA_HOVER_TARGET_IMPLICIT_URL &&
              std::string_view(target) == "https://github.com/jihuayu/terminal/pull/9" &&
              meta.col_start == 5 && meta.col_end == 47,
          "implicit HTTPS URL detected cleanly");

    // Negative checks: plain word and timestamp 12:30:45 MUST NOT false-positive!
    CHECK(!kova_terminal_scan_hover_at(s, 54, 0, true, &meta, target, sizeof(target)),
          "plain word does not false-positive");
    CHECK(!kova_terminal_scan_hover_at(s, 64, 0, true, &meta, target, sizeof(target)),
          "timestamp 12:30:45 does not false-positive as file:line:col");

    // 2. Kova/GCC/Clang file:line:col -> x/terminal/core/vt_engine.kova:128:15
    CHECK(kova_terminal_scan_hover_at(s, 15, 1, true, &meta, target, sizeof(target)) &&
              meta.kind == KOVA_HOVER_TARGET_FILE_LINE_COL &&
              std::string_view(target) == "x/terminal/core/vt_engine.kova" &&
              meta.line == 128 && meta.column == 15,
          "detected Kova path:line:col coordinate");

    // 3. MSVC file(line,col) -> src/render.cpp(42,8)
    CHECK(kova_terminal_scan_hover_at(s, 6, 2, true, &meta, target, sizeof(target)) &&
              meta.kind == KOVA_HOVER_TARGET_FILE_LINE_COL &&
              std::string_view(target) == "src/render.cpp" &&
              meta.line == 42 && meta.column == 8,
          "detected MSVC file(line,col) coordinate");

    // 4. Windows absolute MSVC path -> D:\oss\terminal\src\main.cpp(99,4)
    CHECK(kova_terminal_scan_hover_at(s, 12, 3, true, &meta, target, sizeof(target)) &&
              meta.kind == KOVA_HOVER_TARGET_FILE_LINE_COL &&
              std::string_view(target) == "D:\\oss\\terminal\\src\\main.cpp" &&
              meta.line == 99 && meta.column == 4,
          "detected Windows absolute MSVC path(line,col) coordinate");

    // 5. Rust file.rs:10:5 AND Windows colon path D:\oss\kova\opt.keel:77:3
    CHECK(kova_terminal_scan_hover_at(s, 16, 4, true, &meta, target, sizeof(target)) &&
              meta.kind == KOVA_HOVER_TARGET_FILE_LINE_COL &&
              std::string_view(target) == "src/lib.rs" &&
              meta.line == 10 && meta.column == 5,
          "detected Rust src/lib.rs:10:5 coordinate");
    CHECK(kova_terminal_scan_hover_at(s, 40, 4, true, &meta, target, sizeof(target)) &&
              meta.kind == KOVA_HOVER_TARGET_FILE_LINE_COL &&
              std::string_view(target) == "D:\\oss\\kova\\opt.keel" &&
              meta.line == 77 && meta.column == 3,
          "detected Windows colon-separated D:\\oss\\kova\\opt.keel:77:3 coordinate");

    // 6. Explicit OSC 8 hyperlink
    CHECK(kova_terminal_scan_hover_at(s, 3, 5, true, &meta, target, sizeof(target)) &&
              meta.kind == KOVA_HOVER_TARGET_EXPLICIT_OSC8_URL &&
              std::string_view(target) == "https://kova.dev/docs/osc8",
          "explicit OSC 8 hyperlink takes top priority on Cmd/Ctrl+Click");

    kova_vt_session_destroy(s);
}

} // namespace

int main() {
    test_recursive_split_tree_reflow_and_directional_focus();
    test_zoom_close_guard_cwd_inheritance_and_bg_tab_drain();
    test_smart_selection_word_logical_line_rect_and_autoscroll();
    test_zero_alloc_hover_url_and_compiler_error_coords();
    std::printf("[PASS] kova_terminal_d03_tabs_splits_tests (%d checks passed)\n", g_checks);
    return 0;
}
