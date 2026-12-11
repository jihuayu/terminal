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

static std::vector<kova_vt_cell_c_t> read_row_cells(kova_vt_session_t* s, uint32_t row) {
    kova_vt_state_snapshot_c_t snap{};
    CHECK(kova_vt_session_snapshot_state(s, &snap));
    std::vector<kova_vt_cell_c_t> cells(snap.cols);
    CHECK(kova_vt_session_read_row(s, row, cells.data(), cells.size()));
    return cells;
}

static std::string read_cell_utf8(kova_vt_session_t* s, uint32_t col, uint32_t row) {
    char buf[128] = {};
    size_t n = kova_vt_session_read_cell_utf8(s, col, row, buf, sizeof(buf));
    return std::string(buf, n);
}

static std::string read_a11y_row(kova_vt_session_t* s, uint32_t row) {
    char buf[512] = {};
    size_t n = kova_terminal_project_a11y_row(s, row, buf, sizeof(buf));
    return std::string(buf, n);
}

static void assert_wide_invariants(kova_vt_session_t* s) {
    kova_vt_state_snapshot_c_t snap{};
    CHECK(kova_vt_session_snapshot_state(s, &snap));
    for (uint32_t r = 0; r < snap.rows; ++r) {
        auto cells = read_row_cells(s, r);
        for (uint32_t c = 0; c < snap.cols; ++c) {
            bool is_cont = (cells[c].attrs & 0x20u) != 0;
            if (is_cont) {
                CHECK(c > 0 && cells[c - 1].width == 2 && (cells[c - 1].attrs & 0x20u) == 0);
            }
            if (cells[c].width == 2) {
                CHECK(c + 1 < snap.cols && (cells[c + 1].attrs & 0x20u) != 0 && cells[c + 1].width == 0);
            }
        }
    }
}

static void test_abi_compact_and_zero_overhead_ascii_cjk() {
    static_assert(sizeof(kova_vt_cell_c_t) == 16, "VtCellC must stay strictly 16 bytes!");
    kova_vt_session_t* s = kova_vt_session_create(40, 6);
    CHECK(s != nullptr);
    feed_str(s, "Hello World 1234567890 \xe4\xb8\xad\xe6\x96\x87\xe7\xbb\x88\xe7\xab\xaf");
    CHECK(kova_vt_session_grapheme_count(s) == 0);
    auto r0 = read_row_cells(s, 0);
    CHECK(r0[0].codepoint == 'H' && (r0[0].codepoint & KOVA_VT_GRAPHEME_TAG) == 0);
    kova_vt_session_destroy(s);
}

