#include "kova/ffi/kova_terminal_abi.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

constexpr const char* kUtf8CjkTag = "\xe4\xb8\xad\xe6\x96\x87\xe6\x97\xa5\xe5\xbf\x97"; /* 中文日志 (8 cols) */
constexpr const char* kUtf8CjkNiHao = "\xe4\xbd\xa0\xe5\xa5\xbd";                       /* 你好 (4 cols) */
constexpr const char* kUtf8Check = "\xe2\x9c\x93";                                      /* ✓ (1 col, 3B UTF-8) */
constexpr const char* kUtf8Arrow = "\xe2\x86\x92";                                      /* → (1 col, 3B UTF-8) */
constexpr const char* kUtf8CjkPerf = "\xe6\x80\xa7\xe8\x83\xbd\xe6\x8c\x87\xe6\xa0\x87"; /* 性能指标 (8 cols) */
constexpr const char* kUtf8Micro = "\xc2\xb5";                                          /* µ (1 col, 2B UTF-8) */

const char* platform_name() {
#if defined(_WIN32)
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#elif defined(__linux__)
    return "linux";
#else
    return "unknown";
#endif
}

struct CliOptions {
    bool json_output = false;
    bool list_only = false;
    bool enforce_gates = true;
    std::string suite = "default"; // "default" | "core" | "all" | "render_pal"
    std::vector<std::string> filters;
};

struct BenchSpec {
    const char* id;
    const char* title;
    const char* gate_group; // "core" | "kov-1470"
};

constexpr BenchSpec kAllSpecs[] = {
    {"render_160x48", "160x48 Full-Screen Frame Batch Render", "core"},
    {"vt_alt_screen", "Pure-Kova VT Stream Parse (Alt-Screen ASCII)", "core"},
    {"vt_primary_scroll", "Pure-Kova VT Stream Parse (Primary Scrolling ASCII)", "core"},
    {"vt_truecolor_cjk", "Pure-Kova VT Stream Parse (24-bit TrueColor + UTF-8/CJK)", "core"},
    {"scrollback_100k_mem", "100k-Line Compact Arena Scrollback Memory", "core"},
    {"search_100k_utf8", "100k-Line Zero-Alloc UTF-8 Search", "core"},
    {"search_100k_cjk_cols", "100k-Line CJK Search Cols & Concurrent-Feed", "core"},
    {"burst_512k_render", "512 KiB Coalesced Scrolling Burst + 1 Render", "core"},
    {"resize_100k_reflow", "100k-Line Resize Viewport Reflow Latency", "core"},
    {"input_to_present", "Input-to-Present Latency (Encode->Feed->Render P99)", "core"},
    {"render_4k_2x_incremental", "4K 2x (240x80 @ 2x) Incremental 1-Row Render", "core"},
    {"render_4k_2x_scroll", "4K 2x (240x80 @ 2x) 1-Row Scroll Render", "kov-1470"},
};

struct BenchResult {
    std::string id;
    std::string title;
    std::string gate_group = "core";
    std::string unit;
    std::string gate_op;
    double value = 0.0;
    double gate = 0.0;
    bool gate_passed = true;
    std::string gate_desc;
    std::string detail;
    std::string extra_json;
};

void require_setup(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "[SETUP FAIL] %s\n", msg);
        std::exit(1);
    }
}

void require_gate(bool cond, const char* msg, bool enforce_now, int& failed_gates) {
    if (!cond) {
        ++failed_gates;
        if (enforce_now) {
            std::fprintf(stderr, "[GATE FAIL] %s\n", msg);
        }
    }
}

bool matches_suite(const CliOptions& cli, std::string_view id) {
    if (cli.suite == "default" || cli.suite == "all") {
        return true;
    }
    if (cli.suite == "core") {
        return id != "render_4k_2x_scroll";
    }
    if (cli.suite == "render_pal") {
        return id == "render_4k_2x_incremental" || id == "render_4k_2x_scroll";
    }
    return false;
}

bool is_gate_enforced_for_case(const CliOptions& cli, const BenchResult& r) {
    if (!cli.enforce_gates) {
        return false;
    }
    if (r.gate_group == "kov-1470") {
        // Cross-repo dependency on kova-ui KOV-1470: strictly enforced under
        // --suite=all, --suite=render_pal, or explicit --filter targeting it;
        // reported as deferred under unfiltered default CTest until KOV-1470 lands.
        return cli.suite == "all" || cli.suite == "render_pal" || !cli.filters.empty();
    }
    return true;
}

bool matches_filter(const CliOptions& cli, std::string_view id) {
    if (!matches_suite(cli, id)) {
        return false;
    }
    if (cli.filters.empty()) {
        return true;
    }
    for (const auto& pat : cli.filters) {
        if (id.find(pat) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

void add_filter_tokens(CliOptions& cli, std::string_view raw) {
    size_t start = 0;
    while (start <= raw.size()) {
        const size_t comma = raw.find(',', start);
        const std::string_view tok =
            (comma == std::string_view::npos) ? raw.substr(start) : raw.substr(start, comma - start);
        if (!tok.empty()) {
            cli.filters.emplace_back(tok);
        }
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
}

void print_usage(const char* argv0) {
    std::fprintf(stderr,
                 "Usage: %s [--suite=default|core|all|render_pal] [--filter=<pat[,pat2]>] [--json] [--list] [--no-gates|--report-only]\n",
                 argv0);
}

CliOptions parse_cli(int argc, char** argv) {
    CliOptions cli;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--json") {
            cli.json_output = true;
        } else if (arg == "--list") {
            cli.list_only = true;
        } else if (arg == "--no-gates" || arg == "--report-only") {
            cli.enforce_gates = false;
        } else if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            std::exit(0);
        } else if (arg.rfind("--suite=", 0) == 0) {
            cli.suite = std::string(arg.substr(8));
        } else if (arg == "--suite" && i + 1 < argc) {
            cli.suite = std::string(argv[++i]);
        } else if (arg.rfind("--filter=", 0) == 0) {
            add_filter_tokens(cli, arg.substr(9));
        } else if (arg == "--filter" && i + 1 < argc) {
            add_filter_tokens(cli, argv[++i]);
        } else {
            std::fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            print_usage(argv[0]);
            std::exit(2);
        }
    }
    if (cli.suite != "default" && cli.suite != "all" && cli.suite != "core" && cli.suite != "render_pal") {
        std::fprintf(stderr, "Invalid --suite=%s (expected: default, core, all, render_pal)\n", cli.suite.c_str());
        std::exit(2);
    }
    return cli;
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char ch : s) {
        switch (ch) {
            case '\\': out.append("\\\\"); break;
            case '"': out.append("\\\""); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default: out.push_back(ch); break;
        }
    }
    return out;
}

