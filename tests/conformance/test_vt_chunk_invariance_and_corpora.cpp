#include "kova/ffi/kova_terminal_abi.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

void check_fmt(bool cond, const std::string& msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg.c_str());
        ++g_failures;
    }
}

struct XorShift64 {
    uint64_t state;
    explicit XorShift64(uint64_t seed) : state(seed ? seed : 0x9e3779b97f4a7c15ULL) {}
    uint64_t next() {
        uint64_t x = state;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        state = x;
        return x * 0x2545f4914f6cdd1dULL;
    }
    size_t range(size_t lo, size_t hi) {
        return lo + static_cast<size_t>(next() % (hi - lo + 1));
    }
};

class Fnv1a64 {
public:
    void feed_u8(uint8_t v) {
        h_ ^= static_cast<uint64_t>(v);
        h_ *= 1099511628211ULL;
    }
    void feed_u16(uint16_t v) {
        feed_u8(static_cast<uint8_t>(v & 0xffu));
        feed_u8(static_cast<uint8_t>((v >> 8) & 0xffu));
    }
    void feed_u32(uint32_t v) {
        feed_u16(static_cast<uint16_t>(v & 0xffffu));
        feed_u16(static_cast<uint16_t>((v >> 16) & 0xffffu));
    }
    void feed_u64(uint64_t v) {
        feed_u32(static_cast<uint32_t>(v & 0xffffffffu));
        feed_u32(static_cast<uint32_t>((v >> 32) & 0xffffffffu));
    }
    void feed_bool(bool b) { feed_u8(b ? 1u : 0u); }
    void feed_bytes(const void* ptr, size_t n) {
        const auto* p = static_cast<const uint8_t*>(ptr);
        for (size_t i = 0; i < n; ++i) feed_u8(p[i]);
    }
    void feed_cell(const kova_vt_cell_c_t& c) {
        feed_u32(c.codepoint);
        feed_u32(c.fg_rgb);
        feed_u32(c.bg_rgb);
        feed_u8(c.width);
        feed_u8(c.attrs);
        feed_u16(c.reserved);
    }
    uint64_t value() const { return h_; }

private:
    uint64_t h_ = 14695981039346656037ULL;
};

struct CapturedSession {
    kova_vt_state_snapshot_c_t state{};
    std::vector<kova_vt_cell_c_t> cells;
    kova_scrollback_stats_c_t sb_stats{};
    uint64_t screen_hash = 0;
    uint64_t scrollback_hash = 0;
    uint64_t state_hash = 0;
    std::string title;
    uint32_t bell_count = 0;
    uint32_t blocked_effects = 0;
    std::string authorized_clip;
    size_t kitty_count = 0;
    uint64_t kitty_resident = 0;
};

struct SessionConfig {
    uint32_t cols = 80;
    uint32_t rows = 24;
    bool allow_osc52_write = false;
    bool allow_osc52_read = false;
};

