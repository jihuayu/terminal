#if defined(_WIN32)
#include <stdbool.h>
#include <stdint.h>
bool kova_pty_pal_query_tty_flags(const void* raw, uint32_t* flags_out) {
    (void)raw;
    if (flags_out) *flags_out = 0u;
    return false;
}
bool kova_pal_pty_is_echo_enabled(const void* raw) {
    (void)raw;
    return false;
}
#else
#include <stdbool.h>
#include <stdint.h>
#include <termios.h>
struct kova_pty_prefix { int master_fd; };
bool kova_pty_pal_query_tty_flags(const void* raw, uint32_t* flags_out) {
    if (flags_out) *flags_out = 0u;
    if (!raw) return false;
    const struct kova_pty_prefix* pty = (const struct kova_pty_prefix*)raw;
    struct termios tio;
    if (tcgetattr(pty->master_fd, &tio) != 0) return false;
    uint32_t flags = 4u;
    if ((tio.c_lflag & ECHO) != 0) flags |= 1u;
    if ((tio.c_lflag & ICANON) != 0) flags |= 2u;
    if (flags_out) *flags_out = flags;
    return true;
}
bool kova_pal_pty_is_echo_enabled(const void* raw) {
    uint32_t flags = 0u;
    return kova_pty_pal_query_tty_flags(raw, &flags) && (flags & 1u) != 0u;
}
#endif
