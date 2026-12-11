#include "kova/ffi/kova_terminal_abi.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

void require_gate(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "[GATE FAIL] %s\n", msg);
        std::exit(1);
    }
}

} // namespace

int main() {
    using Clock = std::chrono::steady_clock;

    // 1. KPI #1: 160x48 Full-Screen Frame Batch Render (< 2.0 ms/frame gate)
    kova_ui_host_t* host = kova_ui_host_create(1400.0f, 900.0f);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(1024, 1024);
    kova_gpu_texture_handle_c_t tex{};
    require_gate(kova_gpu_texture_create(dev, 1300, 840, &tex), "create 160x48 texture");

    kova_vt_session_t* s_grid = kova_vt_session_create(160, 48);
    std::string screen_payload;
    for (uint32_t r = 0; r < 48; ++r) {
        char buf[256];
        int n = std::snprintf(
            buf, sizeof(buf),
            "\x1b[1;32m[2026-12-10 15:30:%02u]\x1b[0m \x1b[44;97m INFO \x1b[0m "
            "kova::terminal::batch_renderer row=%02u throughput_ok=true latency_sub_ms=1 cols=160_fill_padding_xyz_0123456789\r\n",
            r % 60, r);
        screen_payload.append(buf, static_cast<size_t>(n));
    }
    require_gate(kova_vt_session_feed(
                     s_grid, reinterpret_cast<const uint8_t*>(screen_payload.data()), screen_payload.size()),
                 "feed 160x48 screen");

    kova_terminal_render_opts_c_t opts{8.0f, 17.0f, 13.0f, 6.0f, 0, 2, 40, 2};
    kova_terminal_render_stats_c_t rstats{};
    // Warmup 2 frames (populates font cache)
    for (int w = 0; w < 2; ++w) {
        require_gate(kova_terminal_render_to_texture(dev, tex, atlas, s_grid, &opts, &rstats), "warmup render");
    }
    constexpr int kRenderFrames = 40;
    const auto t_r0 = Clock::now();
    for (int f = 0; f < kRenderFrames; ++f) {
        (void)kova_terminal_render_to_texture(dev, tex, atlas, s_grid, &opts, &rstats);
    }
    const double render_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - t_r0).count() / kRenderFrames;

    // 2. KPI #2: Pure VT Stream Parsing Throughput (>= 350 MB/s gate)
    kova_vt_session_t* s_vt = kova_vt_session_create(120, 40);
    // Use alt screen so we measure pure VT + SGR + cursor parsing without scrollback allocation noise
    const char* alt_on = "\x1b[?1049h";
    (void)kova_vt_session_feed(s_vt, reinterpret_cast<const uint8_t*>(alt_on), std::strlen(alt_on));

    std::string chunk;
    chunk.reserve(65536);
    const std::string line_sample =
        "\x1b[1;1H\x1b[32mbuild/release/kova_terminal\x1b[0m compiling pure-kova fast ASCII span path 0123456789ABCDEF "
        "x86_64-unknown-linux-gnu [OK]\r\n"
        "warning_count=0 errors=0 elapsed=0.42ms simd_span_coalesced=true arena_slab=64KiB______________________\r\n";
    while (chunk.size() + line_sample.size() <= 65536) {
        chunk.append(line_sample);
    }
    constexpr int kVtChunks = 512; // ~32 MiB stream
    const size_t total_vt_bytes = chunk.size() * kVtChunks;
    const auto t_v0 = Clock::now();
    for (int i = 0; i < kVtChunks; ++i) {
        (void)kova_vt_session_feed(s_vt, reinterpret_cast<const uint8_t*>(chunk.data()), chunk.size());
    }
    const double vt_sec = std::chrono::duration<double>(Clock::now() - t_v0).count();
    const double vt_mb_s = (static_cast<double>(total_vt_bytes) / (1024.0 * 1024.0)) / vt_sec;

    // 3. KPI #3 & #4: 100,000-line Scrollback Memory (<= 25 MiB) & Full-History Search (< 15 ms)
    kova_vt_session_t* s_sb = kova_vt_session_create(80, 24);
    require_gate(kova_vt_session_set_scrollback_budget(s_sb, 100000u, 64ull * 1024ull * 1024ull),
                 "set 100k scrollback budget");
    std::string sb_batch;
    sb_batch.reserve(1024 * 64);
    for (int i = 0; i < 100024; ++i) {
        char lbuf[128];
        int n = (i % 2500 == 1234)
                    ? std::snprintf(lbuf, sizeof(lbuf),
                                    "2026-12-10T15:00:00Z [WARN] req=%06d WARP_NEEDLE_你好 trace_ok\r\n", i)
                    : std::snprintf(lbuf, sizeof(lbuf),
                                    "2026-12-10T15:00:00Z [INFO] req=%06d worker=04 status=200 ok\r\n", i);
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

    kova_scrollback_stats_c_t sb_stats{};
    require_gate(kova_vt_session_scrollback_stats(s_sb, &sb_stats), "query 100k scrollback stats");
    const double sb_mib = static_cast<double>(sb_stats.active_bytes) / (1024.0 * 1024.0);

    const char* needle = "WARP_NEEDLE_你好";
    const auto t_s0 = Clock::now();
    kova_vt_search_t* q = kova_vt_search_create(s_sb, needle, std::strlen(needle));
    require_gate(q != nullptr, "create 100k search");
    while (kova_vt_search_tick(q, 25000u) == KOVA_SEARCH_RUNNING) {}
    const double search_ms = std::chrono::duration<double, std::milli>(Clock::now() - t_s0).count();
    const size_t hits = kova_vt_search_match_count(q);
    kova_vt_search_destroy(q);

    // 4. KPI #5: 512 KiB VSync Coalesced Burst + Single-Frame Render
    std::string burst(512 * 1024, 'x');
    for (size_t off = 79; off < burst.size(); off += 80) {
        burst[off - 1] = '\r';
        burst[off] = '\n';
    }
    const auto t_b0 = Clock::now();
    (void)kova_vt_session_feed(s_grid, reinterpret_cast<const uint8_t*>(burst.data()), burst.size());
    (void)kova_terminal_render_to_texture(dev, tex, atlas, s_grid, &opts, &rstats);
    const double burst_coalesced_ms = std::chrono::duration<double, std::milli>(Clock::now() - t_b0).count();

    std::printf("=== Kova Terminal Warp-Grade Benchmark Report (KOV-1455) ===\n");
    std::printf("  1. 160x48 Full-Screen Frame Batch Render : %.3f ms/frame  (gate < 2.000 ms)\n", render_ms);
    std::printf("  2. Pure-Kova VT Stream Parse Throughput  : %.1f MB/s      (gate >= 350.0 MB/s)\n", vt_mb_s);
    std::printf("  3. 100k-Line Compact Arena Scrollback    : %.2f MiB       (gate <= 25.00 MiB, lines=%u)\n",
                sb_mib, sb_stats.active_lines);
    std::printf("  4. 100k-Line Zero-Alloc UTF-8 Search     : %.3f ms        (gate < 15.000 ms, hits=%zu)\n",
                search_ms, hits);
    std::printf("  5. 512 KiB Coalesced Burst + 1 Render    : %.3f ms\n", burst_coalesced_ms);

    require_gate(render_ms < 2.0, "160x48 render latency must be < 2.0 ms/frame");
    require_gate(vt_mb_s >= 350.0, "VT stream throughput must be >= 350 MB/s");
    require_gate(sb_stats.active_lines == 100000u && sb_mib <= 25.0,
                 "100k scrollback must hold 100,000 lines in <= 25 MiB");
    require_gate(hits == 40u && search_ms < 15.0, "100k UTF-8 search must complete in < 15 ms");

    kova_vt_session_destroy(s_sb);
    kova_vt_session_destroy(s_vt);
    kova_vt_session_destroy(s_grid);
    (void)kova_gpu_texture_release(dev, tex);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
    return 0;
}
