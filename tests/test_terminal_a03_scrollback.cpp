#include "kova/ffi/kova_terminal_abi.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

void check(bool cond, const char* msg) {
    if (!cond) {
        throw std::runtime_error(std::string("terminal_a03_scrollback check failed: ") + msg);
    }
}

std::string read_viewport_row_ascii(kova_vt_session_t* vt, uint32_t vrow, uint32_t cols) {
    std::vector<kova_vt_cell_c_t> cells(cols);
    check(kova_vt_session_read_viewport_row(vt, vrow, cells.data(), cells.size()),
          "read_viewport_row succeeded");
    std::string out;
    out.reserve(cols);
    for (uint32_t c = 0; c < cols; ++c) {
        uint32_t cp = cells[c].codepoint;
        out.push_back((cp >= 32 && cp < 127) ? static_cast<char>(cp) : ' ');
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

void feed_str(kova_vt_session_t* vt, std::string_view s) {
    check(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(s.data()), s.size()),
          "vt_session_feed succeeded");
}

void feed_numbered_lines(kova_vt_session_t* vt, int start_idx, int count, const char* prefix = "LINE-") {
    std::string batch;
    batch.reserve(static_cast<size_t>(count) * 24u);
    char line[64];
    for (int i = 0; i < count; ++i) {
        const int idx = start_idx + i;
        std::snprintf(line, sizeof(line), "%s%05d", prefix, idx);
        batch.append(line);
        if (i + 1 < count) batch.append("\r\n");
    }
    feed_str(vt, batch);
}

/* 1. Composite scrollback+primary stitching, clamping, GPU render diff & proportional scrollbar */
void test_composite_stitch_and_scrollbar_render() {
    constexpr uint32_t kCols = 60;
    constexpr uint32_t kRows = 10;
    kova_vt_session_t* vt = kova_vt_session_create(kCols, kRows);
    check(vt != nullptr, "create vt session");

    // Feed 50 lines: LINE-00000..LINE-00039 in scrollback (40 lines), LINE-00040..LINE-00049 on primary
    feed_numbered_lines(vt, 0, 50);

    kova_scrollback_stats_c_t sb_stats{};
    check(kova_vt_session_scrollback_stats(vt, &sb_stats), "scrollback stats");
    check(sb_stats.active_lines == 40, "40 lines pushed to scrollback");
    check(kova_vt_session_scroll_offset(vt) == 0, "initial scroll offset is 0");
    check(read_viewport_row_ascii(vt, 0, kCols) == "LINE-00040", "offset=0 row 0 is LINE-00040");
    check(read_viewport_row_ascii(vt, 9, kCols) == "LINE-00049", "offset=0 row 9 is LINE-00049");

    // Scroll up 5 lines: stitch 5 tail scrollback rows (35..39) + 5 top primary rows (40..44)
    check(kova_vt_session_scroll_viewport(vt, 5) == 5, "scroll up 5 lines");
    check(read_viewport_row_ascii(vt, 0, kCols) == "LINE-00035", "offset=5 row 0 is LINE-00035");
    check(read_viewport_row_ascii(vt, 4, kCols) == "LINE-00039", "offset=5 row 4 is newest scrollback LINE-00039");
    check(read_viewport_row_ascii(vt, 5, kCols) == "LINE-00040", "offset=5 row 5 is primary row 0 LINE-00040");
    check(read_viewport_row_ascii(vt, 9, kCols) == "LINE-00044", "offset=5 row 9 is primary row 4 LINE-00044");

    // Scroll past top clamps cleanly to scrollback count (40)
    check(kova_vt_session_set_scroll_offset(vt, 999999) == 40, "clamp scroll offset to 40");
    check(read_viewport_row_ascii(vt, 0, kCols) == "LINE-00000", "offset=40 row 0 is oldest LINE-00000");
    check(read_viewport_row_ascii(vt, 9, kCols) == "LINE-00009", "offset=40 row 9 is LINE-00009");

    // Scrollbar metrics move proportionally from top (ratio=0.0) to bottom (ratio=1.0)
    bool vis_top = false, vis_bot = false;
    float ty_top = 0.0f, th_top = 0.0f, ratio_top = -1.0f;
    float ty_bot = 0.0f, th_bot = 0.0f, ratio_bot = -1.0f;
    check(kova_vt_session_scrollbar_metrics(vt, 640.0f, 240.0f, &vis_top, &ty_top, &th_top, &ratio_top),
          "scrollbar metrics at top");
    check(vis_top && std::fabs(ratio_top - 0.0f) < 0.001f && th_top >= 20.0f, "scrollbar at top");

    // Render composite view into GPU texture and verify pixels differ between scrolled and live bottom
    kova_ui_host_t* host = kova_ui_host_create(640.0f, 240.0f);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(512, 512);
    kova_gpu_texture_handle_c_t tex{};
    check(kova_gpu_texture_create(dev, 640, 240, &tex), "create texture");
    kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();

    kova_terminal_render_opts_c_t opts{};
    opts.cell_width_px = 9.0f;
    opts.cell_height_px = 20.0f;
    opts.font_size_px = 14.0f;
    opts.padding_px = 6.0f;
    opts.sel_start_col = -1;
    opts.sel_start_row = -1;
    opts.sel_end_col = -1;
    opts.sel_end_row = -1;

    kova_terminal_render_v2_stats_c_t st1{}, st2{}, st3{};
    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex, atlas, vt, &opts, 100, 50, 1, 2, &st1),
          "render at offset=40");
    check(!st1.skipped_idle && st1.dirty_rows_painted == kRows, "painted all rows at offset=40");

    std::vector<uint8_t> frame_top(640u * 240u * 4u);
    check(kova_gpu_texture_readback_rgba(dev, tex, frame_top.data(), frame_top.size()), "readback top frame");

    // Verify translucent scrollbar thumb pixel is painted on right edge at top (x=635, y=thumb_y+4)
    const uint32_t sample_y_top = static_cast<uint32_t>(ty_top + 4.0f);
    const size_t sb_off_top = (static_cast<size_t>(sample_y_top) * 640u + 635u) * 4u;
    check(frame_top[sb_off_top + 2] > 0x20, "scrollbar thumb accent blue visible on right edge at top");

    // Re-render idle -> skipped_idle == true
    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex, atlas, vt, &opts, 120, 50, 2, 3, &st2),
          "idle re-render at offset=40");
    check(st2.skipped_idle && st2.dirty_rows_painted == 0, "idle frame skipped when scrolled & unchanged");

    // Snap to bottom -> pixels change & scrollbar moves to bottom
    check(kova_vt_session_snap_to_bottom(vt), "snap to bottom returns true");
    check(kova_vt_session_scroll_offset(vt) == 0, "offset is 0 after snap");
    check(kova_vt_session_scrollbar_metrics(vt, 640.0f, 240.0f, &vis_bot, &ty_bot, &th_bot, &ratio_bot),
          "scrollbar metrics at bottom");
    check(vis_bot && std::fabs(ratio_bot - 1.0f) < 0.001f && ty_bot > ty_top, "scrollbar moved to bottom");

    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex, atlas, vt, &opts, 140, 50, 3, 4, &st3),
          "render at offset=0");
    check(!st3.skipped_idle && st3.dirty_rows_painted == kRows, "repainted after snap to bottom");

    std::vector<uint8_t> frame_bot(640u * 240u * 4u);
    check(kova_gpu_texture_readback_rgba(dev, tex, frame_bot.data(), frame_bot.size()), "readback bottom frame");
    check(std::memcmp(frame_top.data(), frame_bot.data(), frame_top.size()) != 0,
          "scrolled frame and live frame pixels differ");

    kova_terminal_renderer_v2_destroy(r2);
    kova_gpu_texture_release(dev, tex);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
    kova_vt_session_destroy(vt);
}

