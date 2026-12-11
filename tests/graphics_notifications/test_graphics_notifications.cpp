#include "kova/ffi/kova_terminal_abi.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] %s\n", msg);
        ++g_failures;
    }
}

void feed_str(kova_vt_session_t* vt, const std::string& s) {
    check(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(s.data()), s.size()),
          "kova_vt_session_feed");
}

std::string base64_encode(const uint8_t* data, size_t len) {
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2u) / 3u) * 4u);
    size_t i = 0;
    while (i + 3u <= len) {
        const uint32_t n = (static_cast<uint32_t>(data[i]) << 16) |
                           (static_cast<uint32_t>(data[i + 1]) << 8) |
                           static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTab[(n >> 18) & 63u]);
        out.push_back(kTab[(n >> 12) & 63u]);
        out.push_back(kTab[(n >> 6) & 63u]);
        out.push_back(kTab[n & 63u]);
        i += 3u;
    }
    const size_t rem = len - i;
    if (rem == 1u) {
        const uint32_t n = static_cast<uint32_t>(data[i]) << 16;
        out.push_back(kTab[(n >> 18) & 63u]);
        out.push_back(kTab[(n >> 12) & 63u]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2u) {
        const uint32_t n = (static_cast<uint32_t>(data[i]) << 16) |
                           (static_cast<uint32_t>(data[i + 1]) << 8);
        out.push_back(kTab[(n >> 18) & 63u]);
        out.push_back(kTab[(n >> 12) & 63u]);
        out.push_back(kTab[(n >> 6) & 63u]);
        out.push_back('=');
    }
    return out;
}