CapturedSession capture_session(const kova_vt_session_t* s) {
    CapturedSession cap;
    check(kova_vt_session_snapshot_state(s, &cap.state), "snapshot_state");
    const size_t total = static_cast<size_t>(cap.state.cols) * static_cast<size_t>(cap.state.rows);
    cap.cells.resize(total);

    Fnv1a64 sh;
    for (uint32_t r = 0; r < cap.state.rows; ++r) {
        kova_vt_cell_c_t* row_ptr = cap.cells.data() + static_cast<size_t>(r) * cap.state.cols;
        check(kova_vt_session_read_row(s, r, row_ptr, cap.state.cols), "read_row");
        for (uint32_t c = 0; c < cap.state.cols; ++c) {
            sh.feed_cell(row_ptr[c]);
        }
    }
    cap.screen_hash = sh.value();

    check(kova_vt_session_scrollback_stats(s, &cap.sb_stats), "scrollback_stats");
    Fnv1a64 sbh;
    sbh.feed_u32(cap.sb_stats.active_lines);
    sbh.feed_u64(cap.sb_stats.evicted_lines);
    std::vector<kova_vt_cell_c_t> sb_row(cap.state.cols);
    for (uint32_t i = 0; i < cap.sb_stats.active_lines; ++i) {
        std::memset(sb_row.data(), 0, sb_row.size() * sizeof(kova_vt_cell_c_t));
        if (kova_vt_session_read_scrollback_row(s, i, sb_row.data(), cap.state.cols)) {
            for (uint32_t c = 0; c < cap.state.cols; ++c) {
                sbh.feed_cell(sb_row[c]);
            }
        }
    }
    cap.scrollback_hash = sbh.value();

    char tbuf[512]{};
    const size_t tlen = kova_vt_session_window_title(s, tbuf, sizeof(tbuf));
    cap.title.assign(tbuf, tlen < sizeof(tbuf) ? tlen : sizeof(tbuf) - 1);
    cap.bell_count = kova_vt_session_bell_count(s);
    cap.blocked_effects = kova_vt_session_blocked_effects_count(s);
    char cbuf[512]{};
    const size_t clen = kova_vt_session_last_authorized_clipboard(s, cbuf, sizeof(cbuf));
    cap.authorized_clip.assign(cbuf, clen < sizeof(cbuf) ? clen : sizeof(cbuf) - 1);
    cap.kitty_count = kova_vt_session_kitty_image_count(s);
    cap.kitty_resident = kova_vt_session_kitty_resident_bytes(s);

    Fnv1a64 sth;
    sth.feed_u32(cap.state.cols);
    sth.feed_u32(cap.state.rows);
    sth.feed_u32(cap.state.cursor_col);
    sth.feed_u32(cap.state.cursor_row);
    sth.feed_bool(cap.state.cursor_visible);
    sth.feed_bool(cap.state.alternate_screen);
    sth.feed_bool(cap.state.app_cursor_keys);
    sth.feed_bool(cap.state.bracketed_paste);
    sth.feed_bool(cap.state.focus_reporting);
    sth.feed_bool(cap.state.mouse_sgr_1006);
    sth.feed_bool(cap.state.sync_output_2026);
    sth.feed_u32(cap.bell_count);
    sth.feed_u32(cap.blocked_effects);
    sth.feed_bytes(cap.title.data(), cap.title.size());
    sth.feed_bytes(cap.authorized_clip.data(), cap.authorized_clip.size());
    sth.feed_u64(static_cast<uint64_t>(cap.kitty_count));
    sth.feed_u64(cap.kitty_resident);
    cap.state_hash = sth.value();
    return cap;
}

enum class FeedMode { Whole, OneByte, RandomChunks };

CapturedSession run_corpus(const SessionConfig& cfg,
                           const std::vector<uint8_t>& bytes,
                           FeedMode mode,
                           uint64_t seed) {
    kova_vt_session_t* s = kova_vt_session_create(cfg.cols, cfg.rows);
    check(s != nullptr, "create session");
    if (cfg.allow_osc52_write || cfg.allow_osc52_read) {
        kova_osc_security_policy_c_t pol{};
        pol.allow_osc52_write = cfg.allow_osc52_write;
        pol.allow_osc52_read = cfg.allow_osc52_read;
        pol.max_osc52_bytes = 65536;
        pol.max_osc8_uri_bytes = 2048;
        kova_vt_session_set_osc_policy(s, &pol);
    }

    if (mode == FeedMode::Whole) {
        check(kova_vt_session_feed(s, bytes.data(), bytes.size()), "whole feed");
    } else if (mode == FeedMode::OneByte) {
        for (size_t i = 0; i < bytes.size(); ++i) {
            check(kova_vt_session_feed(s, bytes.data() + i, 1), "1-byte feed");
        }
    } else {
        XorShift64 rng(seed);
        size_t pos = 0;
        while (pos < bytes.size()) {
            size_t chunk = rng.range(1, 67);
            if (pos + chunk > bytes.size()) chunk = bytes.size() - pos;
            check(kova_vt_session_feed(s, bytes.data() + pos, chunk), "random chunk feed");
            pos += chunk;
        }
    }

    CapturedSession out = capture_session(s);
    kova_vt_session_destroy(s);
    return out;
}

