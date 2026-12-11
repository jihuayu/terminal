#include "kova/ffi/kova_terminal_abi.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

uint64_t current_rss_bytes() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<uint64_t>(pmc.WorkingSetSize);
    }
    return 0;
#else
    struct rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
#if defined(__APPLE__)
        return static_cast<uint64_t>(ru.ru_maxrss);
#else
        return static_cast<uint64_t>(ru.ru_maxrss) * 1024ULL;
#endif
    }
    return 0;
#endif
}

struct XorShift64 {
    uint64_t s;
    explicit XorShift64(uint64_t seed) : s(seed ? seed : 0x5445524d494e4132ULL) {}
    uint64_t next() {
        uint64_t x = s;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        s = x;
        return x * 0x2545f4914f6cdd1dULL;
    }
    uint32_t next_u32(uint32_t bound) {
        return static_cast<uint32_t>(next() % bound);
    }
};

void assert_session_invariants(const kova_vt_session_t* s, const char* ctx) {
    kova_vt_state_snapshot_c_t st{};
    check(kova_vt_session_snapshot_state(s, &st), ctx);
    check(st.cols > 0 && st.rows > 0, ctx);
    check(st.cursor_row < st.rows, ctx);
    check(st.cursor_col <= st.cols, ctx);
}

void test_gigantic_unclosed_osc_dcs_apc() {
    kova_vt_session_t* s = kova_vt_session_create(80, 24);
    check(s != nullptr, "create session for gigantic unclosed sequence test");

    constexpr size_t kBombLen = 2u * 1024u * 1024u; // 2 MiB per unclosed bomb (6 MiB total)
    std::vector<uint8_t> payload(kBombLen, static_cast<uint8_t>('A'));

    const char* prefixes[3] = {"\x1b]0;", "\x1bP", "\x1b_G"};
    for (int k = 0; k < 3; ++k) {
        const std::string_view pfx(prefixes[k]);
        check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(pfx.data()), pfx.size()),
              "feed unclosed bomb prefix");
        // Feed in 64 KiB slabs to simulate streaming adversary
        for (size_t off = 0; off < payload.size(); off += 65536u) {
            const size_t n = (payload.size() - off < 65536u) ? (payload.size() - off) : 65536u;
            check(kova_vt_session_feed(s, payload.data() + off, n), "feed gigantic bomb slab");
        }
        // Close with ST and verify parser recovers cleanly to render text
        const std::string_view recover = "\x1b\\\x1b[2J\x1b[HRECOVERED";
        check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(recover.data()), recover.size()),
              "recover after gigantic bomb");
        assert_session_invariants(s, "invariants after gigantic bomb");
        kova_vt_cell_c_t row0[80]{};
        check(kova_vt_session_read_row(s, 0, row0, 80), "read row 0 after recovery");
        check(row0[0].codepoint == 'R' && row0[1].codepoint == 'E' && row0[8].codepoint == 'D',
              "parser cleanly recovers and renders RECOVERED after 2 MiB bomb");
    }

    kova_vt_session_destroy(s);
}

void test_malformed_utf8_storm() {
    kova_vt_session_t* s = kova_vt_session_create(80, 24);
    check(s != nullptr, "create session for UTF-8 storm");

    const uint8_t storm[] = {
        0x80, 0x81, 0xbf,                   // lone continuation bytes
        0xc0, 0xaf,                         // overlong 2-byte '/'
        0xc1, 0xbf,                         // overlong 2-byte
        0xe0, 0x80, 0xaf,                   // overlong 3-byte '/'
        0xed, 0xa0, 0x80,                   // UTF-16 high surrogate U+D800
        0xed, 0xbf, 0xbf,                   // UTF-16 low surrogate U+DFFF
        0xf0, 0x80, 0x80, 0xaf,             // overlong 4-byte
        0xf4, 0x90, 0x80, 0x80,             // > U+10FFFF
        0xf5, 0x80, 0x80, 0x80,             // invalid lead 0xF5
        0xfe, 0xff,                         // invalid BOM/0xFE/0xFF
        0xe2, 0x82, 0x1b, '[', '3', '1', 'm', // truncated 3-byte interrupted by ESC CSI
        'O', 'K', '\r', '\n',
    };
    // Feed both whole and 1-byte-at-a-time
    check(kova_vt_session_feed(s, storm, sizeof(storm)), "feed UTF-8 storm whole");
    for (size_t i = 0; i < sizeof(storm); ++i) {
        check(kova_vt_session_feed(s, storm + i, 1), "feed UTF-8 storm bytewise");
    }
    assert_session_invariants(s, "invariants after malformed UTF-8 storm");
    kova_vt_session_destroy(s);
}