/* 2. Anti-jump pinning under 20,000+ streaming lines + arena compression + capacity clamping */
void test_anti_jump_pinning_streaming_and_capacity() {
    constexpr uint32_t kCols = 60;
    constexpr uint32_t kRows = 10;
    kova_vt_session_t* vt = kova_vt_session_create(kCols, kRows);
    check(vt != nullptr, "create vt session");
    check(kova_vt_session_set_scrollback_budget(vt, 15000, 32ull * 1024ull * 1024ull),
          "set scrollback budget 15k lines");

    // Seed 2,000 lines (0..1999): primary shows 1990..1999, scrollback has 0..1989 (1990 lines)
    feed_numbered_lines(vt, 0, 2000, "STRM-");
    check(kova_vt_session_set_scroll_offset(vt, 500) == 500, "pin offset=500");
    const std::string pinned_row0 = read_viewport_row_ascii(vt, 0, kCols);
    const std::string pinned_row9 = read_viewport_row_ascii(vt, 9, kCols);
    check(pinned_row0 == "STRM-01490", "pinned row 0 is STRM-01490");
    check(pinned_row9 == "STRM-01499", "pinned row 9 is STRM-01499");

    // Compress scrollback to arena slabs and stream 10,000 MORE lines while pinned!
    (void)kova_vt_session_idle_compress_scrollback(vt);
    feed_str(vt, "\r\n");
    feed_numbered_lines(vt, 2000, 10000, "STRM-");

    // Offset must have advanced by exactly +10000 -> 10500, and visible text MUST NOT JUMP!
    check(kova_vt_session_scroll_offset(vt) == 10500, "anti-jump offset advanced in lockstep to 10500");
    check(read_viewport_row_ascii(vt, 0, kCols) == pinned_row0,
          "pinned viewport row 0 unchanged after 10,000 streamed lines");
    check(read_viewport_row_ascii(vt, 9, kCols) == pinned_row9,
          "pinned viewport row 9 unchanged after 10,000 streamed lines");

    // Also stream 500 styled TrueColor + UTF-8 lines (hits TERMINA-5 styled bulk bypass!) while pinned
    {
        std::string styled_batch = "\r\n";
        styled_batch.reserve(500u * 48u);
        for (int i = 0; i < 500; ++i) {
            char line[64];
            std::snprintf(line, sizeof(line), "\x1b[38;2;88;166;255mSTYLED-%04d\x1b[0m", i);
            styled_batch.append(line);
            if (i + 1 < 500) styled_batch.append("\r\n");
        }
        feed_str(vt, styled_batch);
        check(kova_vt_session_scroll_offset(vt) == 11000,
              "anti-jump offset advanced in lockstep to 11000 across styled bulk bypass");
        check(read_viewport_row_ascii(vt, 0, kCols) == pinned_row0,
              "pinned viewport row 0 unchanged after styled TrueColor bulk bypass");
    }

    // Stream 10,000 MORE lines (exceeds 15,000 cap -> eviction active); must clamp safely with 0 OOB
    feed_str(vt, "\r\n");
    feed_numbered_lines(vt, 12000, 10000, "STRM-");
    kova_scrollback_stats_c_t stats{};
    check(kova_vt_session_scrollback_stats(vt, &stats), "stats after eviction");
    check(stats.active_lines <= 15000 && stats.evicted_lines > 0, "eviction enforced at 15k cap");
    const uint32_t clamped_off = kova_vt_session_scroll_offset(vt);
    check(clamped_off == stats.active_lines, "offset clamped cleanly to active scrollback capacity");

    // Reading all viewport rows at clamped top must succeed cleanly with zero OOB
    for (uint32_t r = 0; r < kRows; ++r) {
        const std::string line = read_viewport_row_ascii(vt, r, kCols);
        check(line.rfind("STRM-", 0) == 0, "clamped top row is valid materialized scrollback line");
    }

    kova_vt_session_destroy(vt);
}