BenchResult bench_render_160x48(kova_gpu_device_t* dev, kova_glyph_atlas_t* atlas) {
    kova_gpu_texture_handle_c_t tex{};
    require_setup(kova_gpu_texture_create(dev, 1300, 840, &tex), "create 160x48 texture");

    kova_vt_session_t* s_grid = kova_vt_session_create(160, 48);
    require_setup(s_grid != nullptr, "create 160x48 vt session");
    std::string screen_payload;
    for (uint32_t r = 0; r < 48; ++r) {
        char buf[256];
        const int n = std::snprintf(
            buf, sizeof(buf),
            "\x1b[1;32m[2026-12-10 15:30:%02u]\x1b[0m \x1b[44;97m INFO \x1b[0m "
            "kova::terminal::batch_renderer row=%02u throughput_ok=true latency_sub_ms=1 cols=160_fill_padding_xyz_0123456789\r\n",
            r % 60, r);
        screen_payload.append(buf, static_cast<size_t>(n));
    }
    require_setup(kova_vt_session_feed(
                      s_grid, reinterpret_cast<const uint8_t*>(screen_payload.data()), screen_payload.size()),
                  "feed 160x48 screen");

    const kova_terminal_render_opts_c_t opts{8.0f, 17.0f, 13.0f, 6.0f, 0, 2, 40, 2};
    kova_terminal_render_stats_c_t rstats{};
    for (int w = 0; w < 2; ++w) {
        require_setup(kova_terminal_render_to_texture(dev, tex, atlas, s_grid, &opts, &rstats),
                      "warmup 160x48 render");
    }
    constexpr int kRenderFrames = 40;
    std::vector<double> frame_ms;
    frame_ms.reserve(kRenderFrames);
    double sum_ms = 0.0;
    for (int f = 0; f < kRenderFrames; ++f) {
        const auto tf0 = Clock::now();
        (void)kova_terminal_render_to_texture(dev, tex, atlas, s_grid, &opts, &rstats);
        const double dt = std::chrono::duration<double, std::milli>(Clock::now() - tf0).count();
        frame_ms.push_back(dt);
        sum_ms += dt;
    }
    std::sort(frame_ms.begin(), frame_ms.end());
    const double render_ms = frame_ms[frame_ms.size() / 2];
    const double mean_ms = sum_ms / static_cast<double>(kRenderFrames);
    const double p95_ms = frame_ms[(frame_ms.size() * 95) / 100];

    kova_vt_session_destroy(s_grid);
    (void)kova_gpu_texture_release(dev, tex);

    BenchResult res;
    res.id = "render_160x48";
    res.title = "160x48 Full-Screen Frame Batch Render";
    res.unit = "ms/frame";
    res.gate_op = "<";
    res.value = render_ms;
    res.gate = 2.0;
    res.gate_passed = (render_ms < 2.0);
    res.gate_desc = "160x48 render latency must be < 2.0 ms/frame";
    char extra[224];
    std::snprintf(extra, sizeof(extra),
                  "\"frames\":%d,\"median_ms\":%.4f,\"mean_ms\":%.4f,\"p95_ms\":%.4f,\"glyph_draws\":%u,\"bg_span_draws\":%u",
                  kRenderFrames, render_ms, mean_ms, p95_ms, rstats.glyph_draws, rstats.bg_span_draws);
    res.extra_json = extra;
    return res;
}

BenchResult bench_vt_alt_screen() {
    kova_vt_session_t* s_vt = kova_vt_session_create(120, 40);
    require_setup(s_vt != nullptr, "create alt-screen vt session");
    const char* alt_on = "\x1b[?1049h";
    require_setup(kova_vt_session_feed(s_vt, reinterpret_cast<const uint8_t*>(alt_on), std::strlen(alt_on)),
                  "enter alt screen");

    std::string chunk;
    chunk.reserve(65536);
    const std::string line_sample =
        "\x1b[1;1H\x1b[32mbuild/release/kova_terminal\x1b[0m compiling pure-kova fast ASCII span path 0123456789ABCDEF "
        "x86_64-unknown-linux-gnu [OK]\r\n"
        "warning_count=0 errors=0 elapsed=0.42ms simd_span_coalesced=true arena_slab=64KiB______________________\r\n";
    while (chunk.size() + line_sample.size() <= 65536) {
        chunk.append(line_sample);
    }
    constexpr int kVtChunks = 512;
    const size_t total_bytes = chunk.size() * kVtChunks;
    const auto t0 = Clock::now();
    for (int i = 0; i < kVtChunks; ++i) {
        (void)kova_vt_session_feed(s_vt, reinterpret_cast<const uint8_t*>(chunk.data()), chunk.size());
    }
    const double sec = std::chrono::duration<double>(Clock::now() - t0).count();
    const double mb_s = (static_cast<double>(total_bytes) / (1024.0 * 1024.0)) / sec;
    kova_vt_session_destroy(s_vt);

    BenchResult res;
    res.id = "vt_alt_screen";
    res.title = "Pure-Kova VT Stream Parse (Alt-Screen ASCII)";
    res.unit = "MB/s";
    res.gate_op = ">=";
    res.value = mb_s;
    res.gate = 350.0;
    res.gate_passed = (mb_s >= 350.0);
    res.gate_desc = "VT alt-screen throughput must be >= 350.0 MB/s";
    char extra[96];
    std::snprintf(extra, sizeof(extra), "\"total_bytes\":%zu,\"elapsed_ms\":%.3f", total_bytes, sec * 1000.0);
    res.extra_json = extra;
    return res;
}

