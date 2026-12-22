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
terminal_kova_command(kova_terminal_cli kova-terminal cmd/kova_terminal/main.kova)

if(KOVA_TERMINAL_ENABLE_DESKTOP_HOST AND APPLE)
    # Future waves add x/terminal/app/* and x/terminal/surface/*, with real PTY via include/kova/pal/kova_pty_pal.h (kova_pty_pal_*).
    terminal_kova_command(kova_terminal_desktop kova-terminal-desktop cmd/kova_terminal/main.kova
        "--link-lib=$<TARGET_FILE:kova_terminal_pal>"
        "--link-lib=-framework"
        "--link-lib=Cocoa"
        "--link-lib=-framework"
        "--link-lib=Metal"
        "--link-lib=-framework"
        "--link-lib=QuartzCore"
    )

    # The generated Kova command has no native source list yet. Keep its host
    # link contract ready for the native desktop implementation in a later wave.
    add_library(kova_terminal_desktop_link INTERFACE)
    target_link_libraries(kova_terminal_desktop_link INTERFACE
        kova_terminal
        kova_terminal_pal
        "-framework Cocoa"
        "-framework Metal"
        "-framework QuartzCore"
    )
    add_dependencies(kova_terminal_desktop kova_terminal_desktop_link)
    add_dependencies(kova_terminal_desktop kova_terminal_pal)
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

terminal_kova_command(kova_terminal_visual_report kova-terminal-visual-report cmd/kova_terminal_report/main.kova)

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
        add_test(
            NAME kova_terminal_v2_${suite}
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            COMMAND "${KOVA_TERMINAL_KOVA_BIN}" test --sanitize=mem
                "tests/test_terminal_v2_${suite}.kova"
        )
        set_tests_properties(kova_terminal_v2_${suite} PROPERTIES TIMEOUT 300 LABELS "v2")
    endforeach()
    add_test(
        NAME kova_terminal_ssh_e01_cabi
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMAND "${KOVA_TERMINAL_KOVA_BIN}" test --sanitize=mem
            "--link-lib=$<TARGET_FILE:kova_terminal_pal>"
            "tests/ssh/test_ssh_e01_cabi.kova"
    )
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

    add_test(NAME kova_terminal_mux_cli_smoke COMMAND $<TARGET_FILE:kova_terminal_mux> --version)

    add_test(NAME kova_terminal_cli_smoke COMMAND "${kova_terminal_cli_BIN}" --version)
    add_test(NAME kova_terminal_cli_headless_smoke COMMAND "${kova_terminal_cli_BIN}" --smoke)
    add_test(
        NAME kova_terminal_visual_report_tests
        COMMAND "${kova_terminal_visual_report_BIN}"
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