static void test_uax29_grapheme_clusters() {
    kova_vt_session_t* s = kova_vt_session_create(40, 8);
    CHECK(s != nullptr);

    // Row 0: NFD combining accent (e + U+0301) + 'X'
    const std::string e_acute = "e\xcc\x81";
    feed_str(s, e_acute + "X\r\n");
    auto r0 = read_row_cells(s, 0);
    CHECK((r0[0].codepoint & KOVA_VT_GRAPHEME_TAG) != 0 && r0[0].width == 1);
    CHECK(read_cell_utf8(s, 0, 0) == e_acute);
    CHECK(r0[1].codepoint == 'X' && r0[1].width == 1);

    // Row 1: Regional Indicator flags (CN + US) + 'X'
    const std::string flag_cn = "\xf0\x9f\x87\xa8\xf0\x9f\x87\xb3";
    const std::string flag_us = "\xf0\x9f\x87\xba\xf0\x9f\x87\xb8";
    feed_str(s, flag_cn + flag_us + "X\r\n");
    auto r1 = read_row_cells(s, 1);
    CHECK((r1[0].codepoint & KOVA_VT_GRAPHEME_TAG) != 0 && r1[0].width == 2);
    CHECK((r1[1].attrs & 0x20u) != 0);
    CHECK(read_cell_utf8(s, 0, 1) == flag_cn);
    CHECK((r1[2].codepoint & KOVA_VT_GRAPHEME_TAG) != 0 && r1[2].width == 2);
    CHECK((r1[3].attrs & 0x20u) != 0);
    CHECK(read_cell_utf8(s, 2, 1) == flag_us);
    CHECK(r1[4].codepoint == 'X');

    // Row 2: Skin-tone modifier (thumbs up + medium skin tone) + 'X'
    const std::string thumbs_med = "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd";
    feed_str(s, thumbs_med + "X\r\n");
    auto r2 = read_row_cells(s, 2);
    CHECK((r2[0].codepoint & KOVA_VT_GRAPHEME_TAG) != 0 && r2[0].width == 2);
    CHECK(read_cell_utf8(s, 0, 2) == thumbs_med);
    CHECK(r2[2].codepoint == 'X');

    // Row 3: Multi-layer ZWJ Emoji family + technologist + 'X'
    const std::string family_zwj = "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7\xe2\x80\x8d\xf0\x9f\x91\xa6";
    const std::string tech_zwj = "\xf0\x9f\xa7\x91\xe2\x80\x8d\xf0\x9f\x92\xbb";
    feed_str(s, family_zwj + tech_zwj + "X\r\n");
    auto r3 = read_row_cells(s, 3);
    CHECK((r3[0].codepoint & KOVA_VT_GRAPHEME_TAG) != 0 && r3[0].width == 2);
    CHECK(read_cell_utf8(s, 0, 3) == family_zwj);
    CHECK((r3[2].codepoint & KOVA_VT_GRAPHEME_TAG) != 0 && r3[2].width == 2);
    CHECK(read_cell_utf8(s, 2, 3) == tech_zwj);
    CHECK(r3[4].codepoint == 'X');

    // Row 4: VS15 (text width 1) vs VS16 (emoji width 2) + Keycap 1+VS16+U+20E3 (width 2)
    const std::string heart_vs15 = "\xe2\x9d\xa4\xef\xb8\x8e";
    const std::string heart_vs16 = "\xe2\x9d\xa4\xef\xb8\x8f";
    const std::string keycap_1 = "1\xef\xb8\x8f\xe2\x83\xa3";
    feed_str(s, heart_vs15 + "A" + heart_vs16 + "B" + keycap_1 + "C\r\n");
    auto r4 = read_row_cells(s, 4);
    CHECK(r4[0].width == 1 && read_cell_utf8(s, 0, 4) == heart_vs15);
    CHECK(r4[1].codepoint == 'A');
    CHECK(r4[2].width == 2 && (r4[3].attrs & 0x20u) != 0 && read_cell_utf8(s, 2, 4) == heart_vs16);
    CHECK(r4[4].codepoint == 'B');
    CHECK(r4[5].width == 2 && (r4[6].attrs & 0x20u) != 0 && read_cell_utf8(s, 5, 4) == keycap_1);
    CHECK(r4[7].codepoint == 'C');

    // Row 5: Hangul Jamo L+V+T (U+1112 + U+1161 + U+11AB) + 'X'
    const std::string hangul_jamo = "\xe1\x84\x92\xe1\x85\xa1\xe1\x86\xab";
    feed_str(s, hangul_jamo + "X");
    auto r5 = read_row_cells(s, 5);
    CHECK(r5[0].width == 2 && (r5[1].attrs & 0x20u) != 0 && read_cell_utf8(s, 0, 5) == hangul_jamo);
    CHECK(r5[2].codepoint == 'X');

    assert_wide_invariants(s);
    kova_vt_session_destroy(s);
}

static void test_malicious_combining_flood_bounded() {
    kova_vt_session_t* s = kova_vt_session_create(40, 4);
    CHECK(s != nullptr);
    std::string bomb = "a";
    bomb.reserve(1 + 10000 * 2 + 1);
    for (int i = 0; i < 10000; ++i) {
        bomb.append("\xcc\x81");
    }
    bomb.push_back('Z');
    feed_str(s, bomb);
    auto r0 = read_row_cells(s, 0);
    CHECK((r0[0].codepoint & KOVA_VT_GRAPHEME_TAG) != 0 && r0[0].width == 1);
    CHECK(r0[1].codepoint == 'Z');
    CHECK(kova_vt_session_grapheme_count(s) == 1);
    std::string u0 = read_cell_utf8(s, 0, 0);
    CHECK(u0.size() > 1 && u0.size() <= 64);
    kova_vt_session_destroy(s);
}

