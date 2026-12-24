cmake_minimum_required(VERSION 3.20)
project(kova-terminal LANGUAGES C CXX)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
    set(CMAKE_OBJCXX_EXTENSIONS OFF)
endif()

# Locate kova-pl/ui public package.
set(KOVA_UI_DIR "" CACHE PATH "Path to a local checkout of kova-pl/ui")
if(NOT KOVA_UI_DIR AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/deps/kova-ui/include/kova/ffi/kova_app_infra_abi.h")
    set(KOVA_UI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps/kova-ui")
elseif(NOT KOVA_UI_DIR AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../kova-ui/include/kova/ffi/kova_app_infra_abi.h")
    set(KOVA_UI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../kova-ui")
endif()

if(NOT KOVA_UI_DIR OR NOT EXISTS "${KOVA_UI_DIR}/include/kova/ffi/kova_app_infra_abi.h")
    message(FATAL_ERROR
        "Could not locate kova-pl/ui public package (include/kova/ffi/kova_app_infra_abi.h). "
        "Clone https://github.com/kova-pl/ui into deps/kova-ui or pass -DKOVA_UI_DIR=/path/to/kova-ui.")
endif()
get_filename_component(KOVA_UI_DIR "${KOVA_UI_DIR}" ABSOLUTE)

# Resolve Kova compiler binary for compiling Pure-Kova terminal engine & standalone CLI.
set(KOVA_TERMINAL_KOVA_BIN "" CACHE FILEPATH "Path to the kova compiler executable")
if(NOT KOVA_TERMINAL_KOVA_BIN)
    if(KOVA_UI_KOVA_BIN AND EXISTS "${KOVA_UI_KOVA_BIN}")
        set(KOVA_TERMINAL_KOVA_BIN "${KOVA_UI_KOVA_BIN}")
    elseif(DEFINED KOVA_SDK_DIR AND EXISTS "${KOVA_SDK_DIR}/bin/kova${CMAKE_EXECUTABLE_SUFFIX}")
        set(KOVA_TERMINAL_KOVA_BIN "${KOVA_SDK_DIR}/bin/kova${CMAKE_EXECUTABLE_SUFFIX}")
    elseif(NOT "$ENV{KOVA_SDK_DIR}" STREQUAL "" AND EXISTS "$ENV{KOVA_SDK_DIR}/bin/kova${CMAKE_EXECUTABLE_SUFFIX}")
        set(KOVA_TERMINAL_KOVA_BIN "$ENV{KOVA_SDK_DIR}/bin/kova${CMAKE_EXECUTABLE_SUFFIX}")
    else()
        find_program(KOVA_TERMINAL_KOVA_BIN NAMES kova)
    endif()
endif()
if(NOT KOVA_TERMINAL_KOVA_BIN)
    message(FATAL_ERROR "kova compiler not found. Pass -DKOVA_TERMINAL_KOVA_BIN=/path/to/kova or -DKOVA_SDK_DIR=/path/to/kova-sdk.")
endif()
if(NOT KOVA_UI_KOVA_BIN)
    set(KOVA_UI_KOVA_BIN "${KOVA_TERMINAL_KOVA_BIN}" CACHE FILEPATH "" FORCE)
endif()

# Ensure mod.kova path dependency deps/kova-ui is linked during configure.
file(MAKE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/deps")
function(_kova_terminal_link_dir _target _link)
    if(EXISTS "${_link}")
        return()
    endif()
    if(WIN32)
        file(TO_NATIVE_PATH "${_target}" _native_target)
        file(TO_NATIVE_PATH "${_link}" _native_link)
        execute_process(
            COMMAND cmd /c mklink /J "${_native_link}" "${_native_target}"
            RESULT_VARIABLE _jres
            OUTPUT_QUIET ERROR_QUIET
        )
        if(NOT _jres EQUAL 0)
            file(CREATE_LINK "${_target}" "${_link}" SYMBOLIC)
        endif()
    else()
        file(CREATE_LINK "${_target}" "${_link}" SYMBOLIC)
    endif()
endfunction()
_kova_terminal_link_dir("${KOVA_UI_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/deps/kova-ui")
foreach(_package ui infra pal dev app)
    _kova_terminal_link_dir("${KOVA_UI_DIR}/x/${_package}" "${CMAKE_CURRENT_SOURCE_DIR}/x/${_package}")
endforeach()

option(KOVA_TERMINAL_ENABLE_OBS "Enable lightweight Kova observability" ON)
if(KOVA_TERMINAL_ENABLE_OBS)
    set(KOVA_TERMINAL_OBS_FLAG --obs=lite)
else()
    set(KOVA_TERMINAL_OBS_FLAG --obs=off)
endif()

option(
    KOVA_TERMINAL_ENABLE_DESKTOP_HOST
    "Build the macOS desktop host (NSWindow/Canvas surface)"
    OFF
)

# Only the mux embeds a Kova object in a native executable. Resolve the
# matching runtime directly from the compiler, including source-tree builds.
execute_process(
    COMMAND "${KOVA_TERMINAL_KOVA_BIN}" print-link-args --help
    RESULT_VARIABLE kova_print_link_args_help_result
    OUTPUT_VARIABLE kova_print_link_args_help_output
    ERROR_VARIABLE kova_print_link_args_help_error
)
if(NOT "${kova_print_link_args_help_result}" STREQUAL "0")
    message(FATAL_ERROR
        "kova print-link-args is unavailable (result: ${kova_print_link_args_help_result}). "
        "This project requires kova nightly 0.5.0, which provides the print-link-args subcommand. "
        "Install the required kova nightly or pass -DKOVA_TERMINAL_KOVA_BIN=/path/to/kova.\n"
        "${kova_print_link_args_help_error}${kova_print_link_args_help_output}"
    )
endif()
execute_process(
    COMMAND "${KOVA_TERMINAL_KOVA_BIN}" print-link-args --emit-obj-runtime --json
    RESULT_VARIABLE kova_print_link_args_result
    OUTPUT_VARIABLE runtime_json
    ERROR_VARIABLE kova_print_link_args_error
)
if(NOT "${kova_print_link_args_result}" STREQUAL "0")
    message(FATAL_ERROR
        "kova print-link-args --emit-obj-runtime --json failed (result: ${kova_print_link_args_result}). "
        "This project requires kova nightly 0.5.0 with a working print-link-args subcommand.\n"
        "${kova_print_link_args_error}"
    )
endif()
string(JSON runtime_count LENGTH "${runtime_json}" args)
math(EXPR runtime_last "${runtime_count} - 1")
foreach(index RANGE ${runtime_last})
    string(JSON arg GET "${runtime_json}" args ${index})
    list(APPEND terminal_runtime "${arg}")
endforeach()

# Terminal-specific PTY, SSH askpass and mux IPC adapters.
add_library(kova_terminal_pal STATIC
    src/pal/pty_pal_posix.c
    src/pal/pty_pal_win32.c
    src/pal/ssh_askpass_pal.c
    src/pal/mux_ipc_pal.c
    "${KOVA_UI_DIR}/src/pal/sys_pal.c"
)
target_include_directories(kova_terminal_pal PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${KOVA_UI_DIR}/include"
)
set_target_properties(kova_terminal_pal PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(kova_terminal_pal PUBLIC Threads::Threads)
    if(NOT APPLE)
        target_link_libraries(kova_terminal_pal PUBLIC util rt)
        # Prevent Ubuntu/GCC default _FORTIFY_SOURCE from emitting glibc-only __*_chk
        # symbols into static PAL archives linked by `kova test --sanitize=mem`.
        target_compile_options(kova_terminal_pal PRIVATE -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0)
    endif()
elseif(WIN32)
    # kova_terminal_pal is linked into the standalone Pure-Kova CLI (`kova build`, static CRT).
    set_target_properties(kova_terminal_pal PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(kova_terminal_pal PRIVATE /experimental:c11atomics)
    endif()
endif()

# Layer 4 rendering & text shaping delegated 100% to kova-pl/ui's `src/pal/`
# (`kova_pal_draw_mono_grid_rgba_scroll`, `kova_pal_render_tape_replay_rgba`,
#  `kova_pal_measure_canvas_text`, `kova_pal_shape_paragraph`), plus the thin
# window/IOSurface/IME event shell.
set(KOVA_RENDER_PAL_LINK_ARGS)
if(APPLE)
    add_library(kova_terminal_render_pal STATIC
        "${KOVA_UI_DIR}/src/pal/render_pal.cpp"
        "${KOVA_UI_DIR}/src/pal/render_pal_cg.mm"
        "${KOVA_UI_DIR}/src/pal/text_pal_coretext.mm"
        "${KOVA_UI_DIR}/src/ui_host/apple_common/apple_common.mm"
        "${KOVA_UI_DIR}/src/ui_host/macos/macos_host.mm"
        src/pal/window_shell_macos.mm
    )
    set_source_files_properties(
        "${KOVA_UI_DIR}/src/pal/render_pal_cg.mm"
        "${KOVA_UI_DIR}/src/pal/text_pal_coretext.mm"
        "${KOVA_UI_DIR}/src/ui_host/apple_common/apple_common.mm"
        "${KOVA_UI_DIR}/src/ui_host/macos/macos_host.mm"
        src/pal/window_shell_macos.mm
        PROPERTIES COMPILE_OPTIONS "-fobjc-arc"
    )
    target_compile_definitions(kova_terminal_render_pal PRIVATE KOVA_UI_HAS_WEBP=0)
    target_include_directories(kova_terminal_render_pal PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${KOVA_UI_DIR}/include"
        "${KOVA_UI_DIR}/src/pal"
        "${KOVA_UI_DIR}/src/ui_host/macos"
    )
    target_link_libraries(kova_terminal_render_pal PUBLIC
        "-framework Cocoa"
        "-framework Foundation"
        "-framework CoreGraphics"
        "-framework CoreText"
        "-framework ImageIO"
        "-framework QuartzCore"
        "-framework IOSurface"
        "-framework UniformTypeIdentifiers"
    )

    # Compile kova-pl/ui's pure-Kova scene_core & host_abi C ABI objects required by MacOsNativeHost.
    set(KOVA_TERMINAL_SCENE_CORE_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kova_scene_core${CMAKE_C_OUTPUT_EXTENSION}")
    add_custom_command(
        OUTPUT "${KOVA_TERMINAL_SCENE_CORE_OBJ}"
        COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache-scene"
            "${KOVA_TERMINAL_KOVA_BIN}" build
            "${KOVA_UI_DIR}/x/infra/compositor/scene_core.kova"
            --emit-obj --export-only --release ${KOVA_TERMINAL_OBS_FLAG}
            -o "${KOVA_TERMINAL_SCENE_CORE_OBJ}"
        DEPENDS "${KOVA_UI_DIR}/x/infra/compositor/scene_core.kova"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM
    )
    set(KOVA_TERMINAL_HOST_ABI_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kova_host_abi_exports${CMAKE_C_OUTPUT_EXTENSION}")
    add_custom_command(
        OUTPUT "${KOVA_TERMINAL_HOST_ABI_OBJ}"
        COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache-hostabi"
            "${KOVA_TERMINAL_KOVA_BIN}" build
            "${KOVA_UI_DIR}/x/ui/ffi/host_abi_exports.kova"
            --emit-obj --export-only --release ${KOVA_TERMINAL_OBS_FLAG}
            -o "${KOVA_TERMINAL_HOST_ABI_OBJ}"
        DEPENDS "${KOVA_UI_DIR}/x/ui/ffi/host_abi_exports.kova"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM
    )
    add_custom_target(kova_terminal_scene_core ALL DEPENDS
        "${KOVA_TERMINAL_SCENE_CORE_OBJ}"
        "${KOVA_TERMINAL_HOST_ABI_OBJ}"
    )

    set(KOVA_RENDER_PAL_LINK_ARGS
        "--link-lib=$<TARGET_FILE:kova_terminal_render_pal>"
        "--link-lib=${KOVA_TERMINAL_SCENE_CORE_OBJ}"
        "--link-lib=${KOVA_TERMINAL_HOST_ABI_OBJ}"
        "--link-lib=$<TARGET_FILE:kova_terminal_pal>"
        "--link-lib=-lc++"
        "--link-lib=-framework" "--link-lib=Cocoa"
        "--link-lib=-framework" "--link-lib=Foundation"
        "--link-lib=-framework" "--link-lib=CoreGraphics"
        "--link-lib=-framework" "--link-lib=CoreText"
        "--link-lib=-framework" "--link-lib=ImageIO"
        "--link-lib=-framework" "--link-lib=QuartzCore"
        "--link-lib=-framework" "--link-lib=IOSurface"
        "--link-lib=-framework" "--link-lib=UniformTypeIdentifiers"
    )
elseif(UNIX)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(KOVA_PANGOCAIRO REQUIRED IMPORTED_TARGET pangocairo>=1.44)
    pkg_check_modules(KOVA_HARFBUZZ QUIET harfbuzz)
    find_package(PNG REQUIRED)
    add_library(kova_terminal_render_pal STATIC
        "${KOVA_UI_DIR}/src/pal/render_pal.cpp"
        "${KOVA_UI_DIR}/src/pal/render_pal_cairo.cpp"
        "${KOVA_UI_DIR}/src/pal/text_pal_pango.cpp"
        src/pal/window_shell_stub.c
    )
    target_compile_definitions(kova_terminal_render_pal PRIVATE KOVA_UI_HAS_WEBP=0)
    target_include_directories(kova_terminal_render_pal PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${KOVA_UI_DIR}/include"
        "${KOVA_UI_DIR}/src/pal"
    )
    target_link_libraries(kova_terminal_render_pal PUBLIC PkgConfig::KOVA_PANGOCAIRO PNG::PNG)

    # Compile kova-pl/ui's pure-Kova UAX Unicode C ABI object required by text_pal_pango.cpp on Linux.
    set(KOVA_TERMINAL_UAX_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kova_uax_exports${CMAKE_C_OUTPUT_EXTENSION}")
    add_custom_command(
        OUTPUT "${KOVA_TERMINAL_UAX_OBJ}"
        COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache-uax"
            "${KOVA_TERMINAL_KOVA_BIN}" build
            "${KOVA_UI_DIR}/x/infra/text/unicode_exports.kova"
            --emit-obj --export-only --release ${KOVA_TERMINAL_OBS_FLAG}
            -o "${KOVA_TERMINAL_UAX_OBJ}"
        DEPENDS "${KOVA_UI_DIR}/x/infra/text/unicode_exports.kova"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM
    )
    add_custom_target(kova_terminal_uax_exports ALL DEPENDS "${KOVA_TERMINAL_UAX_OBJ}")

    set(KOVA_RENDER_PAL_LINK_ARGS
        "--link-lib=$<TARGET_FILE:kova_terminal_render_pal>"
        "--link-lib=${KOVA_TERMINAL_UAX_OBJ}"
        "--link-lib=$<TARGET_FILE:kova_terminal_pal>"
        "--link-lib=-lstdc++"
        "--link-lib=-lpng"
        "--link-lib=-lz"
        "--link-lib=-lutil"
        "--link-lib=-lm"
    )
    foreach(_pl IN LISTS KOVA_PANGOCAIRO_LDFLAGS)
        list(APPEND KOVA_RENDER_PAL_LINK_ARGS "--link-lib=${_pl}")
    endforeach()
    if(KOVA_HARFBUZZ_FOUND)
        foreach(_hb IN LISTS KOVA_HARFBUZZ_LDFLAGS)
            list(APPEND KOVA_RENDER_PAL_LINK_ARGS "--link-lib=${_hb}")
        endforeach()
    else()
        list(APPEND KOVA_RENDER_PAL_LINK_ARGS "--link-lib=-lharfbuzz")
    endif()
else()
    add_library(kova_terminal_render_pal STATIC
        "${KOVA_UI_DIR}/src/pal/render_pal.cpp"
        "${KOVA_UI_DIR}/src/pal/render_pal_d2d.cpp"
        "${KOVA_UI_DIR}/src/pal/text_pal_dwrite.cpp"
        src/pal/window_shell_stub.c
    )
    target_compile_definitions(kova_terminal_render_pal PRIVATE KOVA_UI_HAS_WEBP=0 KOVA_UI_CANVAS_D2D=1)
    set_target_properties(kova_terminal_render_pal PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
    if(MSVC)
        target_compile_options(kova_terminal_render_pal PRIVATE /utf-8)
    endif()
    target_include_directories(kova_terminal_render_pal PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${KOVA_UI_DIR}/include"
        "${KOVA_UI_DIR}/src/pal"
    )
    target_link_libraries(kova_terminal_render_pal PUBLIC d2d1 dwrite windowscodecs ole32 user32 gdi32)
    set(KOVA_RENDER_PAL_LINK_ARGS
        "--link-lib=$<TARGET_FILE:kova_terminal_render_pal>"
        "--link-lib=$<TARGET_FILE:kova_terminal_pal>"
        "--link-lib=d2d1.lib"
        "--link-lib=dwrite.lib"
        "--link-lib=windowscodecs.lib"
        "--link-lib=ole32.lib"
        "--link-lib=user32.lib"
        "--link-lib=gdi32.lib"
    )
endif()
set_target_properties(kova_terminal_render_pal PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Each application compiles its own Kova imports.
add_library(kova_terminal INTERFACE)
target_link_libraries(kova_terminal INTERFACE kova_terminal_pal ${terminal_runtime})

file(GLOB_RECURSE KOVA_TERMINAL_PURE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/x/terminal/*.kova"
)
# Standalone v2 commands compile the public UI modules directly.
function(terminal_kova_command target output source)
    set(binary "${CMAKE_CURRENT_BINARY_DIR}/${output}${CMAKE_EXECUTABLE_SUFFIX}")
    set(kova_link_args ${ARGN})
    add_custom_command(
        OUTPUT "${binary}"
        COMMAND "${KOVA_TERMINAL_KOVA_BIN}" build "${source}"
            --release ${KOVA_TERMINAL_OBS_FLAG} ${kova_link_args} -o "${binary}"
        DEPENDS "${source}" cmd/kova_terminal/standalone.kova ${KOVA_TERMINAL_PURE_SOURCES}
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM
    )
    add_custom_target(${target} ALL DEPENDS "${binary}")
    set(${target}_BIN "${binary}" PARENT_SCOPE)
endfunction()
set(KOVA_TERMINAL_ECHO_PAL_C "${CMAKE_CURRENT_BINARY_DIR}/terminal_echo_pal.c")
file(WRITE "${KOVA_TERMINAL_ECHO_PAL_C}" [=[
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <stdbool.h>
#include <stdint.h>
#include "kova/pal/kova_pty_pal.h"
bool kova_pal_pty_is_echo_enabled(const void* raw) {
    uint32_t flags = 0u;
    return raw != NULL &&
        kova_pty_pal_query_tty_flags((const kova_pal_pty_t*)raw, &flags) &&
        (flags & KOVA_TTY_FLAG_ECHO) != 0u;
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
]=])
add_library(kova_terminal_echo_pal STATIC "${KOVA_TERMINAL_ECHO_PAL_C}")
target_include_directories(kova_terminal_echo_pal PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
if(WIN32)
    # On Windows, kova_terminal_pal already defines kova_pal_pty_is_echo_enabled (avoid LNK2005).
    set(KOVA_TERMINAL_CLI_ECHO_LINK_ARGS
        "--link-lib=$<TARGET_FILE:kova_terminal_pal>"
    )
else()
    set(KOVA_TERMINAL_CLI_ECHO_LINK_ARGS
        "--link-lib=$<TARGET_FILE:kova_terminal_echo_pal>"
    )
endif()
add_library(kova_terminal_ssh_e01_shim STATIC tests/ssh/ssh_e01_cb_shim.c)
target_include_directories(kova_terminal_ssh_e01_shim PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(kova_terminal_ssh_e01_shim PRIVATE kova_terminal_pal)
set(KOVA_TERMINAL_SSH_E01_STUB_C "${CMAKE_CURRENT_BINARY_DIR}/terminal_ssh_e01_stubs.c")
file(WRITE "${KOVA_TERMINAL_SSH_E01_STUB_C}" [=[
void kova_pty_actor_destroy(void) {}
void kova_pty_actor_has_exited(void) {}
void kova_pty_actor_pump(void) {}
void kova_pty_actor_resize(void) {}
void kova_pty_actor_vt_session(void) {}
void kova_ssh_classify_askpass_prompt(void) {}
void kova_ssh_config_discover_file(void) {}
void kova_ssh_format_interactive_command(void) {}
void kova_ssh_is_host_key_tampering_blocked(void) {}
void kova_ssh_probe_system_version(void) {}
void kova_ssh_pty_actor_spawn_interactive(void) {}
void kova_ssh_secure_zero(void) {}
void kova_vt_recorder_create(void) {}
void kova_vt_recorder_destroy(void) {}
void kova_vt_recorder_export_jsonl(void) {}
void kova_vt_recorder_record(void) {}
void kova_vt_recorder_set_enabled(void) {}
void kova_vt_session_read_row(void) {}
void kova_vt_session_read_scrollback_row(void) {}
void kova_vt_session_scrollback_stats(void) {}
void kova_vt_session_shell_phase(void) {}
void kova_vt_session_snapshot_state(void) {}
void kova_vt_snapshot_serialize(void) {}
]=])
add_library(kova_terminal_ssh_e01_stubs STATIC "${KOVA_TERMINAL_SSH_E01_STUB_C}")
set(KOVA_TERMINAL_MUX_TEST_STUB_C "${CMAKE_CURRENT_BINARY_DIR}/terminal_mux_test_stubs.c")
file(WRITE "${KOVA_TERMINAL_MUX_TEST_STUB_C}" [=[
void kova_pal_pty_destroy(void* pty) { (void)pty; }
]=])
add_library(kova_terminal_mux_test_stubs STATIC "${KOVA_TERMINAL_MUX_TEST_STUB_C}")
terminal_kova_command(kova_terminal_cli kova-terminal cmd/kova_terminal/main.kova
    ${KOVA_TERMINAL_CLI_ECHO_LINK_ARGS})
if(WIN32)
    add_dependencies(kova_terminal_cli kova_terminal_pal)
else()
    add_dependencies(kova_terminal_cli kova_terminal_echo_pal)
endif()

terminal_kova_command(kova_terminal_desktop kova-terminal-desktop cmd/kova_terminal/desktop_main.kova
    ${KOVA_RENDER_PAL_LINK_ARGS}
)
add_dependencies(kova_terminal_desktop kova_terminal_render_pal kova_terminal_pal)
if(APPLE)
    add_dependencies(kova_terminal_desktop kova_terminal_scene_core)
elseif(UNIX)
    add_dependencies(kova_terminal_desktop kova_terminal_uax_exports)
endif()

terminal_kova_command(kova_terminal_perf_bench kova-terminal-perf-bench tests/bench_terminal_v2_perf.kova
    ${KOVA_RENDER_PAL_LINK_ARGS}
)
add_dependencies(kova_terminal_perf_bench kova_terminal_render_pal kova_terminal_pal)
if(APPLE)
    add_dependencies(kova_terminal_perf_bench kova_terminal_scene_core)
elseif(UNIX)
    add_dependencies(kova_terminal_perf_bench kova_terminal_uax_exports)
endif()

# 3b. Standalone OpenSSH SSH_ASKPASS IPC helper binary (TERMINA-18).
add_executable(kova_ssh_askpass_helper src/pal/ssh_askpass_helper_main.c)
set_target_properties(kova_ssh_askpass_helper PROPERTIES OUTPUT_NAME "kova-ssh-askpass")
target_link_libraries(kova_ssh_askpass_helper PRIVATE kova_terminal_pal)
if(WIN32)
    set_target_properties(kova_ssh_askpass_helper PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()

# 3c. Pure-Kova Local & Remote-Stdio Session Persistence Mux Daemon (`kova-terminal-mux`, TERMINA-20).
set(KOVA_TERMINAL_MUX_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_mux_app${CMAKE_C_OUTPUT_EXTENSION}")
add_custom_command(
    OUTPUT "${KOVA_TERMINAL_MUX_OBJ}"
    COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache"
        "${KOVA_TERMINAL_KOVA_BIN}" build
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal_mux/main.kova"
        --emit-obj --export-only --release ${KOVA_TERMINAL_OBS_FLAG}
        "--link-lib=$<TARGET_FILE:kova_terminal_pal>"
        -o "${KOVA_TERMINAL_MUX_OBJ}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal_mux/main.kova"
        ${KOVA_TERMINAL_PURE_SOURCES}
        kova_terminal_pal
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM
)
set_source_files_properties("${KOVA_TERMINAL_MUX_OBJ}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

add_executable(kova_terminal_mux
    cmd/kova_terminal_mux/entry_pal.c
    "${KOVA_TERMINAL_MUX_OBJ}"
)
set_target_properties(kova_terminal_mux PROPERTIES OUTPUT_NAME "kova-terminal-mux")
target_link_libraries(kova_terminal_mux PRIVATE kova_terminal)

terminal_kova_command(kova_terminal_visual_report kova-terminal-visual-report cmd/kova_terminal_report/main.kova
    ${KOVA_TERMINAL_CLI_ECHO_LINK_ARGS})
if(WIN32)
    add_dependencies(kova_terminal_visual_report kova_terminal_pal)
else()
    add_dependencies(kova_terminal_visual_report kova_terminal_echo_pal)
endif()

option(
    KOVA_TERMINAL_ENABLE_DOCKER_TUI_TESTS
    "Register manual Docker Linux TUI visual tests in CTest (requires running Docker daemon)"
    OFF
)

include(CTest)
if(BUILD_TESTING)
    foreach(suite IN ITEMS
        dev_isolation core_vt core_obs mux_ssh_lens
        surface_ui app_workbench dev_hotreload e2e_pipeline
    )
        set(KOVA_TERMINAL_V2_TEST_LINK_ARGS)
        if(suite STREQUAL "mux_ssh_lens")
            set(KOVA_TERMINAL_V2_TEST_LINK_ARGS
                "--link-lib=$<TARGET_FILE:kova_terminal_mux_test_stubs>")
        endif()
        add_test(
            NAME kova_terminal_v2_${suite}
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            COMMAND "${KOVA_TERMINAL_KOVA_BIN}" test --sanitize=mem
                ${KOVA_TERMINAL_V2_TEST_LINK_ARGS}
                "tests/test_terminal_v2_${suite}.kova"
        )
        set_tests_properties(kova_terminal_v2_${suite} PROPERTIES TIMEOUT 300 LABELS "v2")
    endforeach()
    add_test(
        NAME kova_terminal_ssh_e01_cabi
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMAND "${KOVA_TERMINAL_KOVA_BIN}" test --sanitize=mem
            --link-lib=$<TARGET_FILE:kova_terminal_ssh_e01_shim>
            --link-lib=$<TARGET_FILE:kova_terminal_ssh_e01_stubs>
            --link-lib=$<TARGET_FILE:kova_terminal_pal>
            "tests/ssh/test_ssh_e01_cabi.kova"
    )
    add_dependencies(kova_terminal_ssh_e01_shim kova_terminal_pal)
    add_dependencies(kova_terminal_ssh_e01_stubs kova_terminal_pal)
    set_tests_properties(kova_terminal_ssh_e01_cabi PROPERTIES
        TIMEOUT 300 LABELS "ssh;transport;recording"
    )
    set_tests_properties(kova_terminal_v2_e2e_pipeline PROPERTIES
        LABELS "v2;transport;scrollback;recording"
    )
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME kova_terminal_layers
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_terminal_layers.py")
    endif()

    set(KOVA_COMMAND_EDITOR_PAL_LINK_ARGS "--link-lib=$<TARGET_FILE:kova_terminal_pal>")
    if(UNIX AND NOT APPLE)
        list(APPEND KOVA_COMMAND_EDITOR_PAL_LINK_ARGS "--link-lib=-lutil")
    endif()
    add_test(
        NAME kova_terminal_v2_command_editor
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMAND "${KOVA_TERMINAL_KOVA_BIN}" test --sanitize=mem
            ${KOVA_COMMAND_EDITOR_PAL_LINK_ARGS}
            "tests/test_terminal_v2_command_editor.kova"
    )
    set_tests_properties(kova_terminal_v2_command_editor PROPERTIES TIMEOUT 300 LABELS "v2;editor;pty")

    add_test(
        NAME kova_terminal_v2_warp_surface
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMAND "${KOVA_TERMINAL_KOVA_BIN}" test --sanitize=mem
            ${KOVA_RENDER_PAL_LINK_ARGS}
            "tests/test_terminal_v2_warp_surface.kova"
    )
    set_tests_properties(kova_terminal_v2_warp_surface PROPERTIES TIMEOUT 300 LABELS "v2;surface;ui")

    add_test(NAME kova_terminal_desktop_version COMMAND "${kova_terminal_desktop_BIN}" --version)
    add_test(NAME kova_terminal_desktop_smoke COMMAND "${kova_terminal_desktop_BIN}" --smoke)
    add_test(NAME kova_terminal_perf_bench_smoke COMMAND "${kova_terminal_perf_bench_BIN}" --quick)
    set_tests_properties(kova_terminal_perf_bench_smoke PROPERTIES TIMEOUT 300 LABELS "v2;perf")

    add_test(NAME kova_terminal_mux_cli_smoke COMMAND $<TARGET_FILE:kova_terminal_mux> --version)

    add_test(NAME kova_terminal_cli_smoke COMMAND "${kova_terminal_cli_BIN}" --version)
    add_test(NAME kova_terminal_cli_headless_smoke COMMAND "${kova_terminal_cli_BIN}" --smoke)
    add_test(
        NAME kova_terminal_visual_report_tests
        COMMAND "${kova_terminal_visual_report_BIN}"
            --out-dir "${CMAKE_CURRENT_BINARY_DIR}/visual-report-test-out"
    )

    if(Python3_Interpreter_FOUND)
        add_test(
            NAME kova_terminal_html_report_selftest
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_html_test_report.py" --self-test
        )
    endif()

    # The Python E2E suites exercise the POSIX pty/termios/fcntl modules directly.
    if(Python3_Interpreter_FOUND AND NOT WIN32)
        add_test(
            NAME kova_terminal_pty_e2e
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e/test_terminal_pty_e2e.py" -v
        )
        add_test(
            NAME kova_terminal_stage3_e2e
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e/test_terminal_stage3_e2e.py" -v
        )
    endif()

    if(KOVA_TERMINAL_ENABLE_DOCKER_TUI_TESTS)
        if(WIN32)
            find_program(KOVA_TERMINAL_PWSH_BIN NAMES pwsh powershell)
            if(KOVA_TERMINAL_PWSH_BIN)
                add_test(
                    NAME kova_terminal_docker_tui_visual_manual
                    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                    COMMAND "${KOVA_TERMINAL_PWSH_BIN}" -NoLogo -NoProfile -ExecutionPolicy Bypass
                        -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/run_docker_tui_visual.ps1"
                        -BuildDir "${CMAKE_CURRENT_BINARY_DIR}"
                        -OutDir "${CMAKE_CURRENT_BINARY_DIR}/docker-tui-report"
                )
                set_tests_properties(kova_terminal_docker_tui_visual_manual PROPERTIES LABELS "manual;docker")
            endif()
        else()
            add_test(
                NAME kova_terminal_docker_tui_visual_manual
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/scripts/run_docker_tui_visual.sh"
                    --build-dir "${CMAKE_CURRENT_BINARY_DIR}"
                    --out-dir "${CMAKE_CURRENT_BINARY_DIR}/docker-tui-report"
            )
            set_tests_properties(kova_terminal_docker_tui_visual_manual PROPERTIES LABELS "manual;docker")
        endif()
    endif()
endif()