std::vector<uint8_t> zlib_store_compress(const uint8_t* data, size_t len) {
    std::vector<uint8_t> out;
    out.push_back(0x78);
    out.push_back(0x01);
    size_t off = 0;
    do {
        const size_t chunk = (len - off > 65535u) ? 65535u : (len - off);
        const bool last = (off + chunk >= len);
        out.push_back(last ? 0x01u : 0x00u);
        const uint16_t l16 = static_cast<uint16_t>(chunk);
        const uint16_t nl16 = static_cast<uint16_t>(~l16);
        out.push_back(static_cast<uint8_t>(l16 & 0xffu));
        out.push_back(static_cast<uint8_t>((l16 >> 8) & 0xffu));
        out.push_back(static_cast<uint8_t>(nl16 & 0xffu));
        out.push_back(static_cast<uint8_t>((nl16 >> 8) & 0xffu));
        out.insert(out.end(), data + off, data + off + chunk);
        off += chunk;
    } while (off < len);
    uint32_t a = 1u, b = 0u;
    for (size_t i = 0; i < len; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    const uint32_t adler = (b << 16) | a;
    out.push_back(static_cast<uint8_t>((adler >> 24) & 0xffu));
    out.push_back(static_cast<uint8_t>((adler >> 16) & 0xffu));
    out.push_back(static_cast<uint8_t>((adler >> 8) & 0xffu));
    out.push_back(static_cast<uint8_t>(adler & 0xffu));
    return out;
}

std::vector<uint8_t> make_solid_png(kova_gpu_device_t* dev, uint32_t w, uint32_t h,
                                    uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    kova_gpu_texture_handle_c_t tmp{};
    check(kova_gpu_texture_create(dev, w, h, &tmp), "create temp texture for PNG encode");
    check(kova_gpu_clear_texture(dev, tmp, kova_ui_rgba_c_t{r, g, b, a}), "clear temp texture");
    const size_t need = kova_gpu_texture_encode_png(dev, tmp, nullptr, 0);
    std::vector<uint8_t> png(need);
    if (need > 0) {
        const size_t got = kova_gpu_texture_encode_png(dev, tmp, png.data(), png.size());
        check(got == need, "encode PNG exact bytes");
    }
    (void)kova_gpu_texture_release(dev, tmp);
    return png;
}

/* 1. Full-pipeline Scroll-Blit memcmp == 0 pixel identity (1, 3, 25 scrolls + reverse scroll + scrollbar) */
void test_scroll_blit_pixel_identity() {
    constexpr uint32_t kCols = 40;
    constexpr uint32_t kRows = 12;
    constexpr uint32_t kTexW = 400;
    constexpr uint32_t kTexH = 260;

    kova_ui_host_t* host = kova_ui_host_create(static_cast<float>(kTexW), static_cast<float>(kTexH));
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(512, 512);
    kova_gpu_texture_handle_c_t tex_inc{}, tex_ref{};
    check(kova_gpu_texture_create(dev, kTexW, kTexH, &tex_inc), "create inc tex");
    check(kova_gpu_texture_create(dev, kTexW, kTexH, &tex_ref), "create ref tex");

    kova_vt_session_t* vt = kova_vt_session_create(kCols, kRows);
    kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();

    kova_terminal_render_opts_c_t opts{};
    opts.cell_width_px = 9.0f;
    opts.cell_height_px = 20.0f;
    opts.font_size_px = 14.0f;
    opts.padding_px = 8.0f;
    opts.sel_start_col = -1;
    opts.sel_start_row = -1;
    opts.sel_end_col = -1;
    opts.sel_end_row = -1;

    // Seed initial full screen + scrollback so scrollbar is visible too
    for (int i = 0; i < 20; ++i) {
        char line[96];
        std::snprintf(line, sizeof(line), "\x1b[38;2;88;166;255mSEED-%02d\x1b[0m hello_world_%02d\r\n", i, i);
        feed_str(vt, line);
    }

    uint64_t now_ms = 100;
    uint64_t fence = 1;
    kova_terminal_render_v2_stats_c_t st{};
    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex_inc, atlas, vt, &opts, now_ms, 100, fence - 1, fence, &st),
          "initial full render");
    ++fence;
    now_ms += 16;

    std::vector<uint8_t> buf_inc(static_cast<size_t>(kTexW) * kTexH * 4u);
    std::vector<uint8_t> buf_ref(static_cast<size_t>(kTexW) * kTexH * 4u);

    auto assert_identical = [&](const char* label) {
        kova_terminal_render_stats_c_t ref_st{};
        check(kova_terminal_render_to_texture(dev, tex_ref, atlas, vt, &opts, &ref_st), "ref render");
        check(kova_gpu_texture_readback_rgba(dev, tex_inc, buf_inc.data(), buf_inc.size()), "readback inc");
        check(kova_gpu_texture_readback_rgba(dev, tex_ref, buf_ref.data(), buf_ref.size()), "readback ref");
        check(std::memcmp(buf_inc.data(), buf_ref.data(), buf_inc.size()) == 0, label);
    };

    assert_identical("initial frame memcmp == 0");

    // 1-row scroll
    feed_str(vt, "\x1b[12;1H\r\n\x1b[38;2;255;180;50mLINE-ONE\x1b[0m scroll_1");
    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex_inc, atlas, vt, &opts, now_ms, 100, fence - 1, fence, &st),
          "1-row scroll render");
    check(st.dirty_rows_painted <= 2u, "1-row scroll paints <= 2 dirty rows (new bottom + shifted old cursor)");
    assert_identical("1-row scroll memcmp == 0");
    ++fence;
    now_ms += 16;

    // 3-row scroll in single feed
    feed_str(vt, "\r\nROW-A\r\nROW-B\r\nROW-C");
    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex_inc, atlas, vt, &opts, now_ms, 100, fence - 1, fence, &st),
          "3-row scroll render");
    check(st.dirty_rows_painted <= 4u, "3-row scroll paints <= 4 dirty rows");
    assert_identical("3-row scroll memcmp == 0");
    ++fence;
    now_ms += 16;

    // 25 sequential 1-row scrolls wrapping ring buffer twice over
    for (int f = 0; f < 25; ++f) {
        char line[96];
        std::snprintf(line, sizeof(line), "\x1b[12;1H\r\nWRAP-%02d \x1b[48;2;30;60;90mBG\x1b[0m", f);
        feed_str(vt, line);
        check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex_inc, atlas, vt, &opts, now_ms, 100, fence - 1, fence, &st),
              "wrap scroll render");
        check(st.dirty_rows_painted <= 2u, "wrap 1-row scroll paints <= 2 rows");
        ++fence;
        now_ms += 16;
    }
    assert_identical("25-scroll ring wrap memcmp == 0");

    // Reverse scroll down (CSI 2 T)
    feed_str(vt, "\x1b[2T\x1b[1;1HREV-TOP");
    check(kova_terminal_renderer_v2_render_incremental(r2, dev, tex_inc, atlas, vt, &opts, now_ms, 100, fence - 1, fence, &st),
          "reverse scroll down render");
    assert_identical("reverse scroll down memcmp == 0");

    kova_terminal_renderer_v2_destroy(r2);
    kova_vt_session_destroy(vt);
    (void)kova_gpu_texture_release(dev, tex_inc);
    (void)kova_gpu_texture_release(dev, tex_ref);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
}

