#pragma once

#include "kova/pal/kova_pty_pal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Structured interactive OpenSSH prompt classes (classified in Pure Kova) */
#define KOVA_SSH_PROMPT_UNKNOWN 0u
#define KOVA_SSH_PROMPT_HOST_KEY_FIRST_TIME 1u
#define KOVA_SSH_PROMPT_HOST_KEY_TAMPERING 2u
#define KOVA_SSH_PROMPT_PASSWORD 3u
#define KOVA_SSH_PROMPT_PASSPHRASE 4u
#define KOVA_SSH_PROMPT_OTP_2FA 5u

/* Interactive askpass bridge decision codes */
#define KOVA_SSH_ASKPASS_DECISION_DENY 0u
#define KOVA_SSH_ASKPASS_DECISION_ALLOW 1u
#define KOVA_SSH_ASKPASS_DECISION_HARD_BLOCKED 2u

typedef struct kova_pal_ssh_askpass_server kova_pal_ssh_askpass_server_t;

typedef uint32_t (*kova_pal_ssh_askpass_cb_t)(
    uint32_t prompt_kind,
    const char* prompt_utf8,
    size_t prompt_len,
    char* out_secret_buf,
    size_t out_secret_cap,
    size_t* out_secret_len,
    void* user_data);

/* Thin C11 OS syscall primitives */
void kova_pal_secure_zero(void* ptr, size_t len);
void kova_pal_ssh_sleep_ms(uint32_t ms);
size_t kova_pal_ssh_get_home_dir(char* out_buf, size_t buf_cap);
bool kova_pal_ssh_canonical_path(const char* in_path, char* out_buf, size_t buf_cap);
int64_t kova_pal_ssh_read_file_ro(const char* path, char* out_buf, size_t buf_cap);
int64_t kova_pal_ssh_list_dir(const char* dir_path, char* out_newlines, size_t buf_cap);

/* Local authenticated IPC server & client (Win32 Named Pipe / POSIX AF_UNIX 0600) */
kova_pal_ssh_askpass_server_t* kova_pal_ssh_askpass_server_create(
    kova_pal_ssh_askpass_cb_t cb,
    void* user_data);
void kova_pal_ssh_askpass_server_destroy(kova_pal_ssh_askpass_server_t* srv);
const char* kova_pal_ssh_askpass_server_endpoint(const kova_pal_ssh_askpass_server_t* srv);
const char* kova_pal_ssh_askpass_server_token(const kova_pal_ssh_askpass_server_t* srv);
uint32_t kova_pal_ssh_askpass_server_handled_count(const kova_pal_ssh_askpass_server_t* srv);
uint32_t kova_pal_ssh_askpass_server_hard_blocked_count(const kova_pal_ssh_askpass_server_t* srv);
uint32_t kova_pal_ssh_askpass_server_secrets_zeroed_count(const kova_pal_ssh_askpass_server_t* srv);
uint32_t kova_pal_ssh_askpass_server_rejected_token_count(const kova_pal_ssh_askpass_server_t* srv);

int32_t kova_pal_ssh_askpass_client_exchange(
    const char* endpoint,
    const char* token,
    const char* prompt_utf8,
    size_t prompt_len,
    char* out_secret_buf,
    size_t out_secret_cap,
    size_t* out_secret_len);

kova_pal_pty_t* kova_pal_ssh_pty_spawn(
    const char* prog,
    const char* const* argv,
    uint16_t cols,
    uint16_t rows,
    const char* askpass_bin,
    const char* askpass_endpoint,
    const char* askpass_token);

/* Exported by Pure Kova (`x/terminal/ffi/c_abi_exports.kova`) */
uint32_t kova_pal_ssh_classify_prompt(const char* prompt_utf8, size_t prompt_len);
bool kova_pal_ssh_probe_version(const char* ssh_bin_or_null, char* out_buf, size_t buf_cap);
int64_t kova_pal_read_ssh_config_expanded(const char* config_path_or_null, char* out_buf, size_t buf_cap);

#ifdef __cplusplus
}
#endif
