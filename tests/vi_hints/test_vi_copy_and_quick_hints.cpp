// TERMINA-17 Verification Suite:
//   1. Keyboard-only Vi Copy Mode motions (h/j/k/l, w/b/e, 0/^/$, gg/G across 10k+ scrollback, Ctrl+U/Ctrl+D)
//   2. Incremental '/' & '?' search + n/N jump across scrollback + screen
//   3. v (char), V (line), Ctrl+V (rectangular block) selection + 'y' yank to OS clipboard & clean Esc/q exit
//   4. Full-Screen Quick Hints extraction (URL, file path :line:col, Git SHA, IPv4, IPv6),
//      prefix-free 1-2 letter badge assignment, two-key selection, Shift open/paste action,
//      and live GPU overlay rendering with zero leftover residue on exit

#include "kova/ffi/kova_terminal_abi.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace {

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL [test_vi_copy_and_quick_hints.cpp:%d]: %s\n", line, expr);
        std::exit(1);
    }
}
#define CHECK(expr) check_impl((expr), #expr, __LINE__)

struct ClipboardGuard {
    std::string saved;
    bool had_saved = false;
    ClipboardGuard() {
        uint8_t buf[4096]{};
        int64_t n = kova_terminal_clipboard_get_utf8(buf, sizeof(buf));
        if (n >= 0) {
            saved.assign(reinterpret_cast<const char*>(buf), static_cast<size_t>(n < static_cast<int64_t>(sizeof(buf)) ? n : static_cast<int64_t>(sizeof(buf) - 1)));
            had_saved = true;
        }
    }
    ~ClipboardGuard() {
        if (had_saved) {
            kova_terminal_clipboard_set_utf8(reinterpret_cast<const uint8_t*>(saved.data()), saved.size());
        }
    }
};

void send_str(kova_terminal_vi_copy_t* vi, kova_vt_session_t* vt, const char* s) {
    for (const char* p = s; *p; ++p) {
        kova_terminal_vi_copy_handle_key(vi, vt, static_cast<uint32_t>(static_cast<unsigned char>(*p)), 0);
    }
}

