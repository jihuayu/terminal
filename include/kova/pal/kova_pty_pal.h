#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* 1 = Linux openpty, 2 = macOS openpty, 3 = Windows ConPTY */
typedef struct kova_pal_pty kova_pal_pty_t;
void* kova_pty_pal_calloc(size_t nmemb, size_t size);
void kova_pty_pal_free(void* ptr);
uint32_t kova_pal_pty_backend_kind(void);
kova_pal_pty_t* kova_pal_pty_spawn(const char* prog,
                                   const char* const* argv,
                                   uint16_t cols,
                                   uint16_t rows);
/* Spawns a persistent interactive shell (zsh/bash/fish/sh) in optional `cwd` with
 * automatic OSC 133/633/7 shell integration hook injection from `integration_dir`. */
kova_pal_pty_t* kova_pal_pty_spawn_shell_integrated(const char* shell_prog,
                                                    const char* cwd,
                                                    const char* integration_dir,
                                                    uint16_t cols,
                                                    uint16_t rows);
void kova_pal_pty_destroy(kova_pal_pty_t* pty);
/* Non-blocking: >0 bytes read, 0 would-block/empty, <0 EOF or error */
int64_t kova_pal_pty_read(kova_pal_pty_t* pty, uint8_t* out_buf, size_t max_len);
/* Non-blocking: >=0 bytes written, <0 fatal error */
int64_t kova_pal_pty_write(kova_pal_pty_t* pty, const uint8_t* buf, size_t len);
bool kova_pal_pty_resize(kova_pal_pty_t* pty, uint16_t cols, uint16_t rows);
bool kova_pal_pty_poll_exit(kova_pal_pty_t* pty, int32_t* out_exit_code);
bool kova_pal_pty_is_echo_enabled(const kova_pal_pty_t* pty);

#define KOVA_TTY_FLAG_ECHO   (1u << 0)
#define KOVA_TTY_FLAG_ICANON (1u << 1)
#define KOVA_TTY_FLAG_KNOWN  (1u << 2)
bool kova_pty_pal_query_tty_flags(const kova_pal_pty_t* pty, uint32_t* flags_out);
/* Copies the foreground process name (UTF-8, NUL-terminated when cap > 0) into `out_buf`.
 * Returns the number of bytes written (excluding NUL), or 0 if unavailable. */
size_t kova_pal_pty_foreground_process(const kova_pal_pty_t* pty, char* out_buf, size_t cap);
/* Registers a window handle to be woken via kova_win_wake(win) when PTY data/EOF arrives. */
void kova_pal_pty_set_wake_window(void* win_ptr);
/* Starts a zero-polling background watcher on the settings directory that calls kova_win_wake(win). */
bool kova_pal_pty_start_settings_watcher(const char* dir_path, void* win_ptr);
void kova_pal_pty_stop_settings_watcher(void);
#ifdef __cplusplus
}
#endif