void assert_sessions_identical(const std::string& label,
                               const CapturedSession& ref,
                               const CapturedSession& cand) {
    check_fmt(ref.state.cols == cand.state.cols && ref.state.rows == cand.state.rows,
              label + ": grid dimensions match");
    check_fmt(ref.state.cursor_row == cand.state.cursor_row &&
                  ref.state.cursor_col == cand.state.cursor_col &&
                  ref.state.cursor_visible == cand.state.cursor_visible,
              label + ": cursor (row, col, visible) identical");
    check_fmt(ref.state.alternate_screen == cand.state.alternate_screen &&
                  ref.state.app_cursor_keys == cand.state.app_cursor_keys &&
                  ref.state.bracketed_paste == cand.state.bracketed_paste &&
                  ref.state.focus_reporting == cand.state.focus_reporting &&
                  ref.state.mouse_sgr_1006 == cand.state.mouse_sgr_1006 &&
                  ref.state.sync_output_2026 == cand.state.sync_output_2026,
              label + ": active VT mode flags identical");
    check_fmt(ref.cells.size() == cand.cells.size(), label + ": cell count match");
    size_t first_diff = ref.cells.size();
    for (size_t i = 0; i < ref.cells.size() && i < cand.cells.size(); ++i) {
        const auto& a = ref.cells[i];
        const auto& b = cand.cells[i];
        if (a.codepoint != b.codepoint || a.fg_rgb != b.fg_rgb || a.bg_rgb != b.bg_rgb ||
            a.width != b.width || a.attrs != b.attrs || a.reserved != b.reserved) {
            first_diff = i;
            break;
        }
    }
    check_fmt(first_diff == ref.cells.size(),
              label + ": cell grid 100% identical (first_diff=" + std::to_string(first_diff) + ")");
    check_fmt(ref.screen_hash == cand.screen_hash, label + ": screen FNV-64 identical");
    check_fmt(ref.scrollback_hash == cand.scrollback_hash, label + ": scrollback FNV-64 identical");
    check_fmt(ref.sb_stats.active_lines == cand.sb_stats.active_lines,
              label + ": scrollback active_lines identical");
    check_fmt(ref.title == cand.title, label + ": window title identical");
    check_fmt(ref.bell_count == cand.bell_count, label + ": bell count identical");
    check_fmt(ref.blocked_effects == cand.blocked_effects, label + ": blocked effects identical");
    check_fmt(ref.authorized_clip == cand.authorized_clip, label + ": OSC 52 clipboard identical");
    check_fmt(ref.kitty_count == cand.kitty_count && ref.kitty_resident == cand.kitty_resident,
              label + ": Kitty graphics state identical");
    check_fmt(ref.state_hash == cand.state_hash, label + ": state FNV-64 identical");
}

CapturedSession verify_chunk_invariance(const std::string& name,
                                        const SessionConfig& cfg,
                                        const std::vector<uint8_t>& bytes) {
    const CapturedSession ref = run_corpus(cfg, bytes, FeedMode::Whole, 0);
    const CapturedSession one_b = run_corpus(cfg, bytes, FeedMode::OneByte, 0);
    assert_sessions_identical(name + " [1-byte]", ref, one_b);

    const uint64_t seeds[3] = {0x1111222233334444ULL, 0xabcdef0123456789ULL, 0xfedcba9876543210ULL};
    for (int s = 0; s < 3; ++s) {
        const CapturedSession rnd = run_corpus(cfg, bytes, FeedMode::RandomChunks, seeds[s]);
        assert_sessions_identical(name + " [rand-seed-" + std::to_string(s) + "]", ref, rnd);
    }
    return ref;
}

std::vector<uint8_t> to_bytes(std::string_view sv) {
    return std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(sv.data()),
                                reinterpret_cast<const uint8_t*>(sv.data()) + sv.size());
}