void test_kitty_image_bombs_and_osc52_flood() {
    kova_vt_session_t* s = kova_vt_session_create(80, 24);
    check(s != nullptr, "create session for Kitty/OSC52 defense");

    kova_kitty_budget_c_t budget{};
    budget.max_dim_px = 512;
    budget.max_single_image_bytes = 64u * 1024u;
    budget.max_total_cache_bytes = 128u * 1024u;
    kova_vt_session_set_kitty_budget(s, &budget);

    // 1. Dimension bomb (1,000,000 x 1,000,000) -> rejected
    const std::string_view dim_bomb = "\x1b_Ga=T,f=32,s=1000000,v=1000000,i=1;AAAA\x1b\\";
    check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(dim_bomb.data()), dim_bomb.size()),
          "feed Kitty dimension bomb");
    check(kova_vt_session_kitty_image_count(s) == 0, "Kitty dimension bomb rejected");

    // 2. Single-image byte bomb (512x512 RGBA = 1 MiB > 64 KiB budget) -> rejected
    const std::string_view size_bomb = "\x1b_Ga=T,f=32,s=512,v=512,i=2;AAAA\x1b\\";
    check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(size_bomb.data()), size_bomb.size()),
          "feed Kitty single-image byte bomb");
    check(kova_vt_session_kitty_image_count(s) == 0, "Kitty byte-budget bomb rejected");

    // 3. Cache flood with valid 64x64 RGBA images (16 KiB each x 40 = 640 KiB > 128 KiB total budget)
    std::string small_b64(256, 'A');
    for (uint32_t id = 10; id < 50; ++id) {
        std::string cmd = "\x1b_Ga=T,f=32,s=64,v=64,i=" + std::to_string(id) + ";" + small_b64 + "\x1b\\";
        check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size()),
              "feed Kitty cache flood image");
    }
    check(kova_vt_session_kitty_resident_bytes(s) <= budget.max_total_cache_bytes,
          "Kitty resident bytes strictly bounded by total cache budget");

    // 4. Malformed / unclosed Kitty chunks
    const std::string_view bad_kitty = "\x1b_Ga=T,f=32,s=4,v=4,i=99,m=1;!!!NOT_B64!!!\x1b\\\x1b_Gm=0;***\x1b\\";
    check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(bad_kitty.data()), bad_kitty.size()),
          "feed malformed Kitty Base64");

    // 5. OSC 52 flood (500 unauthorized writes + read queries)
    const std::string osc52_payload = "\x1b]52;c;" + std::string(1024, 'A') + "\x07\x1b]52;c;?\x07";
    for (int i = 0; i < 250; ++i) {
        check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(osc52_payload.data()), osc52_payload.size()),
              "feed OSC 52 flood");
    }
    char clip[32]{};
    check(kova_vt_session_last_authorized_clipboard(s, clip, sizeof(clip)) == 0,
          "OSC 52 flood rejected under default policy");
    check(kova_vt_session_blocked_effects_count(s) >= 500u,
          "OSC 52 flood attempts counted & blocked");

    assert_session_invariants(s, "invariants after Kitty/OSC52 bombs");
    kova_vt_session_destroy(s);
}

void test_extreme_resize_thrashing() {
    kova_vt_session_t* s = kova_vt_session_create(80, 24);
    check(s != nullptr, "create session for resize thrashing");
    check(kova_vt_session_set_scrollback_budget(s, 500, 1024u * 1024u), "set scrollback budget");

    // Populate primary + scrollback with mixed ASCII/CJK/TrueColor
    std::string seed_text;
    for (int i = 0; i < 80; ++i) {
        seed_text += "\x1b[38;2;100;200;250mResizeRow " + std::to_string(i) + " 终端🚀\x1b[0m\r\n";
    }
    check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(seed_text.data()), seed_text.size()),
          "seed resize session");

    const uint32_t dims[][2] = {
        {1, 1}, {1000, 500}, {2, 1}, {500, 250},
        {1, 500}, {1000, 1}, {80, 24}, {13, 7},
    };
    const std::string_view tick = "A\xe4\xb8\xad\x1b[31m!\x1b[0m\r\n";
    for (int cycle = 0; cycle < 16; ++cycle) {
        for (const auto& d : dims) {
            check(kova_vt_session_resize(s, d[0], d[1]), "extreme resize");
            check(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(tick.data()), tick.size()),
                  "feed after extreme resize");
            assert_session_invariants(s, "invariants after extreme resize");
        }
    }

    kova_vt_session_destroy(s);
}

