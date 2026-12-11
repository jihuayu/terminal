/* Thin C11 askpass callback trampoline & binary path accessors for Pure-Kova SSH E2E tests. */
#include "kova/pal/kova_ssh_askpass_pal.h"

extern uint32_t kova_test_ssh_askpass_cb(
    uint32_t prompt_kind,
    const char* prompt_utf8,
    size_t prompt_len,
    char* out_secret_buf,
    size_t out_secret_cap,
    size_t* out_secret_len,
    void* user_data);

kova_pal_ssh_askpass_server_t* kova_test_ssh_askpass_server_create(void* user_data) {
    return kova_pal_ssh_askpass_server_create(kova_test_ssh_askpass_cb, user_data);
}

const char* kova_test_ssh_askpass_helper_path(void) {
#ifdef KOVA_SSH_ASKPASS_HELPER
    return KOVA_SSH_ASKPASS_HELPER;
#else
    return "";
#endif
}

const char* kova_test_ssh_mock_child_path(void) {
#ifdef KOVA_SSH_MOCK_CHILD
    return KOVA_SSH_MOCK_CHILD;
#else
    return "";
#endif
}