BenchResult bench_vt_primary_scroll() {
    kova_vt_session_t* s = kova_vt_session_create(120, 40);
    require_setup(s != nullptr, "create primary-scroll vt session");
    require_setup(kova_vt_session_set_scrollback_budget(s, 100000u, 64ull * 1024ull * 1024ull),
                  "set primary-scroll budget");

    std::string chunk;
    chunk.reserve(65536);
    const std::string line =
        "2026-12-11T12:00:00Z [INFO] kova::terminal::scroll worker=07 ring_row=ok payload=0123456789abcdef_xyz\r\n";
    while (chunk.size() + line.size() <= 65536) {
        chunk.append(line);
    }
    constexpr int kChunks = 256; // ~16 MiB continuous primary-screen scrolling (~160k lines)
    const size_t total_bytes = chunk.size() * kChunks;
    const auto t0 = Clock::now();
    for (int i = 0; i < kChunks; ++i) {
        (void)kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(chunk.data()), chunk.size());
    }
    const double sec = std::chrono::duration<double>(Clock::now() - t0).count();
    const double mb_s = (static_cast<double>(total_bytes) / (1024.0 * 1024.0)) / sec;

    kova_scrollback_stats_c_t sb_stats{};
    require_setup(kova_vt_session_scrollback_stats(s, &sb_stats), "query primary-scroll stats");
    kova_vt_session_destroy(s);

    BenchResult res;
    res.id = "vt_primary_scroll";
    res.title = "Pure-Kova VT Stream Parse (Primary Scrolling ASCII)";
    res.unit = "MB/s";
    res.gate_op = ">=";
    res.value = mb_s;
    res.gate = 250.0;
    res.gate_passed = (mb_s >= 250.0 && sb_stats.active_lines == 100000u);
    res.gate_desc = "Primary-screen scrolling ASCII throughput must be >= 250.0 MB/s";
    char det[128];
    std::snprintf(det, sizeof(det), "active_lines=%u, evicted=%llu",
                  sb_stats.active_lines, static_cast<unsigned long long>(sb_stats.evicted_lines));
    res.detail = det;
    char extra[160];
    std::snprintf(extra, sizeof(extra),
                  "\"total_bytes\":%zu,\"elapsed_ms\":%.3f,\"active_lines\":%u,\"evicted_lines\":%llu",
                  total_bytes, sec * 1000.0, sb_stats.active_lines,
                  static_cast<unsigned long long>(sb_stats.evicted_lines));
    res.extra_json = extra;
    return res;
}

BenchResult bench_vt_truecolor_cjk() {
    kova_vt_session_t* s = kova_vt_session_create(120, 40);
    require_setup(s != nullptr, "create truecolor+cjk vt session");
    require_setup(kova_vt_session_set_scrollback_budget(s, 100000u, 64ull * 1024ull * 1024ull),
                  "set truecolor+cjk budget");

    std::string chunk;
    chunk.reserve(65536);
    std::string line;
    line.append("\x1b[38;2;88;166;255m[");
    line.append(kUtf8CjkTag);
    line.append("]\x1b[0m \x1b[48;2;22;27;34m\x1b[38;2;63;185;80m ");
    line.append(kUtf8Check);
    line.append(" OK \x1b[0m \x1b[38;5;214m");
    line.append(kUtf8CjkPerf);
    line.append("\x1b[0m ");
    line.append(kUtf8Arrow);
    line.append(" truecolor_sgr=24bit utf8=");
    line.append(kUtf8CjkNiHao);
    line.append(" latency=310");
    line.append(kUtf8Micro);
    line.append("s\r\n");
    while (chunk.size() + line.size() <= 65536) {
        chunk.append(line);
    }
    constexpr int kChunks = 128; // ~8 MiB TrueColor + UTF-8/CJK scrolling stream
    const size_t total_bytes = chunk.size() * kChunks;
    const auto t0 = Clock::now();
    for (int i = 0; i < kChunks; ++i) {
        (void)kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(chunk.data()), chunk.size());
    }
    const double sec = std::chrono::duration<double>(Clock::now() - t0).count();
    const double mb_s = (static_cast<double>(total_bytes) / (1024.0 * 1024.0)) / sec;
    kova_vt_session_destroy(s);

    BenchResult res;
    res.id = "vt_truecolor_cjk";
    res.title = "Pure-Kova VT Stream Parse (24-bit TrueColor + UTF-8/CJK)";
    res.unit = "MB/s";
    res.gate_op = ">=";
    res.value = mb_s;
    res.gate = 150.0;
    res.gate_passed = (mb_s >= 150.0);
    res.gate_desc = "24-bit TrueColor + UTF-8/CJK throughput must be >= 150.0 MB/s";
    char extra[96];
    std::snprintf(extra, sizeof(extra), "\"total_bytes\":%zu,\"elapsed_ms\":%.3f", total_bytes, sec * 1000.0);
    res.extra_json = extra;
    return res;
}

kova_vt_session_t* create_100k_scrollback_session(bool cjk_prefix) {
    kova_vt_session_t* s_sb = kova_vt_session_create(80, 24);
    require_setup(s_sb != nullptr, "create 100k scrollback session");
    require_setup(kova_vt_session_set_scrollback_budget(s_sb, 100000u, 64ull * 1024ull * 1024ull),
                  "set 100k scrollback budget");
    std::string sb_batch;
    sb_batch.reserve(65536);
    for (int i = 0; i < 100024; ++i) {
        char lbuf[160];
        int n = 0;
        const bool is_match = (i % 2500 == 1234) || (cjk_prefix && i == 100010);
        if (is_match) {
            if (cjk_prefix) {
                /* "2026-12-10 [" (12) + "中文日志" (8) + "] req=001234 " (13) = col 33;
                 * "WARP_NEEDLE_" (12) + "你好" (4) = 16 cols -> [33..49). Total 55 cols (< 80). */
                n = std::snprintf(lbuf, sizeof(lbuf),
                                  "2026-12-10 [%s] req=%06d WARP_NEEDLE_%s trace\r\n",
                                  kUtf8CjkTag, i, kUtf8CjkNiHao);
            } else {
                n = std::snprintf(lbuf, sizeof(lbuf),
                                  "2026-12-10T15:00:00Z [WARN] req=%06d WARP_NEEDLE_%s trace_ok\r\n",
                                  i, kUtf8CjkNiHao);
            }
        } else {
            n = std::snprintf(lbuf, sizeof(lbuf),
                              "2026-12-10T15:00:00Z [INFO] req=%06d worker=04 status=200 ok\r\n", i);
        }
        sb_batch.append(lbuf, static_cast<size_t>(n));
        if (sb_batch.size() >= 60000) {
            (void)kova_vt_session_feed(s_sb, reinterpret_cast<const uint8_t*>(sb_batch.data()), sb_batch.size());
            sb_batch.clear();
        }
    }
    if (!sb_batch.empty()) {
        (void)kova_vt_session_feed(s_sb, reinterpret_cast<const uint8_t*>(sb_batch.data()), sb_batch.size());
    }
    (void)kova_vt_session_idle_compress_scrollback(s_sb);
    return s_sb;
}