size_t generate_fuzz_sequence(XorShift64& rng, uint8_t* buf, size_t cap) {
    const uint32_t kind = rng.next_u32(8);
    size_t n = 0;
    auto push = [&](uint8_t b) {
        if (n < cap) buf[n++] = b;
    };
    auto push_str = [&](std::string_view sv) {
        for (char c : sv) push(static_cast<uint8_t>(c));
    };

    if (kind == 0) {
        // Malformed / huge-param CSI
        push(0x1b);
        push('[');
        if (rng.next_u32(3) == 0) push('?');
        const uint32_t params = rng.next_u32(7);
        for (uint32_t p = 0; p < params; ++p) {
            if (p > 0) push((rng.next_u32(4) == 0) ? ':' : ';');
            const uint32_t digits = 1 + rng.next_u32(10);
            for (uint32_t d = 0; d < digits; ++d) push(static_cast<uint8_t>('0' + rng.next_u32(10)));
        }
        if (rng.next_u32(3) == 0) push(static_cast<uint8_t>(0x20 + rng.next_u32(16)));
        push(static_cast<uint8_t>(0x40 + rng.next_u32(63)));
    } else if (kind == 1) {
        // Truncated or oversized OSC (52 / 8 / 0 / 133 / random)
        push(0x1b);
        push(']');
        const char* codes[5] = {"0;", "8;;javascript:", "52;c;", "133;", "99999;"};
        push_str(codes[rng.next_u32(5)]);
        const uint32_t len = rng.next_u32(48);
        for (uint32_t i = 0; i < len; ++i) push(static_cast<uint8_t>(0x20 + rng.next_u32(95)));
        const uint32_t term = rng.next_u32(3);
        if (term == 0) push(0x07);
        else if (term == 1) { push(0x1b); push('\\'); }
        // term == 2 intentionally leaves sequence unclosed
    } else if (kind == 2) {
        // Malformed Kitty APC or DCS
        push(0x1b);
        push((rng.next_u32(2) == 0) ? '_' : 'P');
        if (rng.next_u32(2) == 0) push_str("Ga=T,f=32,s=99999,v=99999;");
        const uint32_t len = rng.next_u32(32);
        for (uint32_t i = 0; i < len; ++i) push(static_cast<uint8_t>(rng.next_u32(256)));
        if (rng.next_u32(2) == 0) { push(0x1b); push('\\'); }
    } else if (kind == 3) {
        // Random raw bytes (invalid UTF-8, C0, C1, ESC storms)
        const uint32_t len = 1 + rng.next_u32(32);
        for (uint32_t i = 0; i < len; ++i) push(static_cast<uint8_t>(rng.next_u32(256)));
    } else if (kind == 4) {
        // SGR TrueColor / 256 / attributes + wide CJK / Emoji
        push_str("\x1b[38;2;");
        push_str(std::to_string(rng.next_u32(300)));
        push(';');
        push_str(std::to_string(rng.next_u32(300)));
        push(';');
        push_str(std::to_string(rng.next_u32(300)));
        push('m');
        push_str("\xe7\xbb\x88\xf0\x9f\x9a\x80\r\n");
    } else if (kind == 5) {
        // Alt-screen / DECSTBM / DECSC / DECRC / cursor jumps
        const char* seqs[6] = {
            "\x1b[?1049h", "\x1b[?1049l", "\x1b[1;5r", "\x1b[r", "\x1b" "7", "\x1b" "8"
        };
        push_str(seqs[rng.next_u32(6)]);
    } else if (kind == 6) {
        // VT102 edit ops (ICH/DCH/IL/DL/ED/EL/SU/SD)
        const char ops[8] = {'@', 'P', 'L', 'M', 'J', 'K', 'S', 'T'};
        push(0x1b);
        push('[');
        push_str(std::to_string(rng.next_u32(1000)));
        push(static_cast<uint8_t>(ops[rng.next_u32(8)]));
    } else {
        // ESC + random 1..3 bytes
        push(0x1b);
        const uint32_t len = 1 + rng.next_u32(3);
        for (uint32_t i = 0; i < len; ++i) push(static_cast<uint8_t>(rng.next_u32(256)));
    }
    return n;
}

