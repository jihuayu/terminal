#if !defined(_WIN32)
#if !defined(_XOPEN_SOURCE) || _XOPEN_SOURCE < 700
#undef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#endif

#include "kova/pal/kova_graphics_pal.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

void kova_pal_graphics_free(void* ptr) {
    free(ptr);
}

/* ========================================================================= */
/* 1. Self-contained RFC 1950 (zlib) + RFC 1951 (DEFLATE) Inflate            */
/* ========================================================================= */

typedef struct {
    const uint8_t* data;
    size_t len;
    size_t byte_pos;
    uint32_t bit_buf;
    int bit_cnt;
} BitReader;

static void br_init(BitReader* br, const uint8_t* data, size_t len) {
    br->data = data;
    br->len = len;
    br->byte_pos = 0;
    br->bit_buf = 0;
    br->bit_cnt = 0;
}

static bool br_ensure(BitReader* br, int n) {
    while (br->bit_cnt < n) {
        if (br->byte_pos >= br->len) return false;
        br->bit_buf |= ((uint32_t)br->data[br->byte_pos++]) << br->bit_cnt;
        br->bit_cnt += 8;
    }
    return true;
}

static bool br_read_bits(BitReader* br, int n, uint32_t* out) {
    if (n == 0) {
        *out = 0;
        return true;
    }
    if (!br_ensure(br, n)) return false;
    *out = br->bit_buf & ((1u << n) - 1u);
    br->bit_buf >>= n;
    br->bit_cnt -= n;
    return true;
}

static void br_align_byte(BitReader* br) {
    int drop = br->bit_cnt & 7;
    if (drop > 0) {
        br->bit_buf >>= drop;
        br->bit_cnt -= drop;
    }
}

static bool br_read_u16_aligned(BitReader* br, uint16_t* out) {
    uint32_t v = 0;
    if (!br_read_bits(br, 16, &v)) return false;
    *out = (uint16_t)v;
    return true;
}

typedef struct {
    uint16_t count[16];
    uint16_t symbol[288];
} HuffTable;

static bool huff_build(HuffTable* t, const uint8_t* lengths, int num_syms) {
    uint16_t offs[16];
    memset(t->count, 0, sizeof(t->count));
    for (int i = 0; i < num_syms; ++i) {
        if (lengths[i] > 15) return false;
        t->count[lengths[i]]++;
    }
    if (t->count[0] == num_syms) return true;
    int left = 1;
    for (int len = 1; len <= 15; ++len) {
        left <<= 1;
        left -= (int)t->count[len];
        if (left < 0) return false;
    }
    offs[1] = 0;
    for (int len = 1; len < 15; ++len) {
        offs[len + 1] = (uint16_t)(offs[len] + t->count[len]);
    }
    for (int sym = 0; sym < num_syms; ++sym) {
        uint8_t l = lengths[sym];
        if (l != 0) {
            t->symbol[offs[l]++] = (uint16_t)sym;
        }
    }
    return true;
}

static bool huff_decode(BitReader* br, const HuffTable* t, uint16_t* out_sym) {
    int code = 0;
    int first = 0;
    int index = 0;
    for (int len = 1; len <= 15; ++len) {
        uint32_t bit = 0;
        if (!br_read_bits(br, 1, &bit)) return false;
        code |= (int)bit;
        int cnt = (int)t->count[len];
        if (code - cnt < first) {
            *out_sym = t->symbol[index + (code - first)];
            return true;
        }
        index += cnt;
        first += cnt;
        first <<= 1;
        code <<= 1;
    }
    return false;
}

static bool out_ensure_cap(uint8_t** buf, size_t* cap, size_t need, size_t max_out) {
    if (need > max_out) return false;
    if (need <= *cap) return true;
    size_t ncap = (*cap == 0) ? 4096u : *cap;
    while (ncap < need) {
        if (ncap > max_out / 2u) {
            ncap = max_out;
            break;
        }
        ncap *= 2u;
    }
    if (ncap < need) ncap = need;
    uint8_t* nb = (uint8_t*)realloc(*buf, ncap);
    if (!nb) return false;
    *buf = nb;
    *cap = ncap;
    return true;
}

static uint32_t adler32_calc(const uint8_t* data, size_t len) {
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    for (size_t i = 0; i < len; ++i) {
        s1 += data[i];
        if (s1 >= 65521u) s1 -= 65521u;
        s2 += s1;
        if (s2 >= 65521u) s2 -= 65521u;
    }
    return (s2 << 16) | s1;
}

