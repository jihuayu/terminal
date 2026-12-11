#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Self-contained C11 RFC 1950 zlib / RFC 1951 deflate inflate with strict output byte cap. */
bool kova_pal_zlib_inflate(
    const uint8_t* src,
    size_t src_len,
    size_t max_out_bytes,
    uint8_t** out_buf,
    size_t* out_len
);

/* Self-contained C11 PNG -> straight RGBA8 decoder with dimension & byte-budget bomb guards. */
bool kova_pal_decode_png_rgba(
    const uint8_t* png,
    size_t png_len,
    uint32_t max_dim_px,
    size_t max_rgba_bytes,
    uint32_t* out_w,
    uint32_t* out_h,
    uint8_t** out_rgba,
    size_t* out_rgba_len
);

/* Sandboxed Kitty transfer reader for medium='f' (file), 't' (temp file, unlinked), 's' (shm).
 * Rejects path traversal, symlinks/reparse points, paths outside OS temp dir, and oversized inputs. */
bool kova_pal_read_sandboxed_transfer(
    uint8_t medium,
    const char* path_or_name,
    size_t name_len,
    size_t max_bytes,
    uint8_t** out_buf,
    size_t* out_len
);

void kova_pal_graphics_free(void* ptr);

#ifdef __cplusplus
}
#endif
