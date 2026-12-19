cmake_minimum_required(VERSION 3.20)
project(kova-terminal LANGUAGES C CXX)
if(APPLE)
    enable_language(OBJC)
endif()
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
foreach(_package ui infra pal dev app)
    _kova_terminal_link_dir("${KOVA_UI_DIR}/x/${_package}" "${CMAKE_CURRENT_SOURCE_DIR}/x/${_package}")
endforeach()

option(KOVA_TERMINAL_ENABLE_OBS "Enable lightweight Kova observability" ON)
if(KOVA_TERMINAL_ENABLE_OBS)
    set(KOVA_TERMINAL_OBS_FLAG --obs=lite)
else()
    set(KOVA_TERMINAL_OBS_FLAG --obs=off)
endif()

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

# Terminal-specific PTY, SSH askpass and mux IPC adapters.
add_library(kova_terminal_pal STATIC
    src/pal/pty_pal_posix.c
    src/pal/pty_pal_win32.c
    src/pal/ssh_askpass_pal.c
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

# Each application compiles its own Kova imports.
add_library(kova_terminal INTERFACE)
target_link_libraries(kova_terminal INTERFACE kova_terminal_pal kova_ui kova_ui_runtime)

file(GLOB_RECURSE KOVA_TERMINAL_PURE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/x/terminal/*.kova"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal/config.kova"
)
# 3. Native Desktop Host & CLI binary (`cmd/kova_terminal/main.kova` + `desktop_host_pal.c`).
set(KOVA_TERMINAL_APP_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_app${CMAKE_C_OUTPUT_EXTENSION}")
add_custom_command(
    OUTPUT "${KOVA_TERMINAL_APP_OBJ}"
    COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache"
        "${KOVA_TERMINAL_KOVA_BIN}" build
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal/main.kova"
        --emit-obj --export-only --release ${KOVA_TERMINAL_OBS_FLAG}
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
if(APPLE)
    target_sources(kova_terminal_cli PRIVATE cmd/kova_terminal/desktop_host_pal_macos.m)
    set_source_files_properties(cmd/kova_terminal/desktop_host_pal_macos.m
        PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(kova_terminal_cli PRIVATE "-framework Cocoa" "-framework QuartzCore")
endif()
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
        --emit-obj --export-only --release ${KOVA_TERMINAL_OBS_FLAG}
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
        --emit-obj --export-only --release ${KOVA_TERMINAL_OBS_FLAG}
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
    add_test(
        NAME kova_terminal_v2_dev_isolation
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMAND "${KOVA_TERMINAL_KOVA_BIN}" test tests/test_terminal_v2_dev_isolation.kova
    )
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME kova_terminal_layers
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_terminal_layers.py")
    endif()

    # Retained Kova workloads still call the retired ABI. Migrate to native tests
    # in Wave 1 (VT/input, SSH, fuzz, soak), Wave 2 (lens, rendering, graphics)
    # and Wave 3 (host, workbench, inspector, SDK).
    add_test(NAME kova_terminal_mux_cli_smoke COMMAND $<TARGET_FILE:kova_terminal_mux> --version)

    add_test(NAME kova_terminal_cli_smoke COMMAND $<TARGET_FILE:kova_terminal_cli> --version)
    add_test(NAME kova_terminal_cli_headless_smoke COMMAND $<TARGET_FILE:kova_terminal_cli> --smoke)
    add_test(
        NAME kova_terminal_visual_report_tests
        COMMAND $<TARGET_FILE:kova_terminal_visual_report>
            --out-dir "${CMAKE_CURRENT_BINARY_DIR}/visual-report-test-out"
    )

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
