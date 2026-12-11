// Windows-only ConPTY test child for the Kova Terminal PTY actor tests.
//
// The POSIX tests drive `/bin/sh -c '...'` scripts using printf/read/stty over
// openpty(). Windows has no /bin/sh or termios, so this helper reproduces the
// same scripted interactions with Win32 console APIs while attached to the
// pseudoconsole created by kova_pty_actor_spawn():
//
//   hello : print a green "PTY_HELLO", read one line, print "GOT:<line> SIZE:<rows> <cols>"
//   dsr   : raw + no-echo input, print "HI\x1b[6n", read the 6-byte CPR reply and
//           print it with ESC replaced by '^'
//   shell : OSC 7 / OSC 133 / OSC 633 shell-integration prompt flow with a
//           no-echo password prompt and a final ?1049h fullscreen TUI
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

namespace {

HANDLE g_in = INVALID_HANDLE_VALUE;
HANDLE g_out = INVALID_HANDLE_VALUE;

void out(const std::string& s) {
    DWORD w = 0;
    (void)::WriteFile(g_out, s.data(), static_cast<DWORD>(s.size()), &w, nullptr);
}

// Cooked-mode line read (conhost handles echo / line editing like a tty would).
std::string read_line() {
    std::string line;
    char ch = 0;
    DWORD got = 0;
    while (::ReadFile(g_in, &ch, 1, &got, nullptr) && got == 1) {
        if (ch == '\n') break;
        if (ch != '\r') line.push_back(ch);
    }
    return line;
}

int mode_hello() {
    out("\x1b[32mPTY_HELLO\x1b[0m\r\n");
    const std::string line = read_line();
    CONSOLE_SCREEN_BUFFER_INFO info{};
    int rows = 0, cols = 0;
    if (::GetConsoleScreenBufferInfo(g_out, &info)) {
        rows = info.srWindow.Bottom - info.srWindow.Top + 1;
        cols = info.srWindow.Right - info.srWindow.Left + 1;
    }
    out("GOT:" + line + " SIZE:" + std::to_string(rows) + " " + std::to_string(cols) + "\r\n");
    return 0;
}

int mode_dsr() {
    // Equivalent of `stty -echo raw`: no echo, no line buffering, VT input sequences.
    (void)::SetConsoleMode(g_in, ENABLE_VIRTUAL_TERMINAL_INPUT);
    out("HI\x1b[6n");
    std::string reply;
    char ch = 0;
    DWORD got = 0;
    while (reply.size() < 6 && ::ReadFile(g_in, &ch, 1, &got, nullptr) && got == 1) {
        reply.push_back(ch == '\x1b' ? '^' : ch);
    }
    out(reply + "\r\n");
    return 0;
}

int mode_shell() {
    DWORD in_mode = 0;
    (void)::GetConsoleMode(g_in, &in_mode);
    out("\x1b]7;file://localhost/workspace/kova-ui\x07\x1b]133;A\x07$ \x1b]133;B\x07");
    const std::string cmd1 = read_line();
    out("\x1b]633;E;" + cmd1 + "\x07\x1b]133;C\x07OUT:" + cmd1 + "\r\n\x1b]133;D;0\x07");
    // Equivalent of `stty -echo` for the password prompt.
    (void)::SetConsoleMode(g_in, in_mode & ~static_cast<DWORD>(ENABLE_ECHO_INPUT));
    out("\x1b]133;A\x07Password: \x1b]133;B\x07");
    (void)read_line();
    (void)::SetConsoleMode(g_in, in_mode);
    out("\x1b]133;C\x07\x1b]133;D;42\x07\x1b[?1049hTUI");
    (void)read_line();
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    g_in = ::GetStdHandle(STD_INPUT_HANDLE);
    g_out = ::GetStdHandle(STD_OUTPUT_HANDLE);
    ::SetConsoleOutputCP(CP_UTF8);
    ::SetConsoleCP(CP_UTF8);
    DWORD out_mode = 0;
    if (::GetConsoleMode(g_out, &out_mode)) {
        (void)::SetConsoleMode(g_out, out_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING |
                                          DISABLE_NEWLINE_AUTO_RETURN);
    }
    const char* mode = argc > 1 ? argv[1] : "";
    if (std::strcmp(mode, "hello") == 0) return mode_hello();
    if (std::strcmp(mode, "dsr") == 0) return mode_dsr();
    if (std::strcmp(mode, "shell") == 0) return mode_shell();
    std::fprintf(stderr, "usage: %s hello|dsr|shell\n", argc > 0 ? argv[0] : "pty_test_child");
    return 2;
}