void test_protocol_corpora_invariance() {
    // 1. UTF-8 / CJK / Emoji ZWJ / Combining marks
    {
        std::string s = "\x1b[2J\x1b[H"
                        "ASCII + 中文终端 + 日本語 + 한국어\r\n"
                        "Emoji: 🚀🔥✨ ZWJ: \xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7\xe2\x80\x8d\xf0\x9f\x91\xa6 "
                        "\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbb\r\n"
                        "Combining: e\xcc\x81 a\xcc\x88 n\xcc\x83 EndLine!\r\n";
        for (int i = 0; i < 30; ++i) {
            s += "ScrollRow " + std::to_string(i) + " 测试🚀\r\n";
        }
        verify_chunk_invariance("proto_utf8_cjk_emoji_zwj", {60, 12, false, false}, to_bytes(s));
    }

    // 2. 24-bit TrueColor SGR + 256-color + attributes
    {
        std::string s = "\x1b[2J\x1b[H";
        for (int r = 0; r < 16; ++r) {
            for (int c = 0; c < 10; ++c) {
                const int rr = (r * 16 + c * 7) & 255;
                const int gg = (c * 25 + r * 5) & 255;
                const int bb = (255 - r * 12) & 255;
                s += "\x1b[1;3;4;38;2;" + std::to_string(rr) + ";" + std::to_string(gg) + ";" +
                     std::to_string(bb) + ";48;5;" + std::to_string((r * 10 + c) % 256) + "mX";
            }
            s += "\x1b[0m\r\n";
        }
        verify_chunk_invariance("proto_truecolor_sgr", {80, 24, false, false}, to_bytes(s));
    }

    // 3. DEC modes, margins, alt-screen roundtrip
    {
        std::string s = "\x1b[2J\x1b[HPrimaryTop\r\n"
                        "\x1b[?1h\x1b[?2004h\x1b[?1004h\x1b[?1006h\x1b[?2026h"
                        "\x1b[?1049h\x1b[2;10r\x1b[2;1HAltRow2\r\nAltRow3\x1b[r\x1b[?1049l"
                        "\x1b[?25l\x1b[?2026lPrimaryAfterAlt\r\n";
        verify_chunk_invariance("proto_dec_modes_margins_alt", {80, 24, false, false}, to_bytes(s));
    }

    // 4. Kitty Graphics Base64 chunked payload (m=1 -> m=0)
    {
        // 4x2 RGBA = 32 bytes -> 44 Base64 chars (43 data + 1 '=' pad), split across 2 streaming chunks
        const std::string chunk1 = "\x1b_Ga=T,f=32,s=4,v=2,c=2,r=1,i=7,m=1;////////////////////////\x1b\\";
        const std::string chunk2 = "\x1b_Gm=0;AAAAAAAAAAAAAAAAAAA=\x1b\\";
        const std::string s = "\x1b[2J\x1b[HBeforeKitty\r\n" + chunk1 + chunk2 + "AfterKitty";
        const CapturedSession cap = verify_chunk_invariance("proto_kitty_chunked", {80, 24, false, false}, to_bytes(s));
        check(cap.kitty_count == 1 && cap.kitty_resident == 32u, "Kitty chunked image committed");
    }

    // 5. OSC 0/2/7/8/52/133 + CSI DSR
    {
        const std::string s =
            "\x1b]0;Kova Invariance Title\x07"
            "\x1b]7;file://localhost/tmp/project\x07"
            "\x1b]133;A\x07" "$ \x1b]133;B\x07" "echo ok\r\n\x1b]133;C\x07"
            "\x1b]8;;https://kova.dev/spec\x07" "LINK\x1b]8;;\x07 "
            "\x1b]8;;javascript:alert(1)\x07" "BAD\x1b]8;;\x07\r\n"
            "\x1b]52;c;SGVsbG8gT1NDNTI=\x07"
            "\x1b]52;c;?\x07"
            "\x1b]133;D;0\x07\x07"
            "\x1b[6n";
        const CapturedSession cap = verify_chunk_invariance("proto_osc_52_7_8_133_csi", {80, 24, true, false}, to_bytes(s));
        check(cap.title == "Kova Invariance Title", "OSC 0 title preserved");
        check(cap.authorized_clip == "SGVsbG8gT1NDNTI=", "authorized OSC 52 write preserved");
        check(cap.blocked_effects >= 2, "javascript OSC 8 & unauthorized OSC 52 read blocked");
    }
}