static void test_roundtrip_scrollback_reflow_selection_search_snapshot_render() {
    const std::string family_zwj = "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7\xe2\x80\x8d\xf0\x9f\x91\xa6";
    const std::string flag_cn = "\xf0\x9f\x87\xa8\xf0\x9f\x87\xb3";
    const std::string e_acute = "e\xcc\x81";

    kova_vt_session_t* s = kova_vt_session_create(32, 6);
    CHECK(s != nullptr);

    // Push 24 lines so the early grapheme lines archive & compress in ScrollbackStore
    feed_str(s, "SB:" + family_zwj + " " + flag_cn + " " + e_acute + "\r\n");
    for (int i = 0; i < 22; ++i) {
        feed_str(s, "pad_line_" + std::to_string(i) + "\r\n");
    }
    feed_str(s, "PRI:" + family_zwj + " " + flag_cn + " " + e_acute);

    // Force compact scrollback to UTF-8 Arena slabs
    (void)kova_vt_session_idle_compress_scrollback(s);

    // 1. A11y row projection & Selection extraction preserve full multi-codepoint UTF-8
    std::string pri_row = read_a11y_row(s, 5);
    CHECK(pri_row == ("PRI:" + family_zwj + " " + flag_cn + " " + e_acute));

    CHECK(kova_vt_session_set_tracked_selection(s, 5, 0, 5, 32));
    char sel_buf[256] = {};
    size_t sel_n = kova_vt_session_extract_selection_utf8(s, sel_buf, sizeof(sel_buf));
    CHECK(std::string(sel_buf, sel_n) == pri_row);

    // 2. Full-Text Search finds ZWJ family in BOTH archived Scrollback AND Primary with exact 2-col span!
    kova_vt_search_t* q = kova_vt_search_create(s, family_zwj.data(), family_zwj.size());
    CHECK(q != nullptr);
    while (kova_vt_search_tick(q, 100) == 0) {}
    CHECK(kova_vt_search_match_count(q) == 2);
    kova_vt_search_match_c_t m0{}, m1{};
    CHECK(kova_vt_search_get_match(q, 0, &m0) && kova_vt_search_get_match(q, 1, &m1));
    CHECK(m0.row_index < 0 && m0.col_start == 3 && m0.col_end == 5);  // "SB:" = cols 0..2, ZWJ = cols 3..5
    CHECK(m1.row_index == 5 && m1.col_start == 4 && m1.col_end == 6); // "PRI:" = cols 0..3, ZWJ = cols 4..6
    kova_vt_search_destroy(q);

    // 3. KVTS v3 Snapshot serialize & restore preserves active + scrollback grapheme clusters losslessly!
    size_t need = kova_vt_snapshot_serialize(s, 1000, nullptr, 0);
    CHECK(need > 0);
    std::vector<uint8_t> blob(need);
    CHECK(kova_vt_snapshot_serialize(s, 1000, blob.data(), blob.size()) == need);

    kova_vt_session_t* s2 = kova_vt_session_create(32, 6);
    CHECK(s2 != nullptr);
    kova_snapshot_restore_info_c_t rinfo{};
    CHECK(kova_vt_snapshot_restore_active_first(blob.data(), blob.size(), 1000, false, s2, &rinfo) == 0);
    CHECK(read_a11y_row(s2, 5) == pri_row);
    uint32_t loaded = 0;
    CHECK(kova_vt_snapshot_restore_history_chunk(blob.data(), blob.size(), 1000, 0, 100, s2, &loaded) == 0);
    CHECK(loaded > 0);

    // Search restored session for ZWJ family -> finds BOTH scrollback and primary!
    kova_vt_search_t* q2 = kova_vt_search_create(s2, family_zwj.data(), family_zwj.size());
    CHECK(q2 != nullptr);
    while (kova_vt_search_tick(q2, 100) == 0) {}
    CHECK(kova_vt_search_match_count(q2) == 2);
    kova_vt_search_destroy(q2);

    // 4. Resize Reflow (narrow 32 -> 10 -> widen 10 -> 40) preserves grapheme clusters + wide invariants!
    CHECK(kova_vt_session_resize(s2, 10, 6));
    assert_wide_invariants(s2);
    CHECK(kova_vt_session_resize(s2, 40, 6));
    assert_wide_invariants(s2);
    kova_vt_search_t* q3 = kova_vt_search_create(s2, flag_cn.data(), flag_cn.size());
    CHECK(q3 != nullptr);
    while (kova_vt_search_tick(q3, 100) == 0) {}
    CHECK(kova_vt_search_match_count(q3) == 2);
    kova_vt_search_destroy(q3);

    // 5. GPU Renderer Smoke & Incremental == Full Parity with multi-codepoint ext_utf8_pool
    kova_ui_host_t* host = kova_ui_host_create(400.0f, 160.0f);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(512, 512);
    kova_gpu_texture_handle_c_t tex_inc{}, tex_full{};
    CHECK(kova_gpu_texture_create(dev, 360, 120, &tex_inc));
    CHECK(kova_gpu_texture_create(dev, 360, 120, &tex_full));
    kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();
    const kova_terminal_render_opts_c_t opts{8.0f, 16.0f, 13.0f, 4.0f, -1, -1, -1, -1};
    CHECK(kova_terminal_renderer_v2_render_incremental(r2, dev, tex_inc, atlas, s, &opts, 100, 50, 1, 1, nullptr));
    CHECK(kova_terminal_render_to_texture(dev, tex_full, atlas, s, &opts, nullptr));
    std::vector<uint8_t> b_inc(360u * 120u * 4u), b_full(360u * 120u * 4u);
    CHECK(kova_gpu_texture_readback_rgba(dev, tex_inc, b_inc.data(), b_inc.size()));
    CHECK(kova_gpu_texture_readback_rgba(dev, tex_full, b_full.data(), b_full.size()));
    CHECK(std::memcmp(b_inc.data(), b_full.data(), b_inc.size()) == 0);

    kova_gpu_texture_release(dev, tex_full);
    kova_gpu_texture_release(dev, tex_inc);
    kova_terminal_renderer_v2_destroy(r2);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
    kova_vt_session_destroy(s2);
    kova_vt_session_destroy(s);
}

int main() {
    test_abi_compact_and_zero_overhead_ascii_cjk();
    test_uax29_grapheme_clusters();
    test_malicious_combining_flood_bounded();
    test_roundtrip_scrollback_reflow_selection_search_snapshot_render();
    std::printf("ALL TERMINA-11 UAX #29 GRAPHEME CLUSTER TESTS PASSED!\n");
    return 0;
}
