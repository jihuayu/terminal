#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* TERMINA-20: Ultra-Thin Single-User OS IPC Syscall PAL (<= 350 LOC C11)     */
/* All KMUX v1 framing, CRC-32, token codecs & daemon logic live in Pure Kova */
/* ========================================================================== */

typedef struct kova_mux_ipc_server kova_mux_ipc_server_t;
typedef struct kova_mux_ipc_conn kova_mux_ipc_conn_t;

uint32_t kova_pal_mux_current_uid(void);
uint32_t kova_pal_mux_current_pid(void);
uint64_t kova_pal_mux_monotonic_ms(void);
void kova_pal_mux_sleep_ms(uint32_t ms);

/* Fills out_buf[0..len) from OS CSPRNG (BCryptGenRandom / /dev/urandom). */
bool kova_pal_mux_random_bytes(uint8_t* out_buf, size_t len);

/* Copies env var UTF-8 value into out_buf (NUL-terminated); returns byte length (0 if unset). */
size_t kova_pal_mux_getenv(const char* name, char* out_buf, size_t buf_cap);
bool kova_pal_mux_setenv(const char* name, const char* value);

/* Single-user 0600 file helpers for capability token persistence. */
bool kova_pal_mux_write_secret_file(const char* path, const uint8_t* data, size_t len);
int64_t kova_pal_mux_read_secret_file(const char* path, uint8_t* out_buf, size_t buf_cap);
void kova_pal_mux_unlink_file(const char* path);

/* Hardened single-user local listener:
 * - Win32: Named Pipe with FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_REJECT_REMOTE_CLIENTS,
 *          and explicit current-user TokenUser SID-only DACL.
 * - POSIX: 0700 parent dir + atomic umask(0077) 0600 AF_UNIX socket. */
kova_mux_ipc_server_t* kova_pal_mux_server_listen(const char* endpoint);
void kova_pal_mux_server_destroy(kova_mux_ipc_server_t* srv);

/* Accepts a peer up to timeout_ms, enforcing SO_PEERCRED / getpeereid() / GetNamedPipeClientProcessId(). */
kova_mux_ipc_conn_t* kova_pal_mux_server_accept(kova_mux_ipc_server_t* srv,
                                                uint32_t timeout_ms,
                                                uint32_t* out_peer_uid,
                                                uint32_t* out_peer_pid);

kova_mux_ipc_conn_t* kova_pal_mux_client_connect(const char* endpoint, uint32_t timeout_ms);
kova_mux_ipc_conn_t* kova_pal_mux_wrap_stdio(void);
kova_mux_ipc_conn_t* kova_pal_mux_wrap_os_pipes(uintptr_t in_h_or_fd, uintptr_t out_h_or_fd);
void kova_pal_mux_conn_close(kova_mux_ipc_conn_t* conn);
bool kova_pal_mux_conn_is_alive(const kova_mux_ipc_conn_t* conn);

/* 1 = readable/EOF, 0 = timeout, -1 = broken pipe/error */
int32_t kova_pal_mux_conn_poll_readable(kova_mux_ipc_conn_t* conn, uint32_t timeout_ms);
bool kova_pal_mux_conn_write_all(kova_mux_ipc_conn_t* conn, const uint8_t* data, size_t len);
bool kova_pal_mux_conn_read_exact(kova_mux_ipc_conn_t* conn,
                                  uint8_t* out_buf,
                                  size_t len,
                                  uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