bool kova_pal_zlib_inflate(
    const uint8_t* src,
    size_t src_len,
    size_t max_out_bytes,
    uint8_t** out_buf,
    size_t* out_len
) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (!src || src_len < 6 || !out_buf || !out_len || max_out_bytes == 0) return false;

    uint8_t cmf = src[0];
    uint8_t flg = src[1];
    if ((cmf & 0x0fu) != 8u) return false;
    if ((cmf >> 4) > 7u) return false;
    if ((((uint32_t)cmf * 256u + (uint32_t)flg) % 31u) != 0u) return false;
    if ((flg & 0x20u) != 0u) return false; /* preset dict unsupported */

    static const uint16_t kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const uint8_t kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    static const uint8_t kClOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };

    BitReader br;
    br_init(&br, src + 2, src_len - 6);

    uint8_t* dst = NULL;
    size_t dst_cap = 0;
    size_t dst_pos = 0;
    bool ok = true;
    uint32_t bfinal = 0;

    while (ok && !bfinal) {
        uint32_t btype = 0;
        if (!br_read_bits(&br, 1, &bfinal) || !br_read_bits(&br, 2, &btype)) {
            ok = false;
            break;
        }
        if (btype == 0u) {
            br_align_byte(&br);
            uint16_t blen = 0, nlen = 0;
            if (!br_read_u16_aligned(&br, &blen) || !br_read_u16_aligned(&br, &nlen)) {
                ok = false;
                break;
            }
            if ((uint16_t)(~blen) != nlen) {
                ok = false;
                break;
            }
            if (!out_ensure_cap(&dst, &dst_cap, dst_pos + (size_t)blen, max_out_bytes)) {
                ok = false;
                break;
            }
            for (uint16_t i = 0; i < blen; ++i) {
                uint32_t bv = 0;
                if (!br_read_bits(&br, 8, &bv)) {
                    ok = false;
                    break;
                }
                dst[dst_pos++] = (uint8_t)bv;
            }
        } else if (btype == 1u || btype == 2u) {
            HuffTable lit_tab, dist_tab;
            if (btype == 1u) {
                uint8_t ll[288], dl[32];
                for (int i = 0; i <= 143; ++i) ll[i] = 8;
                for (int i = 144; i <= 255; ++i) ll[i] = 9;
                for (int i = 256; i <= 279; ++i) ll[i] = 7;
                for (int i = 280; i <= 287; ++i) ll[i] = 8;
                for (int i = 0; i < 32; ++i) dl[i] = 5;
                ok = huff_build(&lit_tab, ll, 288) && huff_build(&dist_tab, dl, 32);
            } else {
                uint32_t hlit_r = 0, hdist_r = 0, hclen_r = 0;
                if (!br_read_bits(&br, 5, &hlit_r) || !br_read_bits(&br, 5, &hdist_r) || !br_read_bits(&br, 4, &hclen_r)) {
                    ok = false;
                    break;
                }
                int hlit = (int)hlit_r + 257;
                int hdist = (int)hdist_r + 1;
                int hclen = (int)hclen_r + 4;
                if (hlit > 286 || hdist > 30) {
                    ok = false;
                    break;
                }
                uint8_t cl_lens[19];
                memset(cl_lens, 0, sizeof(cl_lens));
                for (int i = 0; i < hclen; ++i) {
                    uint32_t v = 0;
                    if (!br_read_bits(&br, 3, &v)) {
                        ok = false;
                        break;
                    }
                    cl_lens[kClOrder[i]] = (uint8_t)v;
                }
                if (!ok) break;
                HuffTable cl_tab;
                if (!huff_build(&cl_tab, cl_lens, 19)) {
                    ok = false;
                    break;
                }
                uint8_t all_lens[320];
                int total = hlit + hdist;
                int idx = 0;
                while (idx < total) {
                    uint16_t sym = 0;
                    if (!huff_decode(&br, &cl_tab, &sym)) {
                        ok = false;
                        break;
                    }
                    if (sym < 16u) {
                        all_lens[idx++] = (uint8_t)sym;
                    } else {
                        uint32_t rep = 0;
                        uint8_t val = 0;
                        if (sym == 16u) {
                            if (idx == 0 || !br_read_bits(&br, 2, &rep)) { ok = false; break; }
                            val = all_lens[idx - 1];
                            rep += 3u;
                        } else if (sym == 17u) {
                            if (!br_read_bits(&br, 3, &rep)) { ok = false; break; }
                            rep += 3u;
                        } else if (sym == 18u) {
                            if (!br_read_bits(&br, 7, &rep)) { ok = false; break; }
                            rep += 11u;
                        } else {
                            ok = false;
                            break;
                        }
                        if (idx + (int)rep > total) { ok = false; break; }
                        for (uint32_t r = 0; r < rep; ++r) all_lens[idx++] = val;
                    }
                }
                if (!ok) break;
                ok = huff_build(&lit_tab, all_lens, hlit) && huff_build(&dist_tab, all_lens + hlit, hdist);
            }
            while (ok) {
                uint16_t sym = 0;
                if (!huff_decode(&br, &lit_tab, &sym)) { ok = false; break; }
                if (sym < 256u) {
                    if (!out_ensure_cap(&dst, &dst_cap, dst_pos + 1u, max_out_bytes)) { ok = false; break; }
                    dst[dst_pos++] = (uint8_t)sym;
                } else if (sym == 256u) {
                    break;
                } else {
                    int li = (int)sym - 257;
                    if (li < 0 || li >= 29) { ok = false; break; }
                    uint32_t lex = 0;
                    if (!br_read_bits(&br, kLenExtra[li], &lex)) { ok = false; break; }
                    size_t match_len = (size_t)kLenBase[li] + (size_t)lex;

                    uint16_t dsym = 0;
                    if (!huff_decode(&br, &dist_tab, &dsym) || dsym >= 30u) { ok = false; break; }
                    uint32_t dex = 0;
                    if (!br_read_bits(&br, kDistExtra[dsym], &dex)) { ok = false; break; }
                    size_t dist = (size_t)kDistBase[dsym] + (size_t)dex;
                    if (dist == 0 || dist > dst_pos) { ok = false; break; }
                    if (!out_ensure_cap(&dst, &dst_cap, dst_pos + match_len, max_out_bytes)) { ok = false; break; }
                    for (size_t k = 0; k < match_len; ++k) {
                        dst[dst_pos] = dst[dst_pos - dist];
                        dst_pos++;
                    }
                }
            }
        } else {
            ok = false;
            break;
        }
    }

    if (!ok) {
        free(dst);
        return false;
    }

    uint32_t expected_adler = ((uint32_t)src[src_len - 4] << 24) |
                              ((uint32_t)src[src_len - 3] << 16) |
                              ((uint32_t)src[src_len - 2] << 8) |
                              (uint32_t)src[src_len - 1];
    if (adler32_calc(dst, dst_pos) != expected_adler) {
        free(dst);
        return false;
    }

    *out_buf = dst;
    *out_len = dst_pos;
    return true;
}