void bench_scrollback_and_utf8_search(bool want_mem,
                                      bool want_search,
                                      std::vector<BenchResult>& out) {
    kova_vt_session_t* s_sb = create_100k_scrollback_session(false);

    if (want_mem) {
        kova_scrollback_stats_c_t sb_stats{};
        require_setup(kova_vt_session_scrollback_stats(s_sb, &sb_stats), "query 100k scrollback stats");
        const double sb_mib = static_cast<double>(sb_stats.active_bytes) / (1024.0 * 1024.0);

        BenchResult res;
        res.id = "scrollback_100k_mem";
        res.title = "100k-Line Compact Arena Scrollback Memory";
        res.unit = "MiB";
        res.gate_op = "<=";
        res.value = sb_mib;
        res.gate = 25.0;
        res.gate_passed = (sb_stats.active_lines == 100000u && sb_mib <= 25.0);
        res.gate_desc = "100k scrollback must hold 100,000 lines in <= 25.0 MiB";
        char det[96];
        std::snprintf(det, sizeof(det), "lines=%u, compressed=%u",
                      sb_stats.active_lines, sb_stats.compressed_lines);
        res.detail = det;
        char extra[160];
        std::snprintf(extra, sizeof(extra),
                      "\"active_lines\":%u,\"compressed_lines\":%u,\"active_bytes\":%llu",
                      sb_stats.active_lines, sb_stats.compressed_lines,
                      static_cast<unsigned long long>(sb_stats.active_bytes));
        res.extra_json = extra;
        out.push_back(std::move(res));
    }

    if (want_search) {
        std::string needle = std::string("WARP_NEEDLE_") + kUtf8CjkNiHao;
        const auto t0 = Clock::now();
        kova_vt_search_t* q = kova_vt_search_create(s_sb, needle.c_str(), needle.size());
        require_setup(q != nullptr, "create 100k utf8 search");
        while (kova_vt_search_tick(q, 25000u) == KOVA_SEARCH_RUNNING) {}
        const double search_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        const size_t hits = kova_vt_search_match_count(q);
        kova_vt_search_destroy(q);

        BenchResult res;
        res.id = "search_100k_utf8";
        res.title = "100k-Line Zero-Alloc UTF-8 Search";
        res.unit = "ms";
        res.gate_op = "<";
        res.value = search_ms;
        res.gate = 15.0;
        res.gate_passed = (hits == 40u && search_ms < 15.0);
        res.gate_desc = "100k UTF-8 search must find 40 hits in < 15.0 ms";
        char det[64];
        std::snprintf(det, sizeof(det), "hits=%zu", hits);
        res.detail = det;
        char extra[64];
        std::snprintf(extra, sizeof(extra), "\"hits\":%zu", hits);
        res.extra_json = extra;
        out.push_back(std::move(res));
    }

    kova_vt_session_destroy(s_sb);
}

BenchResult bench_search_100k_cjk_cols() {
    kova_vt_session_t* s = create_100k_scrollback_session(true);
    std::string needle = std::string("WARP_NEEDLE_") + kUtf8CjkNiHao;

    const auto t0 = Clock::now();
    kova_vt_search_t* q = kova_vt_search_create(s, needle.c_str(), needle.size());
    require_setup(q != nullptr, "create 100k cjk search");
    while (kova_vt_search_tick(q, 25000u) == KOVA_SEARCH_RUNNING) {}
    const double search_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    const size_t hits = kova_vt_search_match_count(q);

    constexpr uint32_t kExpectedColStart = 33u;
    constexpr uint32_t kExpectedColEnd = 49u;
    size_t col_mismatches = 0;
    size_t scrollback_hits = 0;
    size_t primary_hits = 0;
    uint32_t sample_start = 0;
    uint32_t sample_end = 0;
    for (size_t i = 0; i < hits; ++i) {
        kova_vt_search_match_c_t m{};
        require_setup(kova_vt_search_get_match(q, i, &m), "get cjk search match");
        if (i == 0) {
            sample_start = m.col_start;
            sample_end = m.col_end;
        }
        if (m.row_index < 0) {
            ++scrollback_hits;
        } else {
            ++primary_hits;
        }
        if (m.col_start != kExpectedColStart || m.col_end != kExpectedColEnd) {
            ++col_mismatches;
        }
    }
    kova_vt_search_destroy(q);

    // Concurrent-feed safety: start incremental search, mutate/evict scrollback mid-search, finish cleanly.
    kova_vt_search_t* q_conc = kova_vt_search_create(s, needle.c_str(), needle.size());
    require_setup(q_conc != nullptr, "create concurrent-feed search");
    const uint32_t st1 = kova_vt_search_tick(q_conc, 10000u);
    std::string evict_burst;
    evict_burst.reserve(160000);
    for (int i = 0; i < 2048; ++i) {
        evict_burst.append("2026-12-11T12:01:00Z [INFO] concurrent_evict_line_padding_0123456789abcdef\r\n");
    }
    require_setup(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(evict_burst.data()), evict_burst.size()),
                  "feed concurrent eviction burst");
    uint32_t st_final = st1;
    int guard_iters = 0;
    while (st_final == KOVA_SEARCH_RUNNING && guard_iters < 32) {
        st_final = kova_vt_search_tick(q_conc, 25000u);
        ++guard_iters;
    }
    const bool concurrent_safe = (st_final == KOVA_SEARCH_COMPLETED || st_final == KOVA_SEARCH_CANCELED);
    kova_vt_search_destroy(q_conc);
    kova_vt_session_destroy(s);

    BenchResult res;
    res.id = "search_100k_cjk_cols";
    res.title = "100k-Line CJK Search Cols & Concurrent-Feed";
    res.unit = "ms";
    res.gate_op = "<";
    res.value = search_ms;
    res.gate = 15.0;
    res.gate_passed = (hits == 41u && scrollback_hits == 40u && primary_hits == 1u &&
                       col_mismatches == 0u && concurrent_safe && search_ms < 15.0);
    res.gate_desc =
        "100k CJK search must find 41 hits with exact display cols [33..49), concurrent-feed safe, in < 15.0 ms";
    char det[160];
    std::snprintf(det, sizeof(det),
                  "hits=%zu (sb=%zu, pri=%zu), sample=[%u..%u) exp=[%u..%u), mismatches=%zu, conc_safe=%s",
                  hits, scrollback_hits, primary_hits, sample_start, sample_end,
                  kExpectedColStart, kExpectedColEnd, col_mismatches, concurrent_safe ? "true" : "false");
    res.detail = det;
    char extra[256];
    std::snprintf(extra, sizeof(extra),
                  "\"hits\":%zu,\"scrollback_hits\":%zu,\"primary_hits\":%zu,"
                  "\"expected_col_start\":%u,\"expected_col_end\":%u,"
                  "\"sample_col_start\":%u,\"sample_col_end\":%u,"
                  "\"col_mismatches\":%zu,\"concurrent_feed_safe\":%s",
                  hits, scrollback_hits, primary_hits, kExpectedColStart, kExpectedColEnd,
                  sample_start, sample_end, col_mismatches, concurrent_safe ? "true" : "false");
    res.extra_json = extra;
    return res;
}

