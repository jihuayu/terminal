// TERMINA-24: Embeddable TerminalView SDK, Shared GPU/Atlas Multi-Instance + Mirror,
// 100-Cycle Open/Feed/Render/Destroy Zero-Leak Stress, and Terminfo/Packaging Validator.

#include "kova/ffi/kova_terminal_abi.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    include <windows.h>
#    include <psapi.h>
#elif defined(__linux__)
#    include <unistd.h>
#endif

namespace {

int g_checks = 0;

void fail_check(const char* expr, const char* msg, int line) {
    std::fprintf(stderr, "[FAIL] test_terminal_sdk.cpp:%d: (%s) -- %s\n", line, expr, msg);
    std::exit(1);
}

#define CHECK(expr, msg)                                  \
    do {                                                  \
        ++g_checks;                                       \
        if (!(expr)) {                                    \
            fail_check(#expr, (msg), __LINE__);           \
        }                                                 \
    } while (0)

void feed_str(kova_vt_session_t* s, std::string_view text) {
    CHECK(kova_vt_session_feed(s, reinterpret_cast<const uint8_t*>(text.data()), text.size()),
          "kova_vt_session_feed");
}

std::string read_text_file(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    CHECK(ifs.good(), "open text asset");
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::vector<uint8_t> read_binary_file(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    CHECK(ifs.good(), "open binary asset");
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(ifs),
                                std::istreambuf_iterator<char>());
}

bool contains_all(std::string_view text, std::initializer_list<const char*> needles) {
    for (const char* n : needles) {
        if (text.find(n) == std::string_view::npos) {
            std::fprintf(stderr, "Missing expected token: %s\n", n);
            return false;
        }
    }
    return true;
}

uint64_t query_process_handle_count() {
#if defined(_WIN32)
    DWORD count = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &count)) {
        return static_cast<uint64_t>(count);
    }
    return 0;
#elif defined(__linux__)
    uint64_t count = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd", ec)) {
        (void)entry;
        ++count;
    }
    return count;
#else
    return 0;
#endif
}

uint64_t query_process_rss_bytes() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<uint64_t>(pmc.WorkingSetSize);
    }
    return 0;
#elif defined(__linux__)
    std::ifstream ifs("/proc/self/statm");
    uint64_t size_pages = 0;
    uint64_t resident_pages = 0;
    if (ifs >> size_pages >> resident_pages) {
        const long page_size = sysconf(_SC_PAGESIZE);
        if (page_size > 0) {
            return resident_pages * static_cast<uint64_t>(page_size);
        }
    }
    return 0;
#else
    return 0;
#endif
}

uint32_t count_non_bg_pixels(const std::vector<uint8_t>& rgba) {
    if (rgba.size() < 4) return 0;
    const uint8_t bg_r = rgba[0];
    const uint8_t bg_g = rgba[1];
    const uint8_t bg_b = rgba[2];
    uint32_t diff = 0;
    for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
        if (rgba[i] != bg_r || rgba[i + 1] != bg_g || rgba[i + 2] != bg_b) {
            ++diff;
        }
    }
    return diff;
}

