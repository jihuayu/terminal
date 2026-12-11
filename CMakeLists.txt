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

# Locate kova-pl/ui public package (consumes only public kova_ui target & C11 ABI headers).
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
_kova_terminal_link_dir("${KOVA_UI_DIR}/x/ui" "${CMAKE_CURRENT_SOURCE_DIR}/x/ui")
_kova_terminal_link_dir("${KOVA_UI_DIR}/x/infra" "${CMAKE_CURRENT_SOURCE_DIR}/x/infra")

set(_saved_build_testing "${BUILD_TESTING}")
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(KOVA_UI_BUILD_WORKBENCH OFF CACHE BOOL "" FORCE)
set(KOVA_UI_BUILD_TUI OFF CACHE BOOL "" FORCE)
set(KOVA_UI_ENABLE_WEBP OFF CACHE BOOL "Terminal does not require WebP; enable zero-third-party-DLL builds" FORCE)
add_subdirectory("${KOVA_UI_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/kova-ui" EXCLUDE_FROM_ALL)
if(_saved_build_testing)
    set(BUILD_TESTING ON CACHE BOOL "" FORCE)
else()
    set(BUILD_TESTING ON CACHE BOOL "" FORCE)
endif()

# 1. Ultra-thin Pure C11 OS PTY / ConPTY PAL (<= 400 LOC total in pty_pal_*, 0 C++ lines).
add_library(kova_terminal_pal STATIC
    src/pal/pty_pal_posix.c
    src/pal/pty_pal_win32.c
    src/pal/clipboard_pal.c
    src/pal/ssh_askpass_pal.c
    src/pal/graphics_pal.c
    src/pal/mux_ipc_pal.c
)
target_include_directories(kova_terminal_pal PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
set_target_properties(kova_terminal_pal PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(kova_terminal_pal PUBLIC Threads::Threads)
    if(NOT APPLE)
        target_link_libraries(kova_terminal_pal PUBLIC util rt)
    endif()
elseif(WIN32)
    # kova_terminal_pal is linked into the standalone Pure-Kova CLI (`kova build`, static CRT).
    set_target_properties(kova_terminal_pal PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(kova_terminal_pal PRIVATE /experimental:c11atomics)
    endif()
endif()

# 2. Pure-Kova Terminal Engine compiled via `kova build --emit-obj --export-only --release`.
set(KOVA_TERMINAL_PURE_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_pure${CMAKE_C_OUTPUT_EXTENSION}")
file(GLOB_RECURSE KOVA_TERMINAL_PURE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/x/terminal/*.kova"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal/config.kova"
)
add_custom_command(
    OUTPUT "${KOVA_TERMINAL_PURE_OBJ}"
    COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache"
        "${KOVA_TERMINAL_KOVA_BIN}" build
        "${CMAKE_CURRENT_SOURCE_DIR}/x/terminal/ffi/c_abi_exports.kova"
        --emit-obj --export-only --release
        -o "${KOVA_TERMINAL_PURE_OBJ}"
    DEPENDS ${KOVA_TERMINAL_PURE_SOURCES}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM
)
set_source_files_properties("${KOVA_TERMINAL_PURE_OBJ}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

add_library(kova_terminal STATIC
    "${KOVA_TERMINAL_PURE_OBJ}"
    src/pal/pty_pal_posix.c
    src/pal/pty_pal_win32.c
    src/pal/clipboard_pal.c
    src/pal/ssh_askpass_pal.c
    src/pal/graphics_pal.c
    src/pal/mux_ipc_pal.c
)
target_include_directories(kova_terminal
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${KOVA_UI_DIR}/include"
)
target_link_libraries(kova_terminal PUBLIC kova_ui kova_kview_rt kova_ui_runtime)
set_target_properties(kova_terminal PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(UNIX)
    target_link_libraries(kova_terminal PUBLIC Threads::Threads)
    if(NOT APPLE)
        target_link_libraries(kova_terminal PUBLIC util rt)
    endif()
elseif(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
    target_compile_options(kova_terminal PRIVATE /experimental:c11atomics)
endif()

# 3. Native Desktop Host & CLI binary (`cmd/kova_terminal/main.kova` + `desktop_host_pal.c`).
set(KOVA_TERMINAL_APP_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_app${CMAKE_C_OUTPUT_EXTENSION}")
add_custom_command(
    OUTPUT "${KOVA_TERMINAL_APP_OBJ}"
    COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache"
        "${KOVA_TERMINAL_KOVA_BIN}" build
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal/main.kova"
        --emit-obj --export-only --release
        -o "${KOVA_TERMINAL_APP_OBJ}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal/main.kova"
        ${KOVA_TERMINAL_PURE_SOURCES}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM
)
set_source_files_properties("${KOVA_TERMINAL_APP_OBJ}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

add_executable(kova_terminal_cli
    cmd/kova_terminal/desktop_host_pal.c
    "${KOVA_TERMINAL_APP_OBJ}"
)
set_target_properties(kova_terminal_cli PROPERTIES OUTPUT_NAME "kova-terminal")
target_link_libraries(kova_terminal_cli PRIVATE kova_terminal)
if(WIN32)
    target_link_libraries(kova_terminal_cli PRIVATE user32 gdi32 dwmapi imm32)
    # Link as Windows GUI subsystem so double-clicking kova-terminal.exe opens zero black console
    # window while keeping main(argc, argv) and parent-console/pipe stdout for CLI flags.
    target_link_options(kova_terminal_cli PRIVATE "/SUBSYSTEM:WINDOWS" "/ENTRY:mainCRTStartup")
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
        --emit-obj --export-only --release
        -o "${KOVA_TERMINAL_MUX_OBJ}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal_mux/main.kova"
        ${KOVA_TERMINAL_PURE_SOURCES}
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

# 3d. Pure-Kova Offscreen Visual Test Evidence & APNG Report Generator CLI (`kova-terminal-visual-report`).
set(KOVA_TERMINAL_VISUAL_REPORT_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_visual_report_app${CMAKE_C_OUTPUT_EXTENSION}")
add_custom_command(
    OUTPUT "${KOVA_TERMINAL_VISUAL_REPORT_OBJ}"
    COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache"
        "${KOVA_TERMINAL_KOVA_BIN}" build
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal_report/main.kova"
        --emit-obj --export-only --release
        -o "${KOVA_TERMINAL_VISUAL_REPORT_OBJ}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal_report/main.kova"
        ${KOVA_TERMINAL_PURE_SOURCES}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM
)
set_source_files_properties("${KOVA_TERMINAL_VISUAL_REPORT_OBJ}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

add_executable(kova_terminal_visual_report
    cmd/kova_terminal_report/entry_pal.c
    "${KOVA_TERMINAL_VISUAL_REPORT_OBJ}"
)
set_target_properties(kova_terminal_visual_report PROPERTIES OUTPUT_NAME "kova-terminal-visual-report")
target_link_libraries(kova_terminal_visual_report PRIVATE kova_terminal)

option(
    KOVA_TERMINAL_ENABLE_DOCKER_TUI_TESTS
    "Register manual Docker Linux TUI visual tests in CTest (requires running Docker daemon)"
    OFF
)

include(CTest)
if(BUILD_TESTING)
    add_executable(kova_terminal_stage1_tests tests/test_terminal_stage1.cpp)
    target_include_directories(kova_terminal_stage1_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_stage1_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_stage1_tests COMMAND kova_terminal_stage1_tests)

    add_executable(kova_terminal_stage2_tests tests/test_terminal_stage2.cpp)
    target_include_directories(kova_terminal_stage2_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_stage2_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_stage2_tests COMMAND kova_terminal_stage2_tests)

    add_executable(kova_terminal_stage3_tests tests/test_terminal_stage3.cpp)
    target_include_directories(kova_terminal_stage3_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_stage3_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_stage3_tests COMMAND kova_terminal_stage3_tests)

    add_executable(kova_terminal_a01_host_tests tests/test_terminal_a01_host.cpp)
    target_include_directories(kova_terminal_a01_host_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_a01_host_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_a01_host_tests COMMAND kova_terminal_a01_host_tests)

    add_executable(kova_terminal_input_encoder_tests tests/input_encoder/test_input_encoder_cabi.cpp)
    target_include_directories(kova_terminal_input_encoder_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_input_encoder_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_input_encoder_tests COMMAND kova_terminal_input_encoder_tests)

    add_executable(kova_terminal_a04_config_ime_tests tests/test_terminal_a04_config_ime.cpp)
    target_include_directories(kova_terminal_a04_config_ime_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_a04_config_ime_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_a04_config_ime_tests COMMAND kova_terminal_a04_config_ime_tests)

    add_executable(kova_terminal_a03_scrollback_tests tests/test_terminal_a03_scrollback.cpp)
    target_include_directories(kova_terminal_a03_scrollback_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_a03_scrollback_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_a03_scrollback_tests COMMAND kova_terminal_a03_scrollback_tests)

    add_executable(kova_terminal_vt_editing_scroll_tests tests/vt_editing_scroll/test_vt_editing_scroll.cpp)
    target_include_directories(kova_terminal_vt_editing_scroll_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_vt_editing_scroll_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_vt_editing_scroll_tests COMMAND kova_terminal_vt_editing_scroll_tests)

    add_executable(kova_terminal_custom_glyphs_tests tests/custom_glyphs/test_custom_glyphs_ligatures.cpp)
    target_include_directories(kova_terminal_custom_glyphs_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_custom_glyphs_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_custom_glyphs_tests COMMAND kova_terminal_custom_glyphs_tests)

    add_executable(kova_terminal_chunk_invariance_tests tests/conformance/test_vt_chunk_invariance_and_corpora.cpp)
    target_include_directories(kova_terminal_chunk_invariance_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_compile_definitions(kova_terminal_chunk_invariance_tests PRIVATE
        "KOVA_TERMINAL_FIXTURES_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures\"")
    target_link_libraries(kova_terminal_chunk_invariance_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_chunk_invariance_tests COMMAND kova_terminal_chunk_invariance_tests)

    add_executable(kova_terminal_fuzz_defense_tests tests/fuzz/test_vt_fuzz_defense.cpp)
    target_include_directories(kova_terminal_fuzz_defense_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_fuzz_defense_tests PRIVATE kova_terminal)
    if(WIN32)
        target_link_libraries(kova_terminal_fuzz_defense_tests PRIVATE psapi)
    endif()
    add_test(NAME kova_terminal_fuzz_defense_tests COMMAND kova_terminal_fuzz_defense_tests)

    add_executable(kova_terminal_d03_tabs_splits_tests tests/test_terminal_d03_tabs_splits.cpp)
    target_include_directories(kova_terminal_d03_tabs_splits_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_d03_tabs_splits_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_d03_tabs_splits_tests COMMAND kova_terminal_d03_tabs_splits_tests)

    add_executable(kova_terminal_vt_dec_modes_tests tests/vt_dec_modes/test_vt_dec_modes.cpp)
    target_include_directories(kova_terminal_vt_dec_modes_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_vt_dec_modes_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_vt_dec_modes_tests COMMAND kova_terminal_vt_dec_modes_tests)

    add_executable(kova_terminal_vi_hints_tests tests/vi_hints/test_vi_copy_and_quick_hints.cpp)
    target_include_directories(kova_terminal_vi_hints_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_vi_hints_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_vi_hints_tests COMMAND kova_terminal_vi_hints_tests)

    add_executable(kova_terminal_shell_integration_tests tests/shell_integration/test_shell_integration.cpp)
    target_include_directories(kova_terminal_shell_integration_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_compile_definitions(kova_terminal_shell_integration_tests PRIVATE
        "KOVA_TERMINAL_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
    target_link_libraries(kova_terminal_shell_integration_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_shell_integration_tests COMMAND kova_terminal_shell_integration_tests)

    add_executable(kova_terminal_inspector_tests tests/inspector/test_terminal_inspector.cpp)
    target_include_directories(kova_terminal_inspector_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_inspector_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_inspector_tests COMMAND kova_terminal_inspector_tests)

    add_executable(kova_terminal_ssh_e01_tests tests/ssh/test_ssh_e01_cabi.cpp)
    target_include_directories(kova_terminal_ssh_e01_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_ssh_e01_tests PRIVATE kova_terminal)
    add_dependencies(kova_terminal_ssh_e01_tests kova_ssh_askpass_helper)
    target_compile_definitions(kova_terminal_ssh_e01_tests PRIVATE
        "KOVA_SSH_ASKPASS_HELPER=\"$<TARGET_FILE:kova_ssh_askpass_helper>\"")
    add_executable(kova_ssh_mock_child tests/ssh/ssh_askpass_mock_child.c)
    add_dependencies(kova_terminal_ssh_e01_tests kova_ssh_mock_child)
    target_compile_definitions(kova_terminal_ssh_e01_tests PRIVATE
        "KOVA_SSH_MOCK_CHILD=\"$<TARGET_FILE:kova_ssh_mock_child>\"")
    add_test(NAME kova_terminal_ssh_e01_tests COMMAND kova_terminal_ssh_e01_tests)

    add_executable(kova_terminal_semantic_lens_tests tests/semantic_lens/test_semantic_data_lens.cpp)
    target_include_directories(kova_terminal_semantic_lens_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_semantic_lens_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_semantic_lens_tests COMMAND kova_terminal_semantic_lens_tests)

    add_executable(kova_terminal_mux_probe_tests tests/mux_probe/mux_attach_detach_probe.cpp)
    target_include_directories(kova_terminal_mux_probe_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_mux_probe_tests PRIVATE kova_terminal)
    if(WIN32)
        target_link_libraries(kova_terminal_mux_probe_tests PRIVATE advapi32)
    endif()
    add_test(NAME kova_terminal_mux_probe_tests COMMAND kova_terminal_mux_probe_tests)

    add_executable(kova_terminal_vt_colors_sgr_tests tests/vt_colors_sgr/test_vt_colors_sgr.cpp)
    target_include_directories(kova_terminal_vt_colors_sgr_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_vt_colors_sgr_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_vt_colors_sgr_tests COMMAND kova_terminal_vt_colors_sgr_tests)

    add_executable(kova_terminal_command_editor_tests tests/command_editor/test_command_editor.cpp)
    target_include_directories(kova_terminal_command_editor_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_command_editor_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_command_editor_tests COMMAND kova_terminal_command_editor_tests)

    add_executable(kova_terminal_sdk_tests tests/sdk/test_terminal_sdk.cpp)
    target_include_directories(kova_terminal_sdk_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_compile_definitions(kova_terminal_sdk_tests PRIVATE
        "KOVA_TERMINAL_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
    target_link_libraries(kova_terminal_sdk_tests PRIVATE kova_terminal)
    if(WIN32)
        target_link_libraries(kova_terminal_sdk_tests PRIVATE psapi)
    endif()
    add_test(NAME kova_terminal_sdk_tests COMMAND kova_terminal_sdk_tests)

    add_executable(kova_terminal_c04_graphics_notifications_tests tests/graphics_notifications/test_graphics_notifications.cpp)
    target_include_directories(kova_terminal_c04_graphics_notifications_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_c04_graphics_notifications_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_c04_graphics_notifications_tests COMMAND kova_terminal_c04_graphics_notifications_tests)

    add_executable(kova_terminal_kitty_input_mouse_tests tests/kitty_input_mouse/test_kitty_input_mouse.cpp)
    target_include_directories(kova_terminal_kitty_input_mouse_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_kitty_input_mouse_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_kitty_input_mouse_tests COMMAND kova_terminal_kitty_input_mouse_tests)

    add_executable(kova_terminal_multifont_emoji_tests tests/multifont_emoji/test_multifont_emoji_hidpi.cpp)
    target_include_directories(kova_terminal_multifont_emoji_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_multifont_emoji_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_multifont_emoji_tests COMMAND kova_terminal_multifont_emoji_tests)

    add_executable(kova_terminal_unicode_grapheme_tests tests/unicode_grapheme/test_unicode_grapheme.cpp)
    target_include_directories(kova_terminal_unicode_grapheme_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_unicode_grapheme_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_unicode_grapheme_tests COMMAND kova_terminal_unicode_grapheme_tests)

    add_executable(kova_terminal_mux_daemon_tests tests/mux_daemon/test_mux_daemon_runner.c)
    target_include_directories(kova_terminal_mux_daemon_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_mux_daemon_tests PRIVATE kova_terminal)
    add_dependencies(kova_terminal_mux_daemon_tests kova_terminal_mux)
    target_compile_definitions(kova_terminal_mux_daemon_tests PRIVATE
        "KOVA_MUX_DAEMON_BIN=\"$<TARGET_FILE:kova_terminal_mux>\"")
    add_test(NAME kova_terminal_mux_daemon_tests COMMAND kova_terminal_mux_daemon_tests)
    add_test(NAME kova_terminal_mux_cli_smoke COMMAND $<TARGET_FILE:kova_terminal_mux> --version)

    set(KOVA_TERMINAL_SOAK_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_soak_workload${CMAKE_C_OUTPUT_EXTENSION}")
    add_custom_command(
        OUTPUT "${KOVA_TERMINAL_SOAK_OBJ}"
        COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache"
            "${KOVA_TERMINAL_KOVA_BIN}" build
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/soak/terminal_soak_workload.kova"
            --emit-obj --export-only --release
            -o "${KOVA_TERMINAL_SOAK_OBJ}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/soak/terminal_soak_workload.kova"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM
    )
    set_source_files_properties("${KOVA_TERMINAL_SOAK_OBJ}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    add_executable(kova_terminal_soak_tests
        tests/soak/test_terminal_soak_runner.c
        "${KOVA_TERMINAL_SOAK_OBJ}"
    )
    target_include_directories(kova_terminal_soak_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_soak_tests PRIVATE kova_terminal)
    if(WIN32)
        target_link_libraries(kova_terminal_soak_tests PRIVATE psapi user32)
    endif()
    add_test(NAME kova_terminal_soak_smoke COMMAND kova_terminal_soak_tests --duration-sec=2)
    set_tests_properties(kova_terminal_soak_smoke PROPERTIES LABELS "soak")

    if(WIN32)
        # Windows has no /bin/sh or termios: the real-PTY tests drive this Win32
        # console child over ConPTY instead of `/bin/sh -c` scripts.
        add_executable(kova_terminal_pty_test_child tests/win/pty_test_child.cpp)
        foreach(_pty_test kova_terminal_stage1_tests kova_terminal_stage2_tests kova_terminal_a01_host_tests kova_terminal_command_editor_tests kova_terminal_mux_daemon_tests kova_terminal_soak_tests)
            add_dependencies(${_pty_test} kova_terminal_pty_test_child)
            target_compile_definitions(${_pty_test} PRIVATE
                "KOVA_PTY_TEST_CHILD=\"$<TARGET_FILE:kova_terminal_pty_test_child>\"")
        endforeach()
    endif()

    add_executable(kova_terminal_warp_bench benchmarks/bench_terminal_warp.cpp)
    target_include_directories(kova_terminal_warp_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_warp_bench PRIVATE kova_terminal)
    add_test(NAME kova_terminal_warp_bench COMMAND kova_terminal_warp_bench)

    add_test(NAME kova_terminal_cli_smoke COMMAND $<TARGET_FILE:kova_terminal_cli> --version)
    add_test(NAME kova_terminal_cli_headless_smoke COMMAND $<TARGET_FILE:kova_terminal_cli> --smoke)
    add_test(
        NAME kova_terminal_visual_report_tests
        COMMAND $<TARGET_FILE:kova_terminal_visual_report>
            --out-dir "${CMAKE_CURRENT_BINARY_DIR}/visual-report-test-out"
    )

    find_package(Python3 QUIET COMPONENTS Interpreter)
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