/* ========================================================================= */
/* 2. Self-contained C11 PNG -> RGBA8 Decoder                                */
/* ========================================================================= */

static uint32_t read_be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint8_t paeth_pred(uint8_t a, uint8_t b, uint8_t c) {
    int p = (int)a + (int)b - (int)c;
    int pa = p - (int)a; if (pa < 0) pa = -pa;
    int pb = p - (int)b; if (pb < 0) pb = -pb;
    int pc = p - (int)c; if (pc < 0) pc = -pc;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

bool kova_pal_decode_png_rgba(
    const uint8_t* png,
    size_t png_len,
    uint32_t max_dim_px,
    size_t max_rgba_bytes,
    uint32_t* out_w,
    uint32_t* out_h,
    uint8_t** out_rgba,
    size_t* out_rgba_len
) {
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (out_rgba) *out_rgba = NULL;
    if (out_rgba_len) *out_rgba_len = 0;
    if (!png || png_len < 33 || !out_w || !out_h || !out_rgba || !out_rgba_len) return false;

    static const uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (memcmp(png, kSig, 8) != 0) return false;

    uint32_t width = 0, height = 0;
    uint8_t bit_depth = 0, color_type = 0, comp = 0, filt = 0, interlace = 0;
    bool have_ihdr = false;
    bool have_iend = false;

    uint8_t plte[256 * 3];
    uint32_t plte_entries = 0;
    uint8_t trns[256];
    memset(trns, 255, sizeof(trns));
    bool have_trns_key = false;
    uint16_t trns_r = 0, trns_g = 0, trns_b = 0;

    uint8_t* idat = NULL;
    size_t idat_len = 0;
    size_t idat_cap = 0;
    const size_t max_idat_bytes = max_rgba_bytes + 65536u;

    size_t pos = 8;
    while (pos + 12u <= png_len) {
        uint32_t clen = read_be32(png + pos);
        const uint8_t* ctype = png + pos + 4;
        pos += 8;
        if ((size_t)clen > png_len - pos - 4u) {
            free(idat);
            return false;
        }
        const uint8_t* cdata = png + pos;
        pos += (size_t)clen + 4u; /* skip payload + CRC */

        if (memcmp(ctype, "IHDR", 4) == 0) {
            if (have_ihdr || clen != 13u) { free(idat); return false; }
            width = read_be32(cdata);
            height = read_be32(cdata + 4);
            bit_depth = cdata[8];
            color_type = cdata[9];
            comp = cdata[10];
            filt = cdata[11];
            interlace = cdata[12];
            if (width == 0 || height == 0 || width > max_dim_px || height > max_dim_px) {
                free(idat);
                return false;
            }
            if ((uint64_t)width * (uint64_t)height * 4ull > (uint64_t)max_rgba_bytes) {
                free(idat);
                return false;
            }
            if (comp != 0 || filt != 0 || interlace != 0) { free(idat); return false; }
            if (!(bit_depth == 8 || (bit_depth == 16 && color_type != 3))) { free(idat); return false; }
            if (!(color_type == 0 || color_type == 2 || color_type == 3 || color_type == 4 || color_type == 6)) {
                free(idat);
                return false;
            }
            have_ihdr = true;
        } else if (memcmp(ctype, "PLTE", 4) == 0) {
            if (clen == 0 || (clen % 3u) != 0u || clen > 768u) { free(idat); return false; }
            memcpy(plte, cdata, clen);
            plte_entries = clen / 3u;
        } else if (memcmp(ctype, "tRNS", 4) == 0) {
            if (color_type == 3 && clen <= 256u) {
                memcpy(trns, cdata, clen);
            } else if (color_type == 0 && clen == 2u) {
                have_trns_key = true;
                trns_r = (uint16_t)(((uint16_t)cdata[0] << 8) | cdata[1]);
            } else if (color_type == 2 && clen == 6u) {
                have_trns_key = true;
                trns_r = (uint16_t)(((uint16_t)cdata[0] << 8) | cdata[1]);
                trns_g = (uint16_t)(((uint16_t)cdata[2] << 8) | cdata[3]);
                trns_b = (uint16_t)(((uint16_t)cdata[4] << 8) | cdata[5]);
            }
        } else if (memcmp(ctype, "IDAT", 4) == 0) {
            if (!have_ihdr) { free(idat); return false; }
            if (idat_len + (size_t)clen > max_idat_bytes) { free(idat); return false; }
            if (idat_len + (size_t)clen > idat_cap) {
                size_t ncap = (idat_cap == 0) ? 4096u : idat_cap;
                while (ncap < idat_len + (size_t)clen) ncap *= 2u;
                uint8_t* nb = (uint8_t*)realloc(idat, ncap);
                if (!nb) { free(idat); return false; }
                idat = nb;
                idat_cap = ncap;
            }
            if (clen > 0) memcpy(idat + idat_len, cdata, clen);
            idat_len += (size_t)clen;
        } else if (memcmp(ctype, "IEND", 4) == 0) {
            have_iend = true;
            break;
        }
    }

    if (!have_ihdr || !have_iend || idat_len == 0 || (color_type == 3 && plte_entries == 0)) {
        free(idat);
        return false;
    }

    size_t channels = 0;
    if (color_type == 0 || color_type == 3) channels = 1;
    else if (color_type == 2) channels = 3;
    else if (color_type == 4) channels = 2;
    else channels = 4;

    size_t bpp = channels * (size_t)(bit_depth / 8u);
    size_t row_bytes = (size_t)width * bpp;
    size_t expected_raw = (size_t)height * (1u + row_bytes);

    uint8_t* raw = NULL;
    size_t raw_len = 0;
    bool inf_ok = kova_pal_zlib_inflate(idat, idat_len, expected_raw, &raw, &raw_len);
    free(idat);
    if (!inf_ok || raw_len != expected_raw) {
        free(raw);
        return false;
    }

    /* Unfilter scanlines in-place */
    uint8_t* prev_row = NULL;
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* row = raw + (size_t)y * (1u + row_bytes);
        uint8_t ftype = row[0];
        uint8_t* cur = row + 1;
        if (ftype == 0) {
            /* None */
        } else if (ftype == 1) {
            for (size_t i = bpp; i < row_bytes; ++i) cur[i] = (uint8_t)(cur[i] + cur[i - bpp]);
        } else if (ftype == 2) {
            if (prev_row) {
                for (size_t i = 0; i < row_bytes; ++i) cur[i] = (uint8_t)(cur[i] + prev_row[i]);
            }
        } else if (ftype == 3) {
            for (size_t i = 0; i < row_bytes; ++i) {
                uint32_t a = (i >= bpp) ? cur[i - bpp] : 0u;
                uint32_t b = prev_row ? prev_row[i] : 0u;
                cur[i] = (uint8_t)(cur[i] + ((a + b) >> 1));
            }
        } else if (ftype == 4) {
            for (size_t i = 0; i < row_bytes; ++i) {
                uint8_t a = (i >= bpp) ? cur[i - bpp] : 0u;
                uint8_t b = prev_row ? prev_row[i] : 0u;
                uint8_t c = (i >= bpp && prev_row) ? prev_row[i - bpp] : 0u;
                cur[i] = (uint8_t)(cur[i] + paeth_pred(a, b, c));
            }
        } else {
            free(raw);
            return false;
        }
        prev_row = cur;
    }

    size_t rgba_len = (size_t)width * (size_t)height * 4u;
    uint8_t* rgba = (uint8_t*)malloc(rgba_len);
    if (!rgba) {
        free(raw);
        return false;
    }

    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* src_row = raw + (size_t)y * (1u + row_bytes) + 1u;
        uint8_t* dst_row = rgba + (size_t)y * (size_t)width * 4u;
        if (bit_depth == 8) {
            if (color_type == 6) {
                memcpy(dst_row, src_row, (size_t)width * 4u);
            } else if (color_type == 2) {
                for (uint32_t x = 0; x < width; ++x) {
                    uint8_t r = src_row[x * 3u], g = src_row[x * 3u + 1u], b = src_row[x * 3u + 2u];
                    uint8_t a = (have_trns_key && r == trns_r && g == trns_g && b == trns_b) ? 0u : 255u;
                    dst_row[x * 4u] = r; dst_row[x * 4u + 1u] = g; dst_row[x * 4u + 2u] = b; dst_row[x * 4u + 3u] = a;
                }
            } else if (color_type == 0) {
                for (uint32_t x = 0; x < width; ++x) {
                    uint8_t v = src_row[x];
                    uint8_t a = (have_trns_key && v == trns_r) ? 0u : 255u;
                    dst_row[x * 4u] = v; dst_row[x * 4u + 1u] = v; dst_row[x * 4u + 2u] = v; dst_row[x * 4u + 3u] = a;
                }
            } else if (color_type == 4) {
                for (uint32_t x = 0; x < width; ++x) {
                    uint8_t v = src_row[x * 2u], a = src_row[x * 2u + 1u];
                    dst_row[x * 4u] = v; dst_row[x * 4u + 1u] = v; dst_row[x * 4u + 2u] = v; dst_row[x * 4u + 3u] = a;
                }
            } else { /* color_type == 3 */
                for (uint32_t x = 0; x < width; ++x) {
                    uint8_t idx = src_row[x];
                    if (idx >= plte_entries) {
                        free(rgba);
                        free(raw);
                        return false;
                    }
                    dst_row[x * 4u] = plte[idx * 3u];
                    dst_row[x * 4u + 1u] = plte[idx * 3u + 1u];
                    dst_row[x * 4u + 2u] = plte[idx * 3u + 2u];
                    dst_row[x * 4u + 3u] = trns[idx];
                }
            }
        } else { /* 16-bit -> take MSB */
            for (uint32_t x = 0; x < width; ++x) {
                const uint8_t* p = src_row + (size_t)x * bpp;
                if (color_type == 6) {
                    dst_row[x * 4u] = p[0]; dst_row[x * 4u + 1u] = p[2];
                    dst_row[x * 4u + 2u] = p[4]; dst_row[x * 4u + 3u] = p[6];
                } else if (color_type == 2) {
                    dst_row[x * 4u] = p[0]; dst_row[x * 4u + 1u] = p[2];
                    dst_row[x * 4u + 2u] = p[4]; dst_row[x * 4u + 3u] = 255u;
                } else if (color_type == 4) {
                    dst_row[x * 4u] = p[0]; dst_row[x * 4u + 1u] = p[0];
                    dst_row[x * 4u + 2u] = p[0]; dst_row[x * 4u + 3u] = p[2];
                } else {
                    dst_row[x * 4u] = p[0]; dst_row[x * 4u + 1u] = p[0];
                    dst_row[x * 4u + 2u] = p[0]; dst_row[x * 4u + 3u] = 255u;
                }
            }
        }
    }

    free(raw);
    *out_w = width;
    *out_h = height;
    *out_rgba = rgba;
    *out_rgba_len = rgba_len;
    return true;
}