void test_multi_instance_and_mirror_shared_gpu() {
    constexpr uint32_t kWidth = 480;
    constexpr uint32_t kHeight = 200;
    constexpr size_t kRgbaBytes = static_cast<size_t>(kWidth) * kHeight * 4;

    kova_ui_host_t* host = kova_ui_host_create(640.0f, 360.0f);
    CHECK(host != nullptr, "create UI host");
    kova_gpu_device_t* gpu = kova_gpu_device_create_for_host(host);
    CHECK(gpu != nullptr, "create shared GPU device");
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(1024, 1024);
    CHECK(atlas != nullptr, "create shared glyph atlas");

    // 2 independent sessions + 1 mirrored view sharing one GPU device & glyph atlas
    kova_vt_session_t* s1 = kova_vt_session_create(56, 10);
    kova_vt_session_t* s2 = kova_vt_session_create(56, 10);
    CHECK(s1 != nullptr && s2 != nullptr, "create 2 independent VT sessions");

    kova_terminal_renderer_v2_t* r1 = kova_terminal_renderer_v2_create();
    kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();
    kova_terminal_renderer_v2_t* r1_mirror = kova_terminal_renderer_v2_create();
    CHECK(r1 != nullptr && r2 != nullptr && r1_mirror != nullptr,
          "create 2 independent + 1 mirrored renderers");

    kova_gpu_texture_handle_c_t tex1{};
    kova_gpu_texture_handle_c_t tex2{};
    kova_gpu_texture_handle_c_t tex_mirror{};
    CHECK(kova_gpu_texture_create(gpu, kWidth, kHeight, &tex1), "create tex1");
    CHECK(kova_gpu_texture_create(gpu, kWidth, kHeight, &tex2), "create tex2");
    CHECK(kova_gpu_texture_create(gpu, kWidth, kHeight, &tex_mirror), "create tex_mirror");

    feed_str(s1, "\x1b[38;2;56;189;248mPRIMARY-SESSION-ALPHA\x1b[0m\r\nready> ");
    feed_str(s2, "\x1b[38;2;248;113;113mSECOND-SESSION-BETA-9999\x1b[0m\r\nbuild ok");

    kova_terminal_render_opts_c_t opts{};
    opts.cell_width_px = 8.0f;
    opts.cell_height_px = 17.0f;
    opts.font_size_px = 14.0f;
    opts.padding_px = 6.0f;
    opts.sel_start_col = -1;
    opts.sel_start_row = -1;
    opts.sel_end_col = -1;
    opts.sel_end_row = -1;

    kova_terminal_render_v2_stats_c_t st1{};
    kova_terminal_render_v2_stats_c_t st2{};
    kova_terminal_render_v2_stats_c_t stm{};
    CHECK(kova_terminal_renderer_v2_render_incremental(
              r1, gpu, tex1, atlas, s1, &opts, 100, 50, 0, 1, &st1),
          "render instance 1");
    CHECK(kova_terminal_renderer_v2_render_incremental(
              r2, gpu, tex2, atlas, s2, &opts, 100, 50, 1, 2, &st2),
          "render instance 2");
    CHECK(kova_terminal_renderer_v2_render_incremental(
              r1_mirror, gpu, tex_mirror, atlas, s1, &opts, 100, 50, 2, 3, &stm),
          "render mirror of instance 1");

    CHECK(!st1.skipped_idle && !st2.skipped_idle && !stm.skipped_idle,
          "all 3 visible surfaces rendered");

    std::vector<uint8_t> rgba1(kRgbaBytes, 0);
    std::vector<uint8_t> rgba2(kRgbaBytes, 0);
    std::vector<uint8_t> rgba_m(kRgbaBytes, 0);
    CHECK(kova_gpu_texture_readback_rgba(gpu, tex1, rgba1.data(), rgba1.size()), "readback tex1");
    CHECK(kova_gpu_texture_readback_rgba(gpu, tex2, rgba2.data(), rgba2.size()), "readback tex2");
    CHECK(kova_gpu_texture_readback_rgba(gpu, tex_mirror, rgba_m.data(), rgba_m.size()),
          "readback tex_mirror");

    CHECK(count_non_bg_pixels(rgba1) > 100, "instance 1 rendered non-blank pixels");
    CHECK(count_non_bg_pixels(rgba2) > 100, "instance 2 rendered non-blank pixels");
    CHECK(std::memcmp(rgba1.data(), rgba_m.data(), kRgbaBytes) == 0,
          "mirrored view matches primary instance pixels byte-for-byte");
    CHECK(std::memcmp(rgba1.data(), rgba2.data(), kRgbaBytes) != 0,
          "independent sessions render distinct output");

    CHECK(kova_gpu_texture_release(gpu, tex_mirror), "release tex_mirror");
    CHECK(kova_gpu_texture_release(gpu, tex2), "release tex2");
    CHECK(kova_gpu_texture_release(gpu, tex1), "release tex1");
    kova_terminal_renderer_v2_destroy(r1_mirror);
    kova_terminal_renderer_v2_destroy(r2);
    kova_terminal_renderer_v2_destroy(r1);
    kova_vt_session_destroy(s2);
    kova_vt_session_destroy(s1);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(gpu);
    kova_ui_host_destroy(host);
}