int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool load_escaped_fixture(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.clear();
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        for (size_t i = 0; i < line.size(); ++i) {
            if (line[i] == '\\' && i + 1 < line.size()) {
                const char nxt = line[i + 1];
                if (nxt == 'x' && i + 3 < line.size()) {
                    const int hi = hex_val(line[i + 2]);
                    const int lo = hex_val(line[i + 3]);
                    if (hi >= 0 && lo >= 0) {
                        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
                        i += 3;
                        continue;
                    }
                } else if (nxt == 'r') {
                    out.push_back('\r');
                    ++i;
                    continue;
                } else if (nxt == 'n') {
                    out.push_back('\n');
                    ++i;
                    continue;
                } else if (nxt == 't') {
                    out.push_back('\t');
                    ++i;
                    continue;
                } else if (nxt == '\\') {
                    out.push_back('\\');
                    ++i;
                    continue;
                }
            }
            out.push_back(static_cast<uint8_t>(line[i]));
        }
    }
    return true;
}

struct GoldenEntry {
    std::string name;
    uint32_t cols = 80;
    uint32_t rows = 24;
    size_t byte_len = 0;
    uint32_t cursor_row = 0;
    uint32_t cursor_col = 0;
    bool alt_screen = false;
    uint64_t screen_hash = 0;
    uint64_t scrollback_hash = 0;
    uint64_t state_hash = 0;
};

bool load_manifest(const std::string& path, std::vector<GoldenEntry>& entries) {
    std::ifstream in(path);
    if (!in) return false;
    entries.clear();
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::istringstream iss(line);
        GoldenEntry e;
        int alt = 0;
        std::string sh, sbh, sth;
        if (!(iss >> e.name >> e.cols >> e.rows >> e.byte_len >> e.cursor_row >> e.cursor_col >> alt >> sh >> sbh >> sth)) {
            return false;
        }
        e.alt_screen = (alt != 0);
        e.screen_hash = std::strtoull(sh.c_str(), nullptr, 16);
        e.scrollback_hash = std::strtoull(sbh.c_str(), nullptr, 16);
        e.state_hash = std::strtoull(sth.c_str(), nullptr, 16);
        entries.push_back(e);
    }
    return !entries.empty();
}

void semantic_check_fixture(const std::string& name, const CapturedSession& cap) {
    if (name == "neovim_tui.vt.esc") {
        check(cap.state.alternate_screen, "neovim: alternate screen active");
        check(cap.state.app_cursor_keys, "neovim: DECCKM active");
        check(cap.state.mouse_sgr_1006, "neovim: SGR 1006 mouse active");
        check(cap.state.bracketed_paste, "neovim: bracketed paste active");
        check(!cap.state.sync_output_2026, "neovim: DEC 2026 frame committed");
    } else if (name == "less_pager.vt.esc") {
        check(!cap.state.alternate_screen, "less: restored to primary screen");
        check(!cap.state.app_cursor_keys, "less: DECCKM disabled on exit");
        // Row 0 starts with PRIMARY_BEFORE_LESS_ROW1
        check(cap.cells[0].codepoint == 'P' && cap.cells[1].codepoint == 'R',
              "less: primary screen content preserved after alt-screen exit");
    } else if (name == "btop_dashboard.vt.esc") {
        check(cap.state.alternate_screen && !cap.state.cursor_visible,
              "btop: alt-screen active and cursor hidden");
        bool saw_braille = false;
        for (const auto& c : cap.cells) {
            if (c.codepoint >= 0x2800u && c.codepoint <= 0x28ffu) {
                saw_braille = true;
                break;
            }
        }
        check(saw_braille, "btop: Unicode Braille graph cells rendered");
    } else if (name == "tmux_multipane.vt.esc") {
        // Vertical pane divider '│' (U+2502) at col 39 (1-based col 40)
        check(cap.cells[39].codepoint == 0x2502u, "tmux: vertical split border rendered at col 40");
    } else if (name == "vttest_core.vt.esc") {
        check(!cap.state.alternate_screen, "vttest: restored from alt-screen");
        check(cap.cells[0].codepoint == '=', "vttest: header preserved on row 0");
    } else if (name == "zsh_line_edit.vt.esc") {
        check(!cap.state.alternate_screen, "zsh: primary screen active");
    }
}