/* 2. Kitty PNG (f=100), zlib (o=z), bomb reject, sandboxed t=f/t=t, a=q reply, 16 MiB reject & LRU eviction */
void test_kitty_png_zlib_sandbox_and_lru() {
    kova_ui_host_t* host = kova_ui_host_create(320.0f, 160.0f);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(256, 256);
    kova_gpu_texture_handle_c_t tex{};
    check(kova_gpu_texture_create(dev, 160, 80, &tex), "create tex");

    kova_vt_session_t* vt = kova_vt_session_create(20, 5);

    // A. Query (a=q) returns \x1b_Gi=42;OK\x1b\\ .
    feed_str(vt, "\x1b_Ga=q,i=42,f=100,o=z,t=t;\x1b\\");
    uint8_t reply[64]{};
    const size_t rlen = kova_vt_session_drain_pty_reply(vt, reply, sizeof(reply));
    const std::string reply_str(reinterpret_cast<const char*>(reply), rlen);
    check(reply_str == "\x1b_Gi=42;OK\x1b\\", "Kitty a=q query replies OK");

    // B. f=100 PNG decode (solid cyan 8x8 PNG)
    const std::vector<uint8_t> cyan_png = make_solid_png(dev, 8, 8, 20, 220, 240, 255);
    check(!cyan_png.empty(), "solid cyan PNG encoded");
    feed_str(vt, "\x1b[1;1H\x1b_Ga=T,f=100,i=10,c=2,r=1;" + base64_encode(cyan_png.data(), cyan_png.size()) + "\x1b\\");
    kova_kitty_image_info_c_t info10{};
    check(kova_vt_session_kitty_get_image(vt, 10, &info10), "PNG image i=10 stored");
    check(info10.width_px == 8u && info10.height_px == 8u, "PNG decoded dimensions 8x8");
    check(kova_vt_session_kitty_resident_bytes(vt) == 256u, "PNG resident bytes == 8*8*4");

    // Verify rendered cyan PNG pixel
    kova_terminal_render_opts_c_t opts{8.0f, 16.0f, 12.0f, 0.0f, -1, -1, -1, -1};
    kova_terminal_v3_layer_stats_c_t v3st{};
    check(kova_terminal_render_v3_layers_to_texture(dev, tex, atlas, vt, &opts, false, &v3st), "render PNG");
    std::vector<uint8_t> rgba(160u * 80u * 4u);
    check(kova_gpu_texture_readback_rgba(dev, tex, rgba.data(), rgba.size()), "readback PNG");
    const size_t px_off = (8u * 160u + 12u) * 4u; // col 1, row 0 (not covered by cursor at col 0)
    check(rgba[px_off + 1] >= 200u && rgba[px_off + 2] >= 220u && rgba[px_off + 0] < 40u,
          "PNG image rendered cyan pixels");

    // C. o=z zlib-compressed RGBA (4x4 orange)
    std::vector<uint8_t> orange(4u * 4u * 4u);
    for (size_t p = 0; p < 16u; ++p) {
        orange[p * 4 + 0] = 245u;
        orange[p * 4 + 1] = 130u;
        orange[p * 4 + 2] = 20u;
        orange[p * 4 + 3] = 255u;
    }
    const std::vector<uint8_t> z_orange = zlib_store_compress(orange.data(), orange.size());
    feed_str(vt, "\x1b[1;4H\x1b_Ga=T,f=32,o=z,s=4,v=4,i=11,c=2,r=1;" +
                     base64_encode(z_orange.data(), z_orange.size()) + "\x1b\\");
    kova_kitty_image_info_c_t info11{};
    check(kova_vt_session_kitty_get_image(vt, 11, &info11) && info11.width_px == 4u, "zlib image i=11 stored");

    // D. Sandboxed t=t temp file transfer (valid temp file loads AND is deleted) + traversal reject
    const std::filesystem::path tmp_path = std::filesystem::temp_directory_path() / "kova_termina13_test.png";
    {
        std::ofstream ofs(tmp_path, std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(cyan_png.data()), static_cast<std::streamsize>(cyan_png.size()));
    }
    const std::string tmp_path_str = tmp_path.string();
    feed_str(vt, "\x1b_Ga=T,f=100,t=t,i=12,c=2,r=1;" +
                     base64_encode(reinterpret_cast<const uint8_t*>(tmp_path_str.data()), tmp_path_str.size()) +
                     "\x1b\\");
    kova_kitty_image_info_c_t info12{};
    check(kova_vt_session_kitty_get_image(vt, 12, &info12) && info12.width_px == 8u, "t=t temp PNG loaded");
    check(!std::filesystem::exists(tmp_path), "t=t unlinked temp file after transfer");

    const uint32_t blocked_before = kova_vt_session_blocked_effects_count(vt);
    const std::string bad_trav = "../etc/passwd";
    feed_str(vt, "\x1b_Ga=T,f=100,t=f,i=13;" +
                     base64_encode(reinterpret_cast<const uint8_t*>(bad_trav.data()), bad_trav.size()) +
                     "\x1b\\");
    check(kova_vt_session_blocked_effects_count(vt) == blocked_before + 1u, "path traversal t=f hard rejected");
    check(!kova_vt_session_kitty_get_image(vt, 13, &info12), "rejected t=f image not stored");

    // E. 16 MiB single-image hard reject (default budget: 4096x4096 RGBA = 64 MiB > 16 MiB)
    const uint32_t blocked_b2 = kova_vt_session_blocked_effects_count(vt);
    feed_str(vt, "\x1b_Ga=T,f=32,s=4096,v=4096,i=99;AAAA\x1b\\");
    check(kova_vt_session_blocked_effects_count(vt) == blocked_b2 + 1u, "64 MiB single image rejected by 16 MiB cap");

    // F. Bounded LRU eviction under total cache budget (tight 512 B budget -> upload 3x 256 B images)
    kova_vt_session_t* vt_lru = kova_vt_session_create(20, 5);
    kova_kitty_budget_c_t tight{128u, 256u, 512u};
    kova_vt_session_set_kitty_budget(vt_lru, &tight);

    // Zlib decompression bomb (> 256 B single-image cap)
    std::vector<uint8_t> big_raw(512u, 0x42u);
    const std::vector<uint8_t> z_bomb = zlib_store_compress(big_raw.data(), big_raw.size());
    feed_str(vt_lru, "\x1b_Ga=T,f=32,o=z,s=8,v=8,i=50;" + base64_encode(z_bomb.data(), z_bomb.size()) + "\x1b\\");
    check(kova_vt_session_kitty_image_count(vt_lru) == 0u, "zlib bomb exceeding max_single_image_bytes rejected");

    // Upload 3 valid 8x8 PNGs (256 B each) into 512 B cache -> i=1 evicted via LRU, i=2 & i=3 kept!
    const std::string b64_png = base64_encode(cyan_png.data(), cyan_png.size());
    feed_str(vt_lru, "\x1b_Ga=T,f=100,i=1;" + b64_png + "\x1b\\");
    feed_str(vt_lru, "\x1b_Ga=T,f=100,i=2;" + b64_png + "\x1b\\");
    feed_str(vt_lru, "\x1b_Ga=T,f=100,i=3;" + b64_png + "\x1b\\");
    check(kova_vt_session_kitty_resident_bytes(vt_lru) == 512u, "LRU kept resident_bytes == 512");
    check(kova_vt_session_kitty_reclaimed_bytes(vt_lru) == 256u, "LRU reclaimed oldest 256 B image");
    kova_kitty_image_info_c_t tmp_info{};
    check(!kova_vt_session_kitty_get_image(vt_lru, 1, &tmp_info), "LRU evicted oldest image i=1");
    check(kova_vt_session_kitty_get_image(vt_lru, 2, &tmp_info), "LRU retained image i=2");
    check(kova_vt_session_kitty_get_image(vt_lru, 3, &tmp_info), "LRU retained newest image i=3");

    kova_vt_session_destroy(vt_lru);
    kova_vt_session_destroy(vt);
    (void)kova_gpu_texture_release(dev, tex);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
}