void test_100_cycle_zero_leak_stress() {
    constexpr uint32_t kWidth = 320;
    constexpr uint32_t kHeight = 160;
    constexpr size_t kRgbaBytes = static_cast<size_t>(kWidth) * kHeight * 4;
    std::vector<uint8_t> rgba(kRgbaBytes, 0);

    kova_ui_host_t* host = kova_ui_host_create(320.0f, 160.0f);
    CHECK(host != nullptr, "create UI host for leak stress");
    kova_gpu_device_t* gpu = kova_gpu_device_create_for_host(host);
    CHECK(gpu != nullptr, "create shared GPU device for leak stress");
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(1024, 1024);
    CHECK(atlas != nullptr, "create shared glyph atlas for leak stress");

    kova_terminal_render_opts_c_t opts{};
    opts.cell_width_px = 8.0f;
    opts.cell_height_px = 17.0f;
    opts.font_size_px = 14.0f;
    opts.padding_px = 4.0f;
    opts.sel_start_col = -1;
    opts.sel_start_row = -1;
    opts.sel_end_col = -1;
    opts.sel_end_row = -1;

    uint64_t fence = 0;
    auto run_one_cycle = [&](int iter) {
        kova_vt_session_t* s = kova_vt_session_create(40, 8);
        CHECK(s != nullptr, "cycle session create");
        kova_terminal_renderer_v2_t* r = kova_terminal_renderer_v2_create();
        CHECK(r != nullptr, "cycle renderer create");
        kova_gpu_texture_handle_c_t tex{};
        CHECK(kova_gpu_texture_create(gpu, kWidth, kHeight, &tex), "cycle texture create");

        char payload[128];
        std::snprintf(payload, sizeof(payload),
                      "\x1b[38;2;88;166;255mcycle=%d\x1b[0m \x1b[1;32mOK\x1b[0m\r\nline-2", iter);
        feed_str(s, payload);

        kova_terminal_render_v2_stats_c_t st{};
        CHECK(kova_terminal_renderer_v2_render_incremental(
                  r, gpu, tex, atlas, s, &opts, 1000 + static_cast<uint64_t>(iter) * 16, 50,
                  fence, fence + 1, &st),
              "cycle render");
        ++fence;
        CHECK(!st.skipped_idle, "cycle rendered active frame");
        CHECK(kova_gpu_texture_readback_rgba(gpu, tex, rgba.data(), rgba.size()), "cycle readback");

        CHECK(kova_gpu_texture_release(gpu, tex), "cycle texture release");
        kova_terminal_renderer_v2_destroy(r);
        kova_vt_session_destroy(s);
    };

    // Warmup 5 cycles so internal allocator/GPU caches stabilize
    for (int i = 0; i < 5; ++i) {
        run_one_cycle(i);
    }

    const uint64_t handles_before = query_process_handle_count();
    const uint64_t rss_before = query_process_rss_bytes();
    const auto t0 = std::chrono::steady_clock::now();

    for (int i = 0; i < 100; ++i) {
        run_one_cycle(100 + i);
    }

    const double elapsed_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const uint64_t handles_after = query_process_handle_count();
    const uint64_t rss_after = query_process_rss_bytes();

    const int64_t handle_delta =
        static_cast<int64_t>(handles_after) - static_cast<int64_t>(handles_before);
    const int64_t rss_delta =
        static_cast<int64_t>(rss_after) - static_cast<int64_t>(rss_before);

    CHECK(handle_delta <= 2, "100-cycle OS handle delta must be <= 2 (zero handle leaks)");
    CHECK(rss_delta < (16LL * 1024LL * 1024LL),
          "100-cycle RSS delta must stay < 16 MiB (zero unbounded memory leaks)");

    std::printf(
        "[INFO] 100-cycle leak stress: %.1f ms | handles %llu -> %llu (delta=%lld) | RSS %.2f -> %.2f MiB (delta=%+.2f MiB)\n",
        elapsed_ms,
        static_cast<unsigned long long>(handles_before),
        static_cast<unsigned long long>(handles_after),
        static_cast<long long>(handle_delta),
        static_cast<double>(rss_before) / (1024.0 * 1024.0),
        static_cast<double>(rss_after) / (1024.0 * 1024.0),
        static_cast<double>(rss_delta) / (1024.0 * 1024.0));

    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(gpu);
    kova_ui_host_destroy(host);
}