/* ========================================================================= */
/* 3. Sandboxed Kitty t=f / t=t / t=s Transfer Reader                        */
/* ========================================================================= */

static bool has_traversal_segment(const char* s, size_t n) {
    if (!s || n == 0) return true;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] == '\0') return true;
    }
    size_t i = 0;
    while (i < n) {
        while (i < n && (s[i] == '/' || s[i] == '\\')) ++i;
        size_t start = i;
        while (i < n && s[i] != '/' && s[i] != '\\') ++i;
        size_t seg_len = i - start;
        if (seg_len == 2 && s[start] == '.' && s[start + 1] == '.') return true;
    }
    return false;
}

bool kova_pal_read_sandboxed_transfer(
    uint8_t medium,
    const char* path_or_name,
    size_t name_len,
    size_t max_bytes,
    uint8_t** out_buf,
    size_t* out_len
) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (!path_or_name || name_len == 0 || name_len >= 2048 || max_bytes == 0 || !out_buf || !out_len) return false;
    if (has_traversal_segment(path_or_name, name_len)) return false;

    char clean[2048];
    memcpy(clean, path_or_name, name_len);
    clean[name_len] = '\0';

    if (medium == (uint8_t)'s') {
        /* Shared memory object name: disallow subdirectories & traversal */
        for (size_t i = 0; i < name_len; ++i) {
            if (clean[i] == '\\' || (i > 0 && clean[i] == '/')) return false;
        }
#if defined(_WIN32)
        const char* map_name = (clean[0] == '/') ? (clean + 1) : clean;
        if (!map_name[0]) return false;
        wchar_t wname[512];
        int wlen = MultiByteToWideChar(CP_UTF8, 0, map_name, -1, wname, 512);
        if (wlen <= 1) return false;
        HANDLE hmap = OpenFileMappingW(FILE_MAP_READ, FALSE, wname);
        if (!hmap) return false;
        void* view = MapViewOfFile(hmap, FILE_MAP_READ, 0, 0, 0);
        if (!view) { CloseHandle(hmap); return false; }
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(view, &mbi, sizeof(mbi)) == 0 || mbi.RegionSize == 0 || mbi.RegionSize > max_bytes) {
            UnmapViewOfFile(view);
            CloseHandle(hmap);
            return false;
        }
        uint8_t* buf = (uint8_t*)malloc(mbi.RegionSize);
        if (!buf) { UnmapViewOfFile(view); CloseHandle(hmap); return false; }
        memcpy(buf, view, mbi.RegionSize);
        UnmapViewOfFile(view);
        CloseHandle(hmap);
        *out_buf = buf;
        *out_len = mbi.RegionSize;
        return true;
