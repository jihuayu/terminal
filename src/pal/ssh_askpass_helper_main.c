#if defined(_WIN32) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "kova/pal/kova_ssh_askpass_pal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Tiny standalone OpenSSH SSH_ASKPASS helper binary (`kova-ssh-askpass`).
 * Invoked by system `ssh` when SSH_ASKPASS_REQUIRE=force is set.
 * Connects over local authenticated Named Pipe / Unix domain socket (0600),
 * writes the response to stdout only when allowed (never on HostKey tampering),
 * and immediately zeroes secret buffers before exit.
 */
int main(int argc, char** argv) {
    const char* endpoint = getenv("KOVA_SSH_ASKPASS_ENDPOINT");
    const char* token = getenv("KOVA_SSH_ASKPASS_TOKEN");
    if (!endpoint || !endpoint[0] || !token || !token[0]) {
        return 1;
    }
    const char* prompt = (argc > 1 && argv[1]) ? argv[1] : "";
    size_t prompt_len = strlen(prompt);

    char secret_buf[1025];
    memset(secret_buf, 0, sizeof(secret_buf));
    size_t secret_len = 0;

    int32_t decision = kova_pal_ssh_askpass_client_exchange(
        endpoint, token, prompt, prompt_len,
        secret_buf, sizeof(secret_buf), &secret_len);

    int exit_code = 1;
    if (decision == (int32_t)KOVA_SSH_ASKPASS_DECISION_ALLOW) {
        if (secret_len > 0) {
            (void)fwrite(secret_buf, 1, secret_len, stdout);
        }
        (void)fputc('\n', stdout);
        (void)fflush(stdout);
        exit_code = 0;
    }

    kova_pal_secure_zero(secret_buf, sizeof(secret_buf));
    return exit_code;
}