/* 3. Scroll-anchoring & U+10EEEE Unicode placeholder resolution */
void test_scroll_anchoring_and_unicode_placeholders() {
    kova_ui_host_t* host = kova_ui_host_create(320.0f, 160.0f);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(256, 256);
    kova_gpu_texture_handle_c_t tex{};
    check(kova_gpu_texture_create(dev, 160, 128, &tex), "create tex");

    kova_vt_session_t* vt = kova_vt_session_create(20, 8);
    const std::vector<uint8_t> red_png = make_solid_png(dev, 4, 4, 235, 30, 30, 255);
    feed_str(vt, "\x1b[5;3H\x1b_Ga=T,f=100,i=20,c=2,r=2;" + base64_encode(red_png.data(), red_png.size()) + "\x1b\\");

    int32_t vp_row = 0;
    uint32_t col = 0, cs = 0, rs = 0;
    bool vis = false;
    check(kova_vt_session_image_viewport_rect(vt, 20, &vp_row, &col, &cs, &rs, &vis), "query image rect");
    check(vp_row == 4 && col == 2 && cs == 2 && rs == 2 && vis, "initial anchor at row 4 col 2");

    // Scroll up 3 lines -> image shifts up to vp_row == 1!
    feed_str(vt, "\x1b[8;1H\r\nS1\r\nS2\r\nS3");
    check(kova_vt_session_image_viewport_rect(vt, 20, &vp_row, &col, &cs, &rs, &vis), "query after 3 scrolls");
    check(vp_row == 1 && vis, "image shifted up to vp_row == 1 after 3 scrolls");

    // Scroll up 10 more lines -> image scrolls off top (vp_row == -9, visible == false)
    for (int i = 0; i < 10; ++i) feed_str(vt, "\r\nMORE");
    check(kova_vt_session_image_viewport_rect(vt, 20, &vp_row, &col, &cs, &rs, &vis), "query after 13 scrolls");
    check(vp_row == -9 && !vis, "image clipped out of view at vp_row == -9");

    // Scroll viewport back up by 10 rows -> image reappears at vp_row == 1!
    check(kova_vt_session_set_scroll_offset(vt, 10) == 10u, "scroll back 10 rows");
    check(kova_vt_session_image_viewport_rect(vt, 20, &vp_row, &col, &cs, &rs, &vis), "query when scrolled back");
    check(vp_row == 1 && vis, "image reappeared in scrollback at vp_row == 1");

    // U+10EEEE Unicode placeholder test: image id = 0x001234 (4660), 4x4 bright green
    kova_vt_session_t* vt_ph = kova_vt_session_create(20, 4);
    const std::vector<uint8_t> green_png = make_solid_png(dev, 4, 4, 20, 240, 40, 255);
    feed_str(vt_ph, "\x1b_Ga=t,f=100,i=4660,U=1;" + base64_encode(green_png.data(), green_png.size()) + "\x1b\\");
    // Place two U+10EEEE (\xF4\x8E\xBB\xAE) cells at row 1, cols 4..5 with fg RGB (0x00, 0x12, 0x34) == 4660
    feed_str(vt_ph, "\x1b[2;5H\x1b[38;2;0;18;52m\xf4\x8e\xbb\xae\xf4\x8e\xbb\xae\x1b[0m\x1b[1;1H");
    kova_terminal_render_opts_c_t opts{8.0f, 16.0f, 12.0f, 0.0f, -1, -1, -1, -1};
    kova_terminal_v3_layer_stats_c_t v3st{};
    check(kova_terminal_render_v3_layers_to_texture(dev, tex, atlas, vt_ph, &opts, false, &v3st), "render placeholder");
    check(v3st.above_text_image_draws == 1u, "U+10EEEE placeholder emitted 1 image quad");
    check(v3st.glyph_draws == 0u, "U+10EEEE tofu glyph suppressed");
    std::vector<uint8_t> rgba(160u * 128u * 4u);
    check(kova_gpu_texture_readback_rgba(dev, tex, rgba.data(), rgba.size()), "readback placeholder");
    const size_t ph_off = (24u * 160u + 36u) * 4u; // row 1 (y=16..32), col 4 (x=32..48)
    check(rgba[ph_off + 1] >= 220u && rgba[ph_off + 0] < 40u, "placeholder cells rendered green image pixels");

    kova_vt_session_destroy(vt_ph);
    kova_vt_session_destroy(vt);
    (void)kova_gpu_texture_release(dev, tex);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
}