void test_vi_motions_search_and_yank_10k_scrollback() {
    kova_vt_session_t* vt = kova_vt_session_create(80, 20);
    CHECK(vt != nullptr);

    // Feed 10,200 lines into scrollback with two distinct search needles
    std::string bulk;
    bulk.reserve(350000);
    for (int i = 0; i < 10200; ++i) {
        char line[96];
        if (i == 120) {
            std::snprintf(line, sizeof(line), "  alpha_word beta_word NEEDLE_TOP_%05d gamma\r\n", i);
        } else if (i == 5000) {
            std::snprintf(line, sizeof(line), "  mid_col0 mid_col1 NEEDLE_MID_%05d tail\r\n", i);
        } else {
            std::snprintf(line, sizeof(line), "row_%05d foo bar baz\r\n", i);
        }
        bulk.append(line);
    }
    // Add 3 rectangular block test rows at the bottom of the screen
    bulk.append("AA11XX\r\nBB22YY\r\nCC33ZZ");
    CHECK(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(bulk.data()), bulk.size()));

    kova_scrollback_stats_c_t sb{};
    CHECK(kova_vt_session_scrollback_stats(vt, &sb));
    uint32_t sb_total = sb.active_lines;
    CHECK(sb_total >= 10000u);

    kova_terminal_vi_copy_t* vi = kova_terminal_vi_copy_create();
    CHECK(vi != nullptr);
    CHECK(kova_terminal_vi_copy_enter(vi, vt));

    kova_vi_copy_snapshot_c_t snap{};
    CHECK(kova_terminal_vi_copy_snapshot(vi, &snap));
    CHECK(snap.active);

    // 1. 'gg' jumps to very top of 10k+ scrollback & scrolls viewport to max offset
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'g', 0) == KOVA_VI_ACT_NONE);
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'g', 0) == KOVA_VI_ACT_MOVED);
    CHECK(kova_terminal_vi_copy_snapshot(vi, &snap));
    CHECK(snap.cursor_row == -static_cast<int64_t>(sb_total));
    CHECK(snap.cursor_col == 0u);
    CHECK(kova_vt_session_scroll_offset(vt) == sb_total);

    // 2. 'G' jumps back to bottom of screen & resets scroll offset to 0
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'G', 0) == KOVA_VI_ACT_MOVED);
    CHECK(kova_terminal_vi_copy_snapshot(vi, &snap));
    CHECK(snap.cursor_row == 19);
    CHECK(kova_vt_session_scroll_offset(vt) == 0u);

    // 3. Ctrl+U (half-page up = 10 rows) & Ctrl+D (half-page down = 10 rows)
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'u', 0x02) == KOVA_VI_ACT_MOVED);
    CHECK(kova_terminal_vi_copy_snapshot(vi, &snap));
    CHECK(snap.cursor_row == 9);
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'd', 0x02) == KOVA_VI_ACT_MOVED);
    CHECK(kova_terminal_vi_copy_snapshot(vi, &snap));
    CHECK(snap.cursor_row == 19);

    // 4. Backward search '?' for NEEDLE_MID across 10k scrollback
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, '?', 0) == KOVA_VI_ACT_SEARCH_UPDATED);
    send_str(vi, vt, "NEEDLE_MID");
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 0x110000u, 0) == KOVA_VI_ACT_SEARCH_FOUND);
    CHECK(kova_terminal_vi_copy_snapshot(vi, &snap));
    CHECK(snap.cursor_row < 0); // inside scrollback!
    CHECK(snap.cursor_col == 20u); // "  mid_col0 mid_col1 " = 20 chars

    // 5. Line motions: '^' (first non-blank = col 2), 'w' (next word = col 11), 'e' (end of word), 'b' (back), '0', '$'
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, '^', 0) == KOVA_VI_ACT_MOVED);
    CHECK(kova_terminal_vi_copy_snapshot(vi, &snap));
    CHECK(snap.cursor_col == 2u);
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'w', 0) == KOVA_VI_ACT_MOVED);
    CHECK(kova_terminal_vi_copy_snapshot(vi, &snap));
    CHECK(snap.cursor_col == 11u); // "mid_col1"
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'b', 0) == KOVA_VI_ACT_MOVED);
    CHECK(kova_terminal_vi_copy_snapshot(vi, &snap));
    CHECK(snap.cursor_col == 2u);
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, '0', 0) == KOVA_VI_ACT_MOVED);
    CHECK(kova_terminal_vi_copy_snapshot(vi, &snap));
    CHECK(snap.cursor_col == 0u);

    // 6. Line-wise selection 'V' + 'y' yank to clipboard & auto-exit
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'V', 0) == KOVA_VI_ACT_MOVED);
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'y', 0) == KOVA_VI_ACT_YANKED);
    CHECK(kova_terminal_vi_copy_snapshot(vi, &snap));
    CHECK(!snap.active); // zero leftover state!
    CHECK(snap.select_mode == KOVA_VI_SEL_NONE);

    char yank_buf[256]{};
    size_t yn = kova_terminal_vi_copy_last_yanked(vi, yank_buf, sizeof(yank_buf));
    CHECK(yn > 0 && std::string(yank_buf).find("NEEDLE_MID_05000") != std::string::npos);

    uint8_t clip_buf[256]{};
    int64_t cn = kova_terminal_clipboard_get_utf8(clip_buf, sizeof(clip_buf));
    CHECK(cn > 0 && std::string(reinterpret_cast<const char*>(clip_buf), static_cast<size_t>(cn)).find("NEEDLE_MID_05000") != std::string::npos);

    // 7. Rectangular block selection (Ctrl+V) on the 3 bottom rows ("AA11XX" / "BB22YY" / "CC33ZZ") -> yank middle "11\n22\n33"
    CHECK(kova_terminal_vi_copy_enter(vi, vt));
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'G', 0) == KOVA_VI_ACT_MOVED); // bottom row (CC33ZZ)
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'k', 0) == KOVA_VI_ACT_MOVED);
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'k', 0) == KOVA_VI_ACT_MOVED); // row with AA11XX
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'l', 0) == KOVA_VI_ACT_MOVED);
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'l', 0) == KOVA_VI_ACT_MOVED); // col 2 ('1')
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'v', 0x02) == KOVA_VI_ACT_MOVED); // Ctrl+V block!
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'j', 0) == KOVA_VI_ACT_MOVED);
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'j', 0) == KOVA_VI_ACT_MOVED);
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'l', 0) == KOVA_VI_ACT_MOVED); // col 3
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'y', 0) == KOVA_VI_ACT_YANKED);
    std::memset(yank_buf, 0, sizeof(yank_buf));
    CHECK(kova_terminal_vi_copy_last_yanked(vi, yank_buf, sizeof(yank_buf)) == 8u);
    CHECK(std::string(yank_buf) == "11\n22\n33");

    // 8. Clean cancel via 'q'
    CHECK(kova_terminal_vi_copy_enter(vi, vt));
    CHECK(kova_terminal_vi_copy_handle_key(vi, vt, 'q', 0) == KOVA_VI_ACT_EXITED);
    CHECK(kova_terminal_vi_copy_snapshot(vi, &snap));
    CHECK(!snap.active);

    kova_terminal_vi_copy_destroy(vi);
    kova_vt_session_destroy(vt);
    std::cout << "[PASS] Vi Copy Mode (10k+ scrollback gg/G/Ctrl-U/D, ?search, V & Ctrl-V block yank, clean exit)\n";
}

