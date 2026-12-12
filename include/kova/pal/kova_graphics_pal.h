#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Sandboxed OS transfer reader for Kitty Graphics medium='f' (file), 't' (temp file, unlinked),
 * and 's' (shared memory). Pure-Kova codec (x/terminal/core/png_zlib_codec.kova) handles all
 * RFC 1950/1951 zlib/DEFLATE and PNG decoding; this PAL contains OS syscalls only. */
bool kova_pal_read_sandboxed_transfer(
    uint8_t medium,
    const char* path_or_name,
    size_t name_len,
    size_t max_bytes,
    uint8_t** out_buf,
    size_t* out_len
);

void kova_pal_graphics_free(void* ptr);

/* Ensures Linux Fontconfig/Pango does not route bare ASCII Emoji-Keycap base characters
 * ('#', '*', '0'..'9') to color emoji fallback fonts (e.g. Noto Color Emoji) when present in a
 * monospace fallback chain, while preserving full color emoji rendering for real emoji codepoints
 * and ZWJ clusters. Thread-safe idempotent no-op on Windows and macOS. */
void kova_pal_ensure_mono_font_hygiene(void);

#ifdef __cplusplus
}
#endif