void test_deterministic_fuzz_loop(uint64_t iterations, uint64_t seed) {
    kova_vt_session_t* s = kova_vt_session_create(80, 24);
    check(s != nullptr, "create fuzz session");
    constexpr uint32_t kMaxSbLines = 256;
    constexpr uint64_t kMaxSbBytes = 256u * 1024u;
    check(kova_vt_session_set_scrollback_budget(s, kMaxSbLines, kMaxSbBytes),
          "set fuzz scrollback budget");

    kova_kitty_budget_c_t kbudget{};
    kbudget.max_dim_px = 256;
    kbudget.max_single_image_bytes = 32u * 1024u;
    kbudget.max_total_cache_bytes = 64u * 1024u;
    kova_vt_session_set_kitty_budget(s, &kbudget);

    XorShift64 rng(seed);
    uint8_t buf[128];

    // Warm up session memory before taking baseline RSS
    for (uint64_t i = 0; i < 2000; ++i) {
        const size_t n = generate_fuzz_sequence(rng, buf, sizeof(buf));
        (void)kova_vt_session_feed(s, buf, n);
    }
    const uint64_t rss_start = current_rss_bytes();
    const auto t0 = std::chrono::steady_clock::now();

    for (uint64_t iter = 0; iter < iterations; ++iter) {
        const size_t n = generate_fuzz_sequence(rng, buf, sizeof(buf));
        check(kova_vt_session_feed(s, buf, n), "fuzz feed");

        if ((iter & 0x3fffULL) == 0x3fffULL) {
            // Periodic resize + invariant & quota verification
            const uint32_t cols = 1u + rng.next_u32(160);
            const uint32_t rows = 1u + rng.next_u32(64);
            check(kova_vt_session_resize(s, cols, rows), "fuzz periodic resize");
            assert_session_invariants(s, "fuzz periodic invariants");

            kova_scrollback_stats_c_t sb{};
            check(kova_vt_session_scrollback_stats(s, &sb), "fuzz scrollback stats");
            check(sb.active_lines <= kMaxSbLines, "fuzz scrollback lines within budget");
            check(sb.active_bytes <= kMaxSbBytes + 65536u, "fuzz scrollback bytes within budget");
            check(kova_vt_session_kitty_resident_bytes(s) <= kbudget.max_total_cache_bytes,
                  "fuzz Kitty cache within budget");
        }
    }

    const auto elapsed_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const uint64_t rss_end = current_rss_bytes();
    const uint64_t rss_delta = (rss_end > rss_start) ? (rss_end - rss_start) : 0ULL;
    // Strict RSS growth ceiling: < 64 MiB even across 1,000,000 malformed fuzz iterations
    check(rss_delta < (64ULL * 1024ULL * 1024ULL), "fuzz RSS growth strictly bounded (< 64 MiB)");

    assert_session_invariants(s, "final fuzz invariants");
    kova_vt_session_destroy(s);

    std::printf("kova_terminal_fuzz_defense_tests: %llu iterations in %.1f ms (rss_delta=%.2f MiB)\n",
                static_cast<unsigned long long>(iterations),
                elapsed_ms,
                static_cast<double>(rss_delta) / (1024.0 * 1024.0));
}

} // namespace

int main(int argc, char** argv) {
    uint64_t iterations = 100000ULL;
    uint64_t seed = 0x5445524d494e4132ULL;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg.rfind("--iterations=", 0) == 0) {
            iterations = std::strtoull(std::string(arg.substr(13)).c_str(), nullptr, 10);
        } else if (arg.rfind("--seed=", 0) == 0) {
            seed = std::strtoull(std::string(arg.substr(7)).c_str(), nullptr, 10);
        }
    }

    const auto run_phase = [](const char* name, auto fn) {
        const auto t0 = std::chrono::steady_clock::now();
        fn();
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("  [fuzz-phase] %-32s %.1f ms\n", name, ms);
        std::fflush(stdout);
    };

    run_phase("gigantic_unclosed_osc_dcs_apc", test_gigantic_unclosed_osc_dcs_apc);
    run_phase("malformed_utf8_storm", test_malformed_utf8_storm);
    run_phase("kitty_bombs_and_osc52_flood", test_kitty_image_bombs_and_osc52_flood);
    run_phase("extreme_resize_thrashing", test_extreme_resize_thrashing);
    run_phase("deterministic_fuzz_loop", [&]() { test_deterministic_fuzz_loop(iterations, seed); });

    if (g_failures != 0) {
        std::fprintf(stderr, "kova_terminal_fuzz_defense_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("kova_terminal_fuzz_defense_tests: ALL PASS\n");
    return 0;
}