void test_packaging_terminfo_and_release_assets() {
#ifndef KOVA_TERMINAL_SOURCE_DIR
    return;
#else
    const std::filesystem::path root(KOVA_TERMINAL_SOURCE_DIR);

    // 1. Terminfo capability verification
    const std::string terminfo =
        read_text_file(root / "packaging" / "terminfo" / "kova-terminal.terminfo");
    CHECK(contains_all(terminfo,
                       {"kova-terminal|", "kova-terminal-direct|", "RGB", "Tc",
                        "setrgbf=", "setrgbb=", "Smulx=", "Setulc=", "Sync=",
                        "Ms=", "Ss=", "Se=", "Cr=", "Cs="}),
          "kova-terminal.terminfo declares all required TrueColor/undercurl/DEC2026/OSC52/cursor caps");

    // 2. Icons (SVG + real 256x256 PNG header check)
    const std::string svg = read_text_file(root / "packaging" / "icons" / "kova-terminal.svg");
    CHECK(contains_all(svg, {"<svg", "viewBox=\"0 0 256 256\"", "</svg>"}),
          "kova-terminal.svg is valid 256x256 vector icon");

    const std::vector<uint8_t> png =
        read_binary_file(root / "packaging" / "icons" / "kova-terminal-256.png");
    CHECK(png.size() > 64, "PNG icon non-empty");
    const uint8_t png_sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    CHECK(std::memcmp(png.data(), png_sig, 8) == 0, "PNG magic bytes valid");
    CHECK(png[12] == 'I' && png[13] == 'H' && png[14] == 'D' && png[15] == 'R',
          "PNG IHDR chunk present");
    const uint32_t png_w = (static_cast<uint32_t>(png[16]) << 24) |
                           (static_cast<uint32_t>(png[17]) << 16) |
                           (static_cast<uint32_t>(png[18]) << 8) | static_cast<uint32_t>(png[19]);
    const uint32_t png_h = (static_cast<uint32_t>(png[20]) << 24) |
                           (static_cast<uint32_t>(png[21]) << 16) |
                           (static_cast<uint32_t>(png[22]) << 8) | static_cast<uint32_t>(png[23]);
    CHECK(png_w == 256 && png_h == 256, "PNG icon dimensions are 256x256");

    // 3. Linux desktop, Dolphin/Nautilus context menu, and packager
    const std::string desktop =
        read_text_file(root / "packaging" / "linux" / "kova-terminal.desktop");
    CHECK(contains_all(desktop, {"[Desktop Entry]", "Type=Application", "TerminalEmulator",
                                 "Exec=kova-terminal", "Icon=kova-terminal"}),
          "Linux .desktop entry valid");
    const std::string dolphin =
        read_text_file(root / "packaging" / "linux" / "kova-terminal-open-here.desktop");
    CHECK(contains_all(dolphin, {"Open Kova Terminal Here", "inode/directory", "--cwd"}),
          "Dolphin service menu valid");
    const std::string nautilus =
        read_text_file(root / "packaging" / "linux" / "nautilus-open-kova-terminal.py");
    CHECK(contains_all(nautilus, {"Nautilus.MenuProvider", "Open Kova Terminal Here", "--cwd"}),
          "Nautilus extension valid");
    const std::string linux_pkg =
        read_text_file(root / "packaging" / "linux" / "package_linux.sh");
    CHECK(contains_all(linux_pkg, {".tar.zst", "dpkg-deb", "SHA256SUMS.txt", "tic -x"}),
          "Linux packager supports .tar.zst, .deb, terminfo, SHA256SUMS");

    // 4. macOS Info.plist and bundle/.dmg packager
    const std::string plist = read_text_file(root / "packaging" / "macos" / "Info.plist");
    CHECK(contains_all(plist, {"<plist", "dev.kova.terminal", "NSHighResolutionCapable",
                               "kova-terminal", "Open Kova Terminal Here"}),
          "macOS Info.plist valid");
    const std::string macos_pkg =
        read_text_file(root / "packaging" / "macos" / "package_macos.sh");
    CHECK(contains_all(macos_pkg, {"Kova Terminal.app", "hdiutil create", "SHA256SUMS.txt"}),
          "macOS packager creates .app, .dmg, SHA256SUMS");

    // 5. Windows packager & Explorer context-menu .reg files
    const std::string reg_install =
        read_text_file(root / "packaging" / "windows" / "open_kova_terminal_here.reg");
    CHECK(contains_all(reg_install,
                       {"Windows Registry Editor Version 5.00", "Open Kova Terminal Here",
                        "Directory\\Background\\shell\\KovaTerminal", "--cwd"}),
          "Windows Explorer install .reg valid");
    const std::string reg_uninstall =
        read_text_file(root / "packaging" / "windows" / "uninstall_open_kova_terminal_here.reg");
    CHECK(contains_all(reg_uninstall, {"[-HKEY_CURRENT_USER\\Software\\Classes\\Directory\\Background\\shell\\KovaTerminal]"}),
          "Windows Explorer uninstall .reg valid");
    const std::string win_pkg =
        read_text_file(root / "packaging" / "windows" / "package_windows.ps1");
    CHECK(contains_all(win_pkg, {"Compress-Archive", "ConPtyDir", "conpty.dll", "OpenConsole.exe",
                                 "--version", "--smoke", "SHA256SUMS.txt"}),
          "Windows packager supports portable .zip, optional ConPTY staging, smoke, SHA256SUMS");

    // 6. 3-Platform Release CI workflow
    const std::string release_yml =
        read_text_file(root / ".github" / "workflows" / "release.yml");
    CHECK(contains_all(release_yml,
                       {"v*", "workflow_dispatch", "macos-arm64", "linux-x86_64", "linux-aarch64",
                        "windows-x86_64", "kova_terminal_warp_bench", "kova_terminal_sdk_tests",
                        "SHA256SUMS.txt", "package_macos.sh", "package_linux.sh",
                        "package_windows.ps1"}),
          "release.yml covers 3-platform matrix, perf baseline, SDK tests & SHA256SUMS");

    // 7. SDK Documentation
    const std::string sdk_doc = read_text_file(root / "docs" / "sdk" / "terminal_view_sdk.md");
    CHECK(contains_all(sdk_doc,
                       {"TERMINAL_SDK_ABI_VERSION", "TerminalSdkHostContext",
                        "EmbeddedTerminalInstance", "EmbeddedTerminalMirror",
                        "FocusOwnerKind", "Zero Global Singletons"}),
          "SDK documentation covers frozen API contract, mirroring & focus arbitration");
#endif
}

}  // namespace

int main() {
    test_multi_instance_and_mirror_shared_gpu();
    test_100_cycle_zero_leak_stress();
    test_packaging_terminfo_and_release_assets();
    std::printf("[PASS] kova_terminal_sdk_tests (%d checks passed)\n", g_checks);
    return 0;
}