#else
        char shm_name[512];
        if (clean[0] == '/') {
            if (name_len >= sizeof(shm_name)) return false;
            memcpy(shm_name, clean, name_len + 1);
        } else {
            if (name_len + 2 >= sizeof(shm_name)) return false;
            shm_name[0] = '/';
            memcpy(shm_name + 1, clean, name_len + 1);
        }
        int fd = shm_open(shm_name, O_RDONLY, 0);
        if (fd < 0) return false;
        struct stat st;
        if (fstat(fd, &st) != 0 || st.st_size <= 0 || (size_t)st.st_size > max_bytes) {
            close(fd);
            return false;
        }
        size_t sz = (size_t)st.st_size;
        uint8_t* buf = (uint8_t*)malloc(sz);
        if (!buf) { close(fd); return false; }
        size_t got = 0;
        while (got < sz) {
            ssize_t r = read(fd, buf + got, sz - got);
            if (r <= 0) {
                if (r < 0 && errno == EINTR) continue;
                free(buf);
                close(fd);
                return false;
            }
            got += (size_t)r;
        }
        close(fd);
        (void)shm_unlink(shm_name);
        *out_buf = buf;
        *out_len = sz;
        return true;
#endif
    }

    if (medium != (uint8_t)'f' && medium != (uint8_t)'t') return false;