BenchResult bench_burst_512k_render(kova_gpu_device_t* dev, kova_glyph_atlas_t* atlas) {
    kova_gpu_texture_handle_c_t tex{};
    require_setup(kova_gpu_texture_create(dev, 1300, 840, &tex), "create 512k burst texture");
    kova_vt_session_t* s_grid = kova_vt_session_create(160, 48);
    require_setup(s_grid != nullptr, "create 512k burst session");

    const kova_terminal_render_opts_c_t opts{8.0f, 17.0f, 13.0f, 6.0f, -1, -1, -1, -1};
    kova_terminal_render_stats_c_t rstats{};
    // Warmup font & scratch buffers so timing measures burst feed + 1 frame render.
    const char* warm = "warmup line 0123456789abcdef\r\n";
    (void)kova_vt_session_feed(s_grid, reinterpret_cast<const uint8_t*>(warm), std::strlen(warm));
    require_setup(kova_terminal_render_to_texture(dev, tex, atlas, s_grid, &opts, &rstats),
                  "warmup burst render");

    std::string burst(512 * 1024, 'x');
    for (size_t off = 79; off < burst.size(); off += 80) {
        burst[off - 1] = '\r';
        burst[off] = '\n';
    }
    constexpr int kBurstRuns = 5;
    std::vector<double> burst_samples;
    burst_samples.reserve(kBurstRuns);
    for (int r = 0; r < kBurstRuns; ++r) {
        const auto t0 = Clock::now();
        require_setup(kova_vt_session_feed(s_grid, reinterpret_cast<const uint8_t*>(burst.data()), burst.size()),
                      "feed 512 KiB burst");
        require_setup(kova_terminal_render_to_texture(dev, tex, atlas, s_grid, &opts, &rstats),
                      "render after 512 KiB burst");
        burst_samples.push_back(std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
    }
    std::sort(burst_samples.begin(), burst_samples.end());
    const double burst_ms = burst_samples[burst_samples.size() / 2];

    kova_vt_session_destroy(s_grid);
    (void)kova_gpu_texture_release(dev, tex);

    BenchResult res;
    res.id = "burst_512k_render";
    res.title = "512 KiB Coalesced Scrolling Burst + 1 Render";
    res.unit = "ms";
    res.gate_op = "<";
    res.value = burst_ms;
    res.gate = 3.0;
    res.gate_passed = (burst_ms < 3.0);
    res.gate_desc = "512 KiB scrolling burst + 1 render must complete in < 3.0 ms";
    char extra[192];
    std::snprintf(extra, sizeof(extra),
                  "\"runs\":%d,\"median_ms\":%.4f,\"min_ms\":%.4f,\"max_ms\":%.4f,\"burst_bytes\":%zu,\"glyph_draws\":%u",
                  kBurstRuns, burst_ms, burst_samples.front(), burst_samples.back(),
                  burst.size(), rstats.glyph_draws);
    res.extra_json = extra;
    return res;
}

BenchResult bench_resize_100k_reflow() {
    kova_vt_session_t* s = kova_vt_session_create(80, 24);
    require_setup(s != nullptr, "create 100k resize session");
    require_setup(kova_vt_session_set_scrollback_budget(s, 100000u, 64ull * 1024ull * 1024ull),
                  "set 100k resize budget");

    std::string batch;
    batch.reserve(65536);
    for (int i = 0; i < 100024; ++i) {
        char lbuf[160];
        int n = 0;
        if (i % 10 == 0) {
            // 120-column logical line that wraps across 2 rows on 80-col viewport
            n = std::snprintf(
                lbuf, sizeof(lbuf),
                "2026-12-11T12:00:00Z [WRAPPED] req=%06d long_payload_segment_alpha_beta_gamma_delta_epsilon_zeta_eta_theta_0123456\r\n",
                i);
        } else {
            n = std::snprintf(lbuf, sizeof(lbuf),
                              "2026-12-11T12:00:00Z [INFO] req=%06d short_unwrapped_ok\r\n", i);
        }
        batch.append(lbuf, static_cast<size_t>(n));
        if (batch.size() >= 60000) {
            (void)kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(batch.data()), batch.size());
            batch.clear();
        }
    }
    if (!batch.empty()) {
        (void)kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(batch.data()), batch.size());
    }

    const auto t_w0 = Clock::now();
    require_setup(kova_vt_session_resize(s, 100, 30), "resize 100k session 80x24 -> 100x30");
    const double widen_ms = std::chrono::duration<double, std::milli>(Clock::now() - t_w0).count();

    const auto t_n0 = Clock::now();
    require_setup(kova_vt_session_resize(s, 60, 30), "resize 100k session 100x30 -> 60x30");
    const double narrow_ms = std::chrono::duration<double, std::milli>(Clock::now() - t_n0).count();

    const double max_ms = std::max(widen_ms, narrow_ms);
    kova_vt_session_destroy(s);

    BenchResult res;
    res.id = "resize_100k_reflow";
    res.title = "100k-Line Resize Viewport Reflow Latency";
    res.unit = "ms";
    res.gate_op = "<";
    res.value = max_ms;
    res.gate = 2.0;
    res.gate_passed = (max_ms < 2.0);
    res.gate_desc = "100k-line viewport resize reflow must complete in < 2.0 ms";
    char det[96];
    std::snprintf(det, sizeof(det), "widen_80_to_100=%.3f ms, narrow_100_to_60=%.3f ms", widen_ms, narrow_ms);
    res.detail = det;
    char extra[128];
    std::snprintf(extra, sizeof(extra), "\"widen_ms\":%.3f,\"narrow_ms\":%.3f", widen_ms, narrow_ms);
    res.extra_json = extra;
    return res;
}

double percentile_ms(const std::vector<double>& sorted_samples, double pct) {
    if (sorted_samples.empty()) {
        return 0.0;
    }
    const double idx_f = (pct / 100.0) * static_cast<double>(sorted_samples.size() - 1);
    const size_t idx = static_cast<size_t>(idx_f + 0.999999);
    return sorted_samples[std::min(idx, sorted_samples.size() - 1)];
}

