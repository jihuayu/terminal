#pragma once

#include "kova/pal/kova_pty_pal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Structured interactive OpenSSH prompt classes (matches Pure-Kova SshAuthPromptKind) */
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

/* Callback invoked on the askpass IPC server thread when OpenSSH requests interactive input.
 * Return KOVA_SSH_ASKPASS_DECISION_ALLOW to supply `out_secret_buf[0..*out_secret_len]`,
 * or KOVA_SSH_ASKPASS_DECISION_DENY to reject/cancel.
 * Note: KOVA_SSH_PROMPT_HOST_KEY_TAMPERING is unconditionally hard-blocked by the bridge.
 */
typedef uint32_t (*kova_pal_ssh_askpass_cb_t)(
    uint32_t prompt_kind,
    const char* prompt_utf8,
    size_t prompt_len,
    char* out_secret_buf,
    size_t out_secret_cap,
    size_t* out_secret_len,
    void* user_data);

/* Cryptographic-grade buffer wipe (SecureZeroMemory on Windows, volatile byte wipe on POSIX). */
void kova_pal_secure_zero(void* ptr, size_t len);

/* Classify an OpenSSH prompt string into KOVA_SSH_PROMPT_*. Tampering is checked first. */
uint32_t kova_pal_ssh_classify_prompt(const char* prompt_utf8, size_t prompt_len);

/* Probe the system OpenSSH binary (`ssh -V`) without invoking a shell. */
bool kova_pal_ssh_probe_version(const char* ssh_bin_or_null, char* out_buf, size_t buf_cap);

/* Create/destroy a local one-shot authenticated IPC server (Win32 Named Pipe / POSIX AF_UNIX 0600). */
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

/* Client exchange used by kova-ssh-askpass helper and E2E tests.
 * Returns KOVA_SSH_ASKPASS_DECISION_ALLOW (1), DENY (0), HARD_BLOCKED (2), or <0 on error.
 */
int32_t kova_pal_ssh_askpass_client_exchange(
    const char* endpoint,
    const char* token,
    const char* prompt_utf8,
    size_t prompt_len,
    char* out_secret_buf,
    size_t out_secret_cap,
    size_t* out_secret_len);

/* Spawn real system `ssh` (or test child) over PTY PAL with scoped SSH_ASKPASS env injection. */
kova_pal_pty_t* kova_pal_ssh_pty_spawn(
    const char* prog,
    const char* const* argv,
    uint16_t cols,
    uint16_t rows,
    const char* askpass_bin,
    const char* askpass_endpoint,
    const char* askpass_token);

/* Read-only `~/.ssh/config` reader with cycle-safe `Include` expansion (max depth 8, visited set).
 * Returns total expanded byte count (or -1 on error / missing file).
 */
int64_t kova_pal_read_ssh_config_expanded(
    const char* config_path_or_null,
    char* out_buf,
    size_t buf_cap);

#ifdef __cplusplus
}
#endif