#if defined(_WIN32)
    wchar_t wpath[2048];
    int wlen = MultiByteToWideChar(CP_UTF8, 0, clean, -1, wpath, 2048);
    if (wlen <= 1) return false;
    wchar_t full_path[2048];
    DWORD full_n = GetFullPathNameW(wpath, 2048, full_path, NULL);
    if (full_n == 0 || full_n >= 2048) return false;

    wchar_t temp_dir[1024];
    DWORD temp_n = GetTempPathW(1024, temp_dir);
    if (temp_n == 0 || temp_n >= 1024) return false;
    wchar_t full_temp[1024];
    DWORD ft_n = GetFullPathNameW(temp_dir, 1024, full_temp, NULL);
    if (ft_n == 0 || ft_n >= 1024) return false;
    /* Require full_path to be strictly inside full_temp (case-insensitive on Windows). */
    while (ft_n > 0 && (full_temp[ft_n - 1] == L'\\' || full_temp[ft_n - 1] == L'/')) {
        full_temp[--ft_n] = L'\0';
    }
    if (full_n <= ft_n ||
        CompareStringOrdinal(full_path, (int)ft_n, full_temp, (int)ft_n, TRUE) != CSTR_EQUAL ||
        (full_path[ft_n] != L'\\' && full_path[ft_n] != L'/')) {
        return false;
    }

    DWORD attrs = GetFileAttributesW(full_path);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return false;
    }
    HANDLE hf = CreateFileW(full_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (hf == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION fi;
    if (!GetFileInformationByHandle(hf, &fi) || (fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        CloseHandle(hf);
        return false;
    }
    uint64_t fsz = ((uint64_t)fi.nFileSizeHigh << 32) | (uint64_t)fi.nFileSizeLow;
    if (fsz == 0 || fsz > (uint64_t)max_bytes) {
        CloseHandle(hf);
        return false;
    }
    uint8_t* buf = (uint8_t*)malloc((size_t)fsz);
    if (!buf) { CloseHandle(hf); return false; }
    size_t got = 0;
    while (got < (size_t)fsz) {
        DWORD chunk = (DWORD)(((size_t)fsz - got > 1048576u) ? 1048576u : ((size_t)fsz - got));
        DWORD rd = 0;
        if (!ReadFile(hf, buf + got, chunk, &rd, NULL) || rd == 0) {
            free(buf);
            CloseHandle(hf);
            return false;
        }
        got += (size_t)rd;
    }
    CloseHandle(hf);
    if (medium == (uint8_t)'t') {
        (void)DeleteFileW(full_path);
    }
    *out_buf = buf;
    *out_len = got;
    return true;
#else
    char resolved[PATH_MAX];
    if (!realpath(clean, resolved)) return false;
    bool in_sandbox = false;
    const char* tmpdir = getenv("TMPDIR");
    const char* allowed[4] = {"/tmp", "/var/tmp", "/dev/shm", tmpdir};
    for (int i = 0; i < 4; ++i) {
        if (!allowed[i] || !allowed[i][0]) continue;
        char base[PATH_MAX];
        if (!realpath(allowed[i], base)) continue;
        size_t blen = strlen(base);
        while (blen > 1 && base[blen - 1] == '/') base[--blen] = '\0';
        if (strncmp(resolved, base, blen) == 0 && resolved[blen] == '/') {
            in_sandbox = true;
            break;
        }
    }
    if (!in_sandbox) return false;
    int flags = O_RDONLY;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    int fd = open(resolved, flags);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || (size_t)st.st_size > max_bytes) {
        close(fd);
        return false;
    }
    size_t sz = (size_t)st.st_size;
    uint8_t* buf = (uint8_t*)malloc(sz);
    if (!buf) { close(fd); return false; }
    size_t got = 0;
    while (got < sz) {
        ssize_t r = read(fd, buf + got, sz - got);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            free(buf);
            close(fd);
            return false;
        }
        got += (size_t)r;
    }
    close(fd);
    if (medium == (uint8_t)'t') {
        (void)unlink(resolved);
    }
    *out_buf = buf;
    *out_len = sz;
    return true;
#endif
}