BenchResult bench_input_to_present(kova_gpu_device_t* dev, kova_glyph_atlas_t* atlas) {
    kova_gpu_texture_handle_c_t tex{};
    require_setup(kova_gpu_texture_create(dev, 1300, 840, &tex), "create input_to_present texture");
    kova_vt_session_t* s = kova_vt_session_create(160, 48);
    require_setup(s != nullptr, "create input_to_present session");
    kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();
    require_setup(r2 != nullptr, "create input_to_present renderer_v2");

    std::string init_payload;
    init_payload.reserve(48 * 140);
    for (uint32_t r = 0; r < 47; ++r) {
        char buf[192];
        const int n = std::snprintf(
            buf, sizeof(buf),
            "\x1b[32mkova@workstation\x1b[0m:\x1b[34m~/terminal\x1b[0m$ log_row=%02u ready=true\r\n", r);
        init_payload.append(buf, static_cast<size_t>(n));
    }
    init_payload.append("$ ");
    require_setup(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(init_payload.data()), init_payload.size()),
                  "feed input_to_present initial screen");

    const kova_terminal_render_opts_c_t opts{8.0f, 17.0f, 13.0f, 6.0f, -1, -1, -1, -1};
    kova_terminal_render_v2_stats_c_t st{};
    uint64_t fence = 1;
    uint64_t now_ms = 1000;
    require_setup(kova_terminal_renderer_v2_render_incremental(
                      r2, dev, tex, atlas, s, &opts, now_ms, 100, fence - 1, fence, &st),
                  "initial input_to_present render");
    ++fence;
    now_ms += 16;

    // Warmup 10 interactive keystroke -> feed -> single-row incremental render cycles
    uint8_t enc_buf[32]{};
    for (int w = 0; w < 10; ++w) {
        const uint32_t key_cp = static_cast<uint32_t>('a' + (w % 26));
        const size_t n = kova_vt_session_encode_key(s, key_cp, 0, enc_buf, sizeof(enc_buf));
        const uint8_t ch = static_cast<uint8_t>(key_cp);
        const uint8_t* feed_ptr = (n > 0) ? enc_buf : &ch;
        const size_t feed_len = (n > 0) ? n : 1u;
        (void)kova_vt_session_feed(s, feed_ptr, feed_len);
        (void)kova_terminal_renderer_v2_render_incremental(
            r2, dev, tex, atlas, s, &opts, now_ms, 100, fence - 1, fence, &st);
        ++fence;
        now_ms += 16;
    }

    constexpr int kSamples = 200;
    std::vector<double> samples;
    samples.reserve(kSamples);
    double sum_ms = 0.0;
    uint32_t max_dirty_rows = 0;

    for (int i = 0; i < kSamples; ++i) {
        if ((i % 100) == 0) {
            const char* reset_prompt = "\x1b[48;1H$ \x1b[K";
            (void)kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(reset_prompt), std::strlen(reset_prompt));
            (void)kova_terminal_renderer_v2_render_incremental(
                r2, dev, tex, atlas, s, &opts, now_ms, 100, fence - 1, fence, &st);
            ++fence;
            now_ms += 16;
        }
        const uint32_t key_cp = static_cast<uint32_t>('a' + (i % 26));
        const auto t0 = Clock::now();
        const size_t n = kova_vt_session_encode_key(s, key_cp, 0, enc_buf, sizeof(enc_buf));
        const uint8_t ch = static_cast<uint8_t>(key_cp);
        const uint8_t* feed_ptr = (n > 0) ? enc_buf : &ch;
        const size_t feed_len = (n > 0) ? n : 1u;
        (void)kova_vt_session_feed(s, feed_ptr, feed_len);
        require_setup(kova_terminal_renderer_v2_render_incremental(
                          r2, dev, tex, atlas, s, &opts, now_ms, 100, fence - 1, fence, &st),
                      "input_to_present render");
        const double elapsed_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        samples.push_back(elapsed_ms);
        sum_ms += elapsed_ms;
        max_dirty_rows = std::max(max_dirty_rows, st.dirty_rows_painted);
        ++fence;
        now_ms += 16;
    }

    std::sort(samples.begin(), samples.end());
    const double p50_ms = percentile_ms(samples, 50.0);
    const double p95_ms = percentile_ms(samples, 95.0);
    const double p99_ms = percentile_ms(samples, 99.0);
    const double mean_ms = sum_ms / static_cast<double>(samples.size());
    const double max_ms = samples.back();

    kova_terminal_renderer_v2_destroy(r2);
    kova_vt_session_destroy(s);
    (void)kova_gpu_texture_release(dev, tex);

    BenchResult res;
    res.id = "input_to_present";
    res.title = "Input-to-Present Latency (Encode->Feed->Render P99)";
    res.gate_group = "core";
    res.unit = "ms";
    res.gate_op = "<";
    res.value = p99_ms;
    res.gate = 2.0;
    res.gate_passed = (p99_ms < 2.0 && max_dirty_rows <= 1u);
    res.gate_desc = "Input-to-Present P99 latency must be < 2.0 ms with <= 1 dirty row painted";
    char det[128];
    std::snprintf(det, sizeof(det), "p50=%.3f ms, p95=%.3f ms, p99=%.3f ms, max=%.3f ms",
                  p50_ms, p95_ms, p99_ms, max_ms);
    res.detail = det;
    char extra[224];
    std::snprintf(extra, sizeof(extra),
                  "\"samples\":%d,\"p50_ms\":%.4f,\"p95_ms\":%.4f,\"p99_ms\":%.4f,"
                  "\"mean_ms\":%.4f,\"max_ms\":%.4f,\"max_dirty_rows\":%u",
                  kSamples, p50_ms, p95_ms, p99_ms, mean_ms, max_ms, max_dirty_rows);
    res.extra_json = extra;
    return res;
}