void test_golden_fixtures(const std::string& fixtures_dir, bool print_manifest) {
    if (print_manifest) {
        const char* names[6] = {
            "vttest_core.vt.esc",
            "zsh_line_edit.vt.esc",
            "neovim_tui.vt.esc",
            "tmux_multipane.vt.esc",
            "less_pager.vt.esc",
            "btop_dashboard.vt.esc",
        };
        std::printf("# name cols rows bytes cursor_row cursor_col alt screen_fnv64 scrollback_fnv64 state_fnv64\n");
        for (const char* name : names) {
            std::vector<uint8_t> bytes;
            check_fmt(load_escaped_fixture(fixtures_dir + "/" + name, bytes),
                      std::string("load fixture ") + name);
            const CapturedSession cap = verify_chunk_invariance(name, {80, 24, false, false}, bytes);
            semantic_check_fixture(name, cap);
            std::printf("%s %u %u %zu %u %u %d %016llx %016llx %016llx\n",
                        name, cap.state.cols, cap.state.rows, bytes.size(),
                        cap.state.cursor_row, cap.state.cursor_col,
                        cap.state.alternate_screen ? 1 : 0,
                        static_cast<unsigned long long>(cap.screen_hash),
                        static_cast<unsigned long long>(cap.scrollback_hash),
                        static_cast<unsigned long long>(cap.state_hash));
        }
        return;
    }

    std::vector<GoldenEntry> entries;
    check_fmt(load_manifest(fixtures_dir + "/manifest.txt", entries),
              "load golden manifest from " + fixtures_dir + "/manifest.txt");
    check(entries.size() == 6, "manifest contains all 6 curated corpora");

    for (const auto& e : entries) {
        std::vector<uint8_t> bytes;
        check_fmt(load_escaped_fixture(fixtures_dir + "/" + e.name, bytes),
                  "load golden fixture " + e.name);
        check_fmt(bytes.size() == e.byte_len,
                  e.name + ": decoded byte length matches manifest");
        const CapturedSession cap = verify_chunk_invariance(e.name, {e.cols, e.rows, false, false}, bytes);
        semantic_check_fixture(e.name, cap);

        check_fmt(cap.state.cursor_row == e.cursor_row && cap.state.cursor_col == e.cursor_col,
                  e.name + ": golden cursor matches manifest");
        check_fmt(cap.state.alternate_screen == e.alt_screen,
                  e.name + ": golden alt-screen matches manifest");
        check_fmt(cap.screen_hash == e.screen_hash,
                  e.name + ": golden screen FNV-64 matches manifest");
        check_fmt(cap.scrollback_hash == e.scrollback_hash,
                  e.name + ": golden scrollback FNV-64 matches manifest");
        check_fmt(cap.state_hash == e.state_hash,
                  e.name + ": golden state FNV-64 matches manifest");
    }
}

} // namespace

int main(int argc, char** argv) {
#ifdef KOVA_TERMINAL_FIXTURES_DIR
    std::string fixtures_dir = KOVA_TERMINAL_FIXTURES_DIR;
#else
    std::string fixtures_dir = "tests/fixtures";
#endif
    bool print_manifest = false;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "--print-manifest") {
            print_manifest = true;
        } else if (arg.rfind("--fixtures=", 0) == 0) {
            fixtures_dir = std::string(arg.substr(11));
        }
    }

    test_protocol_corpora_invariance();
    test_golden_fixtures(fixtures_dir, print_manifest);

    if (g_failures != 0) {
        std::fprintf(stderr, "kova_terminal_chunk_invariance_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    if (!print_manifest) {
        std::printf("kova_terminal_chunk_invariance_tests: ALL PASS (5 protocol corpora + 6 golden fixtures x 5 chunk modes)\n");
    }
    return 0;
}