/* 4. iTerm2 OSC 1337 inline images */
void test_iterm2_osc1337_inline_images() {
    kova_ui_host_t* host = kova_ui_host_create(320.0f, 160.0f);
    kova_gpu_device_t* dev = kova_gpu_device_create_for_host(host);
    kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(256, 256);
    kova_gpu_texture_handle_c_t tex{};
    check(kova_gpu_texture_create(dev, 160, 80, &tex), "create tex");

    kova_vt_session_t* vt = kova_vt_session_create(20, 5);
    const std::vector<uint8_t> mag_png = make_solid_png(dev, 4, 4, 240, 20, 230, 255);
    const std::string b64 = base64_encode(mag_png.data(), mag_png.size());

    // inline=0 is ignored
    feed_str(vt, "\x1b]1337;File=inline=0;width=2;height=1:" + b64 + "\x07");
    check(kova_vt_session_kitty_image_count(vt) == 0u, "OSC 1337 inline=0 ignored");

    // inline=1 decodes and places scroll-anchored image
    feed_str(vt, "\x1b[2;3H\x1b]1337;File=name=logo.png;inline=1;width=2;height=1:" + b64 + "\x07\x1b[1;1H");
    check(kova_vt_session_kitty_image_count(vt) == 1u, "OSC 1337 inline=1 stored");

    kova_terminal_render_opts_c_t opts{8.0f, 16.0f, 12.0f, 0.0f, -1, -1, -1, -1};
    kova_terminal_render_stats_c_t rst{};
    check(kova_terminal_render_to_texture(dev, tex, atlas, vt, &opts, &rst), "render OSC 1337");
    std::vector<uint8_t> rgba(160u * 80u * 4u);
    check(kova_gpu_texture_readback_rgba(dev, tex, rgba.data(), rgba.size()), "readback OSC 1337");
    const size_t off = (24u * 160u + 20u) * 4u; // row 1, col 2 (x=16..32, y=16..32)
    check(rgba[off + 0] >= 220u && rgba[off + 2] >= 210u && rgba[off + 1] < 40u,
          "OSC 1337 inline PNG rendered magenta pixels");

    kova_vt_session_destroy(vt);
    (void)kova_gpu_texture_release(dev, tex);
    kova_glyph_atlas_destroy(atlas);
    kova_gpu_device_destroy(dev);
    kova_ui_host_destroy(host);
}