void bench_render_4k_2x(kova_gpu_device_t* dev,
                        kova_glyph_atlas_t* atlas,
                        bool want_inc,
                        bool want_scroll,
                        std::vector<BenchResult>& out) {
    constexpr uint32_t kCols = 240;
    constexpr uint32_t kRows = 80;
    constexpr uint32_t kTexW = 3864; // 240 * 16 + 24 (4K 2x HiDPI)
    constexpr uint32_t kTexH = 2744; // 80 * 34 + 24

    kova_gpu_texture_handle_c_t tex{};
    require_setup(kova_gpu_texture_create(dev, kTexW, kTexH, &tex), "create 4K 2x texture (3864x2744)");
    kova_vt_session_t* s = kova_vt_session_create(kCols, kRows);
    require_setup(s != nullptr, "create 240x80 vt session");
    kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();
    require_setup(r2 != nullptr, "create renderer_v2");

    std::string init_payload;
    init_payload.reserve(kRows * 260);
    for (uint32_t r = 0; r < kRows; ++r) {
        char buf[320];
        const int n = std::snprintf(
            buf, sizeof(buf),
            "\x1b[38;2;88;166;255m[4K-2X row=%02u]\x1b[0m \x1b[48;2;22;27;34m\x1b[38;2;126;231;135m OK \x1b[0m "
            "kova::terminal::hidpi_4k_renderer cols=240 rows=80 scale=2.0x "
            "padding_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789\r\n",
            r);
        init_payload.append(buf, static_cast<size_t>(n));
    }
    require_setup(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(init_payload.data()), init_payload.size()),
                  "feed 240x80 initial screen");

    const kova_terminal_render_opts_c_t opts{16.0f, 34.0f, 26.0f, 12.0f, -1, -1, -1, -1};
    kova_terminal_render_v2_stats_c_t st{};
    uint64_t fence = 1;
    uint64_t now_ms = 1000;
    for (int w = 0; w < 2; ++w) {
        require_setup(kova_terminal_renderer_v2_render_incremental(
                          r2, dev, tex, atlas, s, &opts, now_ms, 100, fence - 1, fence, &st),
                      "warmup 4K 2x render");
        ++fence;
        now_ms += 16;
    }

    if (want_inc) {
        constexpr int kFrames = 20;
        double total_ms = 0.0;
        uint32_t last_dirty_rows = 0;
        uint32_t last_glyph_draws = 0;
        for (int f = 0; f < kFrames; ++f) {
            char upd[256];
            const int n = std::snprintf(
                upd, sizeof(upd),
                "\x1b[40;1H\x1b[38;2;255;210;102m[INC frame=%03d]\x1b[0m interactive_typing_4k_2x_hidpi_row_update_0123456789\x1b[K",
                f);
            (void)kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(upd), static_cast<size_t>(n));
            const auto t0 = Clock::now();
            require_setup(kova_terminal_renderer_v2_render_incremental(
                              r2, dev, tex, atlas, s, &opts, now_ms, 100, fence - 1, fence, &st),
                          "4K 2x incremental render");
            total_ms += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            last_dirty_rows = st.dirty_rows_painted;
            last_glyph_draws = st.glyph_draws;
            ++fence;
            now_ms += 16;
        }
        const double inc_ms = total_ms / kFrames;

        BenchResult res;
        res.id = "render_4k_2x_incremental";
        res.title = "4K 2x (240x80 @ 2x) Incremental 1-Row Render";
        res.unit = "ms/frame";
        res.gate_op = "<=";
        res.value = inc_ms;
        res.gate = 0.35;
        res.gate_passed = (inc_ms <= 0.35);
        res.gate_desc = "4K 2x (240x80 @ 2x) 1-row incremental render must be <= 0.35 ms/frame";
        char det[96];
        std::snprintf(det, sizeof(det), "dirty_rows=%u, glyphs=%u, tex=%ux%u",
                      last_dirty_rows, last_glyph_draws, kTexW, kTexH);
        res.detail = det;
        char extra[160];
        std::snprintf(extra, sizeof(extra),
                      "\"frames\":%d,\"tex_w\":%u,\"tex_h\":%u,\"dirty_rows_painted\":%u,\"glyph_draws\":%u",
                      kFrames, kTexW, kTexH, last_dirty_rows, last_glyph_draws);
        res.extra_json = extra;
        out.push_back(std::move(res));
    }

    if (want_scroll) {
        constexpr int kFrames = 20;
        double total_ms = 0.0;
        uint32_t last_dirty_rows = 0;
        uint32_t last_glyph_draws = 0;
        for (int f = 0; f < kFrames; ++f) {
            char upd[320];
            const int n = std::snprintf(
                upd, sizeof(upd),
                "\x1b[80;1H\r\n\x1b[38;2;88;166;255m[SCROLL frame=%03d]\x1b[0m "
                "kova::terminal::4k_2x_scroll_blit_line_0123456789abcdef_0123456789abcdef_0123456789abcdef",
                f);
            (void)kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(upd), static_cast<size_t>(n));
            const auto t0 = Clock::now();
            require_setup(kova_terminal_renderer_v2_render_incremental(
                              r2, dev, tex, atlas, s, &opts, now_ms, 100, fence - 1, fence, &st),
                          "4K 2x scroll render");
            total_ms += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            last_dirty_rows = st.dirty_rows_painted;
            last_glyph_draws = st.glyph_draws;
            ++fence;
            now_ms += 16;
        }
        const double scroll_ms = total_ms / kFrames;

        BenchResult res;
        res.id = "render_4k_2x_scroll";
        res.title = "4K 2x (240x80 @ 2x) 1-Row Scroll Render";
        res.gate_group = "kov-1470";
        res.unit = "ms/frame";
        res.gate_op = "<=";
        res.value = scroll_ms;
        res.gate = 0.35;
        res.gate_passed = (scroll_ms <= 0.35);
        res.gate_desc = "4K 2x (240x80 @ 2x) 1-row scroll render must be <= 0.35 ms/frame (requires kova-ui KOV-1470)";
        char det[112];
        std::snprintf(det, sizeof(det), "dirty_rows=%u, glyphs=%u, tex=%ux%u, dep=kova-ui:KOV-1470",
                      last_dirty_rows, last_glyph_draws, kTexW, kTexH);
        res.detail = det;
        char extra[224];
        std::snprintf(extra, sizeof(extra),
                      "\"frames\":%d,\"tex_w\":%u,\"tex_h\":%u,\"dirty_rows_painted\":%u,"
                      "\"glyph_draws\":%u,\"dependency\":\"kova-ui KOV-1470\"",
                      kFrames, kTexW, kTexH, last_dirty_rows, last_glyph_draws);
        res.extra_json = extra;
        out.push_back(std::move(res));
    }

    kova_terminal_renderer_v2_destroy(r2);
    kova_vt_session_destroy(s);
    (void)kova_gpu_texture_release(dev, tex);
}

void print_text_report(const CliOptions& cli, const std::vector<BenchResult>& results) {
    std::printf("=== Kova Terminal Warp-Grade Benchmark Report (KOV-1469 / TERMINA-21) ===\n");
    std::printf("  Platform: %s | Suite: %s | Gates: %s\n",
                platform_name(), cli.suite.c_str(), cli.enforce_gates ? "enforced" : "report-only");
    for (size_t i = 0; i < results.size(); ++i) {
        const auto& r = results[i];
        const bool enforced = is_gate_enforced_for_case(cli, r);
        const char* status = r.gate_passed ? "PASS" : (enforced || !cli.enforce_gates ? "FAIL" : "DEFERRED");
        if (r.detail.empty()) {
            std::printf("  %2zu. %-56s : %9.3f %-8s (gate %s %.3f) [%s]\n",
                        i + 1, r.title.c_str(), r.value, r.unit.c_str(),
                        r.gate_op.c_str(), r.gate, status);
        } else {
            std::printf("  %2zu. %-56s : %9.3f %-8s (gate %s %.3f, %s) [%s]\n",
                        i + 1, r.title.c_str(), r.value, r.unit.c_str(),
                        r.gate_op.c_str(), r.gate, r.detail.c_str(), status);
        }
    }
}