/* 3. Cross-boundary selection & search highlight mapping across scrollback + primary stitch */
void test_cross_boundary_selection_and_search_highlights() {
    constexpr uint32_t kCols = 60;
    constexpr uint32_t kRows = 10;
    kova_vt_session_t* vt = kova_vt_session_create(kCols, kRows);
    check(vt != nullptr, "create vt session");

    for (int i = 0; i < 30; ++i) {
        char buf[64];
        if (i == 17 || i == 22) {
            std::snprintf(buf, sizeof(buf), "ROW-%02d FOUND_NEEDLE_HERE", i);
        } else {
            std::snprintf(buf, sizeof(buf), "ROW-%02d plain content", i);
        }
        feed_str(vt, buf);
        if (i + 1 < 30) feed_str(vt, "\r\n");
    }
    // Primary has rows 20..29 (indices 0..9); scrollback has rows 0..19 (history indices -20..-1)
    // Row 17 is history row -3; row 22 is history row +2.
    check(kova_vt_session_set_scroll_offset(vt, 5) == 5, "scroll up 5 to straddle scrollback+primary");
    check(read_viewport_row_ascii(vt, 2, kCols).find("FOUND_NEEDLE_HERE") != std::string::npos,
          "scrollback match row -3 mapped to viewport row 2");
    check(read_viewport_row_ascii(vt, 7, kCols).find("FOUND_NEEDLE_HERE") != std::string::npos,
          "primary match row +2 mapped to viewport row 7");

    // Set cross-boundary selection spanning scrollback row -3 through primary row +2
    check(kova_vt_session_set_viewport_selection(vt, 2, 12, -3, 4), "set reversed cross-boundary selection");
    int32_t sr = 0, er = 0;
    uint32_t sc = 0, ec = 0;
    check(kova_vt_session_get_viewport_selection(vt, &sr, &sc, &er, &ec), "get normalized selection");
    check(sr == -3 && sc == 4 && er == 2 && ec == 12, "cross-boundary selection normalized");

    // Run real scrollback+primary search for "NEEDLE" and attach matches to viewport renderer
    kova_vt_search_t* q = kova_vt_search_create(vt, "NEEDLE", 6);
    check(q != nullptr, "create search");
    while (kova_vt_search_status(q) == KOVA_SEARCH_RUNNING) {
        (void)kova_vt_search_tick(q, 64);
    }
    const size_t mcount = kova_vt_search_match_count(q);
    check(mcount == 2, "found 2 matches across scrollback and primary");
    std::vector<kova_vt_search_match_c_t> matches(mcount);
    for (size_t i = 0; i < mcount; ++i) {
        check(kova_vt_search_get_match(q, i, &matches[i]), "get search match");
    }
    check(matches[0].row_index == -3 && matches[1].row_index == 2,
          "search matches at history rows -3 and +2");
    check(kova_vt_session_set_search_highlights(vt, matches.data(), matches.size(), 0),
          "attach search highlights");

    // Render v3 layers and verify selection + search highlights emitted across boundary
    kova_ui_host_t* host = kova_ui_host_create(600.0f, 240.0f);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(512, 512);
    kova_gpu_texture_handle_c_t tex{};
    check(kova_gpu_texture_create(dev, 600, 240, &tex), "create texture");

    kova_terminal_render_opts_c_t opts{};
    opts.cell_width_px = 9.0f;
    opts.cell_height_px = 20.0f;
    opts.font_size_px = 14.0f;
    opts.padding_px = 6.0f;
    opts.sel_start_col = -1;
    opts.sel_start_row = -1;
    opts.sel_end_col = -1;
    opts.sel_end_row = -1;

    kova_terminal_v3_layer_stats_c_t v3st{};
    check(kova_terminal_render_v3_layers_to_texture(dev, tex, atlas, vt, &opts, false, &v3st),
          "render v3 layers with cross-boundary selection & search highlights");
    // 6 selection rows (-3..+2) + 2 search highlights (-3 and +2) = 8 layer-1 spans
    check(v3st.selection_draws == 8, "6 cross-boundary selection rows + 2 search highlight spans rendered");

    // Feed 2 new lines while pinned: selection rows must shift in lockstep (-3..+2 -> -5..0)
    feed_str(vt, "\r\nNEW-1\r\nNEW-2");
    check(kova_vt_session_scroll_offset(vt) == 7, "offset advanced 5 -> 7");
    check(kova_vt_session_get_viewport_selection(vt, &sr, &sc, &er, &ec), "selection still active");
    check(sr == -5 && er == 0, "cross-boundary selection pinned in lockstep");

    kova_vt_session_clear_viewport_selection(vt);
    kova_vt_session_clear_search_highlights(vt);
    check(!kova_vt_session_get_viewport_selection(vt, &sr, &sc, &er, &ec), "selection cleared");

    kova_vt_search_destroy(q);
    kova_gpu_texture_release(dev, tex);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
    kova_vt_session_destroy(vt);
}