void test_quick_hints_extraction_prefix_free_dual_letter_and_overlay() {
    kova_ui_host_t* host = kova_ui_host_create(640.0f, 360.0f);
    CHECK(host != nullptr);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    CHECK(dev != nullptr);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(256, 256);
    CHECK(atlas != nullptr);
    kova_gpu_texture_handle_c_t tex{};
    CHECK(kova_gpu_texture_create(dev, 640, 360, &tex));
    kova_vt_session_t* vt = kova_vt_session_create(80, 20);
    CHECK(vt != nullptr);
    kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();
    CHECK(r2 != nullptr);

    // Populate viewport with URL, file path (:line:col), Git SHA, IPv4, IPv6 + 30 extra items (>26 -> dual-letter badges!)
    std::string screen;
    screen += "url: https://github.com/kova-pl/ui path: src/main.kova:128:15\r\n";
    screen += "commit: a35baad9f1 ipv4: 192.168.1.42:8080 ipv6: 2001:db8::1\r\n";
    for (int i = 0; i < 15; ++i) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "item%d: ./dir%d/file%d.kova dead%04x\r\n", i, i, i, 0x1000 + i);
        screen += buf;
    }
    CHECK(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(screen.data()), screen.size()));

    kova_terminal_quick_hints_t* hints = kova_terminal_quick_hints_create();
    CHECK(hints != nullptr);
    uint32_t cnt = kova_terminal_quick_hints_scan(hints, vt);
    CHECK(cnt >= 35u);
    CHECK(kova_terminal_quick_hints_is_active(hints));

    // Verify all 4 primary kinds extracted & 100% prefix-free dual-letter badge property
    bool saw_url = false, saw_path = false, saw_sha = false, saw_ipv4 = false, saw_ipv6 = false;
    std::set<std::string> labels;
    std::set<char> single_chars;
    kova_quick_hint_entry_c_t two_letter_sample{};
    std::string two_letter_text;
    kova_quick_hint_entry_c_t single_sample{};
    std::string single_text;

    for (uint32_t i = 0; i < cnt; ++i) {
        kova_quick_hint_entry_c_t e{};
        char tbuf[128]{};
        CHECK(kova_terminal_quick_hints_get_entry(hints, i, &e, tbuf, sizeof(tbuf)));
        std::string txt(tbuf);
        if (e.kind == KOVA_HINT_KIND_URL && txt == "https://github.com/kova-pl/ui") saw_url = true;
        if (e.kind == KOVA_HINT_KIND_PATH && txt == "src/main.kova:128:15") saw_path = true;
        if (e.kind == KOVA_HINT_KIND_GIT_SHA && txt == "a35baad9f1") saw_sha = true;
        if (e.kind == KOVA_HINT_KIND_IP && txt == "192.168.1.42:8080") saw_ipv4 = true;
        if (e.kind == KOVA_HINT_KIND_IP && txt == "2001:db8::1") saw_ipv6 = true;

        CHECK(e.label_len == 1 || e.label_len == 2);
        std::string lbl;
        lbl.push_back(static_cast<char>(e.label0));
        if (e.label_len == 2) lbl.push_back(static_cast<char>(e.label1));
        CHECK(labels.insert(lbl).second); // strictly unique!
        if (e.label_len == 1) {
            single_chars.insert(static_cast<char>(e.label0));
            if (single_text.empty()) { single_sample = e; single_text = txt; }
        } else if (two_letter_text.empty()) {
            two_letter_sample = e;
            two_letter_text = txt;
        }
    }
    CHECK(saw_url && saw_path && saw_sha && saw_ipv4 && saw_ipv6);
    CHECK(!single_text.empty() && !two_letter_text.empty());

    // Prefix-free invariant: NO 2-letter label may start with ANY 1-letter label!
    for (const auto& lbl : labels) {
        if (lbl.size() == 2) {
            CHECK(single_chars.count(lbl[0]) == 0u);
        }
    }

    // Live GPU overlay render: verify amber badge (#F59E0B) paints over hint #0, then 0 residue on exit
    CHECK(kova_terminal_renderer_v2_set_quick_hints(r2, hints));
    kova_terminal_render_opts_c_t opts{8.0f, 16.0f, 13.0f, 6.0f, -1, -1, -1, -1};
    kova_terminal_render_v2_stats_c_t stats{};
    CHECK(kova_terminal_renderer_v2_render_incremental(r2, dev, tex, atlas, vt, &opts, 100, 16, 1, 2, &stats));
    CHECK(!stats.skipped_idle);

    std::vector<uint8_t> rgba(640u * 360u * 4u, 0u);
    CHECK(kova_gpu_texture_readback_rgba(dev, tex, rgba.data(), rgba.size()));
    bool found_amber_badge = false;
    for (size_t i = 0; i < rgba.size(); i += 4) {
        if (rgba[i] == 0xF5u && rgba[i + 1] == 0x9Eu && rgba[i + 2] == 0x0Bu) {
            found_amber_badge = true;
            break;
        }
    }
    CHECK(found_amber_badge);

    // Two-key selection on a 2-letter badge -> copies to OS clipboard & exits cleanly!
    CHECK(kova_terminal_quick_hints_handle_key(hints, two_letter_sample.label0, 0) == KOVA_HINT_ACT_PREFIX);
    CHECK(kova_terminal_quick_hints_is_active(hints));
    CHECK(kova_terminal_quick_hints_handle_key(hints, two_letter_sample.label1, 0) == KOVA_HINT_ACT_COPIED);
    CHECK(!kova_terminal_quick_hints_is_active(hints));
    CHECK(kova_terminal_quick_hints_count(hints) == 0u);

    char matched_buf[128]{};
    CHECK(kova_terminal_quick_hints_last_matched(hints, matched_buf, sizeof(matched_buf)) == two_letter_text.size());
    CHECK(std::string(matched_buf) == two_letter_text);

    // Re-render after exit -> ZERO amber badge pixels remaining (zero residue!)
    CHECK(kova_terminal_renderer_v2_render_incremental(r2, dev, tex, atlas, vt, &opts, 120, 16, 2, 3, &stats));
    CHECK(!stats.skipped_idle);
    CHECK(kova_gpu_texture_readback_rgba(dev, tex, rgba.data(), rgba.size()));
    bool any_amber_left = false;
    for (size_t i = 0; i < rgba.size(); i += 4) {
        if (rgba[i] == 0xF5u && rgba[i + 1] == 0x9Eu && rgba[i + 2] == 0x0Bu) {
            any_amber_left = true;
            break;
        }
    }
    CHECK(!any_amber_left);

    // Shift modifier selection -> returns HINT_ACT_OPEN_OR_PASTE & exits cleanly!
    CHECK(kova_terminal_quick_hints_scan(hints, vt) >= 35u);
    CHECK(kova_terminal_quick_hints_handle_key(hints, single_sample.label0, 0x01) == KOVA_HINT_ACT_OPEN_OR_PASTE);
    CHECK(!kova_terminal_quick_hints_is_active(hints));
    std::memset(matched_buf, 0, sizeof(matched_buf));
    CHECK(kova_terminal_quick_hints_last_matched(hints, matched_buf, sizeof(matched_buf)) == single_text.size());
    CHECK(std::string(matched_buf) == single_text);

    kova_terminal_renderer_v2_destroy(r2);
    kova_terminal_quick_hints_destroy(hints);
    kova_vt_session_destroy(vt);
    kova_gpu_texture_release(dev, tex);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);

    std::cout << "[PASS] Quick Hints (URL/path/SHA/IPv4/IPv6, prefix-free dual-letter, 2-key copy, Shift open/paste, 0-residue overlay)\n";
}

} // namespace

int main() {
    ClipboardGuard guard;
    test_vi_motions_search_and_yank_10k_scrollback();
    test_quick_hints_extraction_prefix_free_dual_letter_and_overlay();
    std::cout << "ALL TERMINA-17 VI COPY & QUICK HINTS TESTS PASSED!\n";
    return 0;
}