void print_json_report(const CliOptions& cli,
                       const std::vector<BenchResult>& results,
                       int enforced_failed,
                       int deferred_failed) {
    std::printf("{\n");
    std::printf("  \"schema\": \"kova.terminal.warp_bench.v2\",\n");
    std::printf("  \"platform\": \"%s\",\n", platform_name());
    std::printf("  \"suite\": \"%s\",\n", json_escape(cli.suite).c_str());
    std::printf("  \"enforce_gates\": %s,\n", cli.enforce_gates ? "true" : "false");
    std::printf("  \"filters\": [");
    for (size_t i = 0; i < cli.filters.size(); ++i) {
        if (i > 0) std::printf(", ");
        std::printf("\"%s\"", json_escape(cli.filters[i]).c_str());
    }
    std::printf("],\n");
    std::printf("  \"cases\": [\n");
    for (size_t i = 0; i < results.size(); ++i) {
        const auto& r = results[i];
        const bool enforced = is_gate_enforced_for_case(cli, r);
        std::printf("    {\"id\": \"%s\", \"title\": \"%s\", \"gate_group\": \"%s\", \"gate_enforced\": %s, "
                    "\"value\": %.4f, \"unit\": \"%s\", \"gate_op\": \"%s\", \"gate\": %.4f, \"passed\": %s",
                    json_escape(r.id).c_str(), json_escape(r.title).c_str(),
                    json_escape(r.gate_group).c_str(), enforced ? "true" : "false",
                    r.value, json_escape(r.unit).c_str(), json_escape(r.gate_op).c_str(), r.gate,
                    r.gate_passed ? "true" : "false");
        if (!r.detail.empty()) {
            std::printf(", \"detail\": \"%s\"", json_escape(r.detail).c_str());
        }
        if (!r.extra_json.empty()) {
            std::printf(", %s", r.extra_json.c_str());
        }
        std::printf("}%s\n", (i + 1 < results.size()) ? "," : "");
    }
    std::printf("  ],\n");
    const size_t total = results.size();
    const size_t passed = total - static_cast<size_t>(enforced_failed + deferred_failed);
    std::printf("  \"summary\": {\"total\": %zu, \"passed\": %zu, \"failed\": %d, \"deferred\": %d, "
                "\"enforced_gates_passed\": %s, \"all_gates_passed\": %s}\n",
                total, passed, enforced_failed, deferred_failed,
                (enforced_failed == 0) ? "true" : "false",
                (enforced_failed == 0 && deferred_failed == 0) ? "true" : "false");
    std::printf("}\n");
}

} // namespace

int main(int argc, char** argv) {
    const CliOptions cli = parse_cli(argc, argv);

    if (cli.list_only) {
        for (const auto& s : kAllSpecs) {
            std::printf("%-26s [%-8s] %s\n", s.id, s.gate_group, s.title);
        }
        return 0;
    }

    const bool run_render_160x48 = matches_filter(cli, "render_160x48");
    const bool run_vt_alt = matches_filter(cli, "vt_alt_screen");
    const bool run_vt_primary = matches_filter(cli, "vt_primary_scroll");
    const bool run_vt_tc_cjk = matches_filter(cli, "vt_truecolor_cjk");
    const bool run_sb_mem = matches_filter(cli, "scrollback_100k_mem");
    const bool run_search_utf8 = matches_filter(cli, "search_100k_utf8");
    const bool run_search_cjk = matches_filter(cli, "search_100k_cjk_cols");
    const bool run_burst = matches_filter(cli, "burst_512k_render");
    const bool run_resize = matches_filter(cli, "resize_100k_reflow");
    const bool run_input_present = matches_filter(cli, "input_to_present");
    const bool run_4k_inc = matches_filter(cli, "render_4k_2x_incremental");
    const bool run_4k_scroll = matches_filter(cli, "render_4k_2x_scroll");

    const bool any_selected = run_render_160x48 || run_vt_alt || run_vt_primary || run_vt_tc_cjk ||
                              run_sb_mem || run_search_utf8 || run_search_cjk || run_burst ||
                              run_resize || run_input_present || run_4k_inc || run_4k_scroll;
    if (!any_selected) {
        std::fprintf(stderr, "No benchmarks matched --suite/--filter. Use --list to see available cases.\n");
        return 2;
    }

    const bool need_gpu = run_render_160x48 || run_burst || run_input_present || run_4k_inc || run_4k_scroll;
    kova_ui_host_t* host = nullptr;
    kova_gpu_device_t* dev = nullptr;
    kova_glyph_atlas_t* atlas = nullptr;
    if (need_gpu) {
        host = kova_ui_host_create(1400.0f, 900.0f);
        dev = kova_gpu_device_create_for_host(host);
        atlas = kova_glyph_atlas_create(1024, 1024);
        require_setup(host != nullptr && dev != nullptr && atlas != nullptr, "init GPU host/device/atlas");
    }

    std::vector<BenchResult> results;
    results.reserve(12);

    if (run_render_160x48) {
        results.push_back(bench_render_160x48(dev, atlas));
    }
    if (run_vt_alt) {
        results.push_back(bench_vt_alt_screen());
    }
    if (run_vt_primary) {
        results.push_back(bench_vt_primary_scroll());
    }
    if (run_vt_tc_cjk) {
        results.push_back(bench_vt_truecolor_cjk());
    }
    if (run_sb_mem || run_search_utf8) {
        bench_scrollback_and_utf8_search(run_sb_mem, run_search_utf8, results);
    }
    if (run_search_cjk) {
        results.push_back(bench_search_100k_cjk_cols());
    }
    if (run_burst) {
        results.push_back(bench_burst_512k_render(dev, atlas));
    }
    if (run_resize) {
        results.push_back(bench_resize_100k_reflow());
    }
    if (run_input_present) {
        results.push_back(bench_input_to_present(dev, atlas));
    }
    if (run_4k_inc || run_4k_scroll) {
        bench_render_4k_2x(dev, atlas, run_4k_inc, run_4k_scroll, results);
    }

    int enforced_failed = 0;
    int deferred_failed = 0;
    for (const auto& r : results) {
        if (is_gate_enforced_for_case(cli, r)) {
            require_gate(r.gate_passed, r.gate_desc.c_str(), !cli.json_output, enforced_failed);
        } else if (!r.gate_passed) {
            ++deferred_failed;
        }
    }

    if (cli.json_output) {
        print_json_report(cli, results, enforced_failed, deferred_failed);
    } else {
        print_text_report(cli, results);
    }

    if (need_gpu) {
        kova_glyph_atlas_destroy(atlas);
        kova_gpu_device_destroy(dev);
        kova_ui_host_destroy(host);
    }

    if (cli.enforce_gates && enforced_failed > 0) {
        if (cli.json_output) {
            std::fprintf(stderr, "[GATE FAIL] %d enforced benchmark gate(s) failed\n", enforced_failed);
        }
        return 1;
    }
    return 0;
}