/* 5. Desktop Notifications (OSC 9 / 99 / 777) & Non-Flashing Visual Bell */
void test_notifications_and_visual_bell() {
    kova_vt_session_t* vt = kova_vt_session_create(40, 10);
    kova_vt_session_set_clock_ms(vt, 1000u);

    // OSC 9 simple notification + OSC 9;4;... progress bar (must be ignored)
    feed_str(vt, "\x1b]9;Build succeeded\x07\x1b]9;4;1;75\x07");
    check(kova_vt_session_notification_count(vt) == 1u, "OSC 9 queued 1 notification (progress ignored)");

    // OSC 99 multi-chunk (title + base64 body + urgency=2)
    const std::string b64_body = base64_encode(reinterpret_cast<const uint8_t*>("Production live"), 15u);
    feed_str(vt, "\x1b]99;i=job1:d=0:p=title:u=2;Deploy\x1b\\");
    check(kova_vt_session_notification_count(vt) == 1u, "OSC 99 d=0 waits for final chunk");
    feed_str(vt, "\x1b]99;i=job1:d=1:p=body:e=1;" + b64_body + "\x1b\\");
    check(kova_vt_session_notification_count(vt) == 2u, "OSC 99 d=1 committed notification");

    // OSC 777 rxvt/VTE notification
    feed_str(vt, "\x1b]777;notify;Kova CI;All 12 gates green\x07");
    check(kova_vt_session_notification_count(vt) == 3u, "OSC 777 queued notification");

    kova_terminal_notification_meta_c_t meta{};
    char id[64]{}, title[128]{}, body[256]{};

    check(kova_vt_session_pop_notification(vt, &meta, id, sizeof(id), title, sizeof(title), body, sizeof(body)), "pop #1");
    check(meta.protocol == 9u && std::string(body) == "Build succeeded", "OSC 9 fields match");

    check(kova_vt_session_pop_notification(vt, &meta, id, sizeof(id), title, sizeof(title), body, sizeof(body)), "pop #2");
    check(meta.protocol == 99u && meta.urgency == 2u &&
          std::string(id) == "job1" && std::string(title) == "Deploy" && std::string(body) == "Production live",
          "OSC 99 chunked base64 fields match");

    check(kova_vt_session_pop_notification(vt, &meta, id, sizeof(id), title, sizeof(title), body, sizeof(body)), "pop #3");
    check(meta.protocol == 777u && std::string(title) == "Kova CI" && std::string(body) == "All 12 gates green",
          "OSC 777 fields match");
    check(kova_vt_session_notification_count(vt) == 0u, "notification ring drained");

    // Non-flashing visual bell trigger & smooth 180ms decay
    bool bell_active = false;
    float bell_intensity = 0.0f;
    check(kova_vt_session_visual_bell_state(vt, 1000u, &bell_active, &bell_intensity), "bell state before BEL");
    check(!bell_active && bell_intensity == 0.0f, "bell inactive before BEL");

    feed_str(vt, "\x07");
    check(kova_vt_session_visual_bell_state(vt, 1000u, &bell_active, &bell_intensity), "bell state at t=0");
    check(bell_active && bell_intensity > 0.99f, "bell intensity == 1.0 at t=0");

    check(kova_vt_session_visual_bell_state(vt, 1090u, &bell_active, &bell_intensity), "bell state at t=90ms");
    check(bell_active && bell_intensity >= 0.45f && bell_intensity <= 0.55f, "bell decays smoothly (~0.5 at 90ms)");

    check(kova_vt_session_visual_bell_state(vt, 1200u, &bell_active, &bell_intensity), "bell state at t=200ms");
    check(!bell_active && bell_intensity == 0.0f, "bell completely decayed after 180ms");

    kova_vt_session_destroy(vt);
}

} // namespace

int main() {
    test_scroll_blit_pixel_identity();
    test_kitty_png_zlib_sandbox_and_lru();
    test_scroll_anchoring_and_unicode_placeholders();
    test_iterm2_osc1337_inline_images();
    test_notifications_and_visual_bell();
    if (g_failures > 0) {
        std::fprintf(stderr, "TERMINA-13 graphics/notifications tests FAILED (%d failures)\n", g_failures);
        return 1;
    }
    std::printf("[PASS] TERMINA-13: 4K Scroll-Blit identity + Kitty PNG/zlib/sandbox/LRU + U+10EEEE + OSC 1337 + OSC 9/99/777 + Visual Bell\n");
    return 0;
}
