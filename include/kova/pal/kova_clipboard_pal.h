#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* 0 = memory fallback, 1 = Linux (wl-copy/xclip), 2 = macOS (pbcopy), 3 = Win32 */
uint32_t kova_pal_clipboard_backend_kind(void);
bool kova_pal_clipboard_set_utf8(const uint8_t* utf8, size_t len);
/* Returns full byte length (>= 0) on success (copies up to buf_cap bytes), or < 0 on error. */
int64_t kova_pal_clipboard_get_utf8(uint8_t* out_buf, size_t buf_cap);
#ifdef __cplusplus
}
#endif