/* 4. Alternate Screen immunity (always offset=0, no scrollbar) & snap-to-bottom on typing */
void test_alt_screen_immunity_and_snap_to_bottom() {
    constexpr uint32_t kCols = 60;
    constexpr uint32_t kRows = 10;
    kova_vt_session_t* vt = kova_vt_session_create(kCols, kRows);
    check(vt != nullptr, "create vt session");

    feed_numbered_lines(vt, 0, 40);
    check(kova_vt_session_set_scroll_offset(vt, 15) == 15, "primary offset=15");

    // Enter Alternate Screen (?1049h)
    feed_str(vt, "\x1b[?1049h\x1b[1;1HALT_SCREEN_TOP");
    check(kova_vt_session_scroll_offset(vt) == 0, "alt screen always reports offset=0");
    check(kova_vt_session_scroll_viewport(vt, 10) == 0, "alt screen ignores scroll_viewport");
    check(kova_vt_session_set_scroll_offset(vt, 10) == 0, "alt screen ignores set_scroll_offset");
    bool alt_sb_vis = true;
    check(kova_vt_session_scrollbar_metrics(vt, 600.0f, 240.0f, &alt_sb_vis, nullptr, nullptr, nullptr),
          "scrollbar metrics on alt screen");
    check(!alt_sb_vis, "scrollbar hidden on alternate screen");
    check(read_viewport_row_ascii(vt, 0, kCols) == "ALT_SCREEN_TOP", "alt screen row 0 ignores primary scrollback");

    // Leave Alternate Screen (?1049l): primary offset=15 preserved cleanly
    feed_str(vt, "\x1b[?1049l");
    check(kova_vt_session_scroll_offset(vt) == 15, "primary offset preserved after alt screen exit");

    // WorkbenchV3 non-typing SGR mouse report must NOT snap-to-bottom; typing normal key MUST snap-to-bottom!
    kova_terminal_workbench_v3_t* wb = kova_terminal_workbench_v3_create();
    check(kova_terminal_workbench_v3_open_pane(wb, 1, 1, vt, 0), "open workbench pane");
    const std::string mouse_seq = "\x1b[<35;1;1M";
    check(kova_terminal_workbench_v3_send_input_to_owner(
              wb, reinterpret_cast<const uint8_t*>(mouse_seq.data()), mouse_seq.size()),
          "send SGR mouse report");
    check(kova_vt_session_scroll_offset(vt) == 15, "SGR mouse report does not snap scrollback");

    const std::string key_a = "a";
    check(kova_terminal_workbench_v3_send_input_to_owner(
              wb, reinterpret_cast<const uint8_t*>(key_a.data()), key_a.size()),
          "type normal key into owner pane");
    check(kova_vt_session_scroll_offset(vt) == 0, "typing normal input snaps scrollback to live bottom");

    kova_terminal_workbench_v3_destroy(wb);
    kova_vt_session_destroy(vt);
}

/* 5. Narrow resize while scrolled up: zero OOB on scrollback materialization & render */
void test_narrow_resize_while_scrolled() {
    kova_vt_session_t* vt = kova_vt_session_create(120, 10);
    check(vt != nullptr, "create 120x10 session");
    for (int i = 0; i < 40; ++i) {
        std::string wide(100, static_cast<char>('A' + (i % 26)));
        feed_str(vt, wide);
        if (i + 1 < 40) feed_str(vt, "\r\n");
    }
    check(kova_vt_session_set_scroll_offset(vt, 20) == 20, "scroll up 20");
    check(kova_vt_session_resize(vt, 50, 10), "resize narrower to 50x10");

    kova_scrollback_stats_c_t stats{};
    check(kova_vt_session_scrollback_stats(vt, &stats), "stats after narrow resize");
    check(kova_vt_session_scroll_offset(vt) <= stats.active_lines, "offset clamped after resize");
    for (uint32_t r = 0; r < 10; ++r) {
        (void)read_viewport_row_ascii(vt, r, 50);
    }
    kova_vt_session_destroy(vt);
}

}  // namespace

int main() {
    test_composite_stitch_and_scrollbar_render();
    test_anti_jump_pinning_streaming_and_capacity();
    test_cross_boundary_selection_and_search_highlights();
    test_alt_screen_immunity_and_snap_to_bottom();
    test_narrow_resize_while_scrolled();
    std::printf("[PASS] kova_terminal_a03_scrollback_tests: 5/5 passed\n");
    return 0;
}
