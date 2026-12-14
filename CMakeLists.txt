cmake_minimum_required(VERSION 3.20)
# Note: jihuayu/terminal contains zero local C/C++/ObjC application sources;
# CXX is enabled solely to consume kova-pl/ui's exported static link interface.
project(kova-terminal LANGUAGES C CXX)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Locate kova-pl/ui public package.
set(KOVA_UI_DIR "" CACHE PATH "Path to a local checkout of kova-pl/ui")
if(NOT KOVA_UI_DIR AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/deps/kova-ui/mod.kova")
    set(KOVA_UI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps/kova-ui")
elseif(NOT KOVA_UI_DIR AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../kova-ui/mod.kova")
    set(KOVA_UI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../kova-ui")
endif()

if(NOT KOVA_UI_DIR OR NOT EXISTS "${KOVA_UI_DIR}/mod.kova")
    message(FATAL_ERROR
        "Could not locate kova-pl/ui package (mod.kova). "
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

if(WIN32)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()
set(_saved_build_testing "${BUILD_TESTING}")
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(KOVA_UI_BUILD_WORKBENCH OFF CACHE BOOL "" FORCE)
set(KOVA_UI_BUILD_TUI OFF CACHE BOOL "" FORCE)
set(KOVA_UI_ENABLE_WEBP OFF CACHE BOOL "Terminal does not require WebP; enable zero-third-party-DLL builds" FORCE)

# Stage Kova UI exported ABI objects and official portable desktop-sdk packages via mod.kova.
file(STRINGS "${KOVA_UI_DIR}/mod.kova" _ui_build_entry REGEX "^pub fn build[(]" LIMIT_COUNT 1)
if(_ui_build_entry)
    message(STATUS "Preparing Kova UI exports and Desktop SDK v1 from ${KOVA_UI_DIR}")
    get_filename_component(_ui_bin_dir "${KOVA_UI_KOVA_BIN}" DIRECTORY)
    set(_ui_path "$ENV{PATH}")
    if(CMAKE_HOST_WIN32)
        set(ENV{PATH} "${_ui_bin_dir};${_ui_path}")
    else()
        set(ENV{PATH} "${_ui_bin_dir}:${_ui_path}")
    endif()
    execute_process(
        COMMAND "${KOVA_UI_KOVA_BIN}" build --release -Dnative=false
        WORKING_DIRECTORY "${KOVA_UI_DIR}"
        RESULT_VARIABLE _ui_build_result
    )
    execute_process(
        COMMAND "${KOVA_UI_KOVA_BIN}" build --release -Dnative=false -Dtools=false -Dobjects=false -Ddesktopsdk=true
        WORKING_DIRECTORY "${KOVA_UI_DIR}"
        RESULT_VARIABLE _ui_sdk_result
    )
    set(ENV{PATH} "${_ui_path}")
    if(NOT _ui_build_result STREQUAL "0" OR NOT _ui_sdk_result STREQUAL "0")
        message(FATAL_ERROR "Kova UI export / desktopsdk build failed (${_ui_build_result} / ${_ui_sdk_result}).")
    endif()
endif()

_kova_terminal_link_dir("${KOVA_UI_DIR}/kova-out/desktop-sdk/x/app" "${CMAKE_CURRENT_SOURCE_DIR}/x/app")
_kova_terminal_link_dir("${KOVA_UI_DIR}/kova-out/desktop-sdk/x/ui" "${CMAKE_CURRENT_SOURCE_DIR}/x/ui")
_kova_terminal_link_dir("${KOVA_UI_DIR}/kova-out/desktop-sdk/x/infra" "${CMAKE_CURRENT_SOURCE_DIR}/x/infra")

add_subdirectory("${KOVA_UI_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/kova-ui" EXCLUDE_FROM_ALL)
if(_saved_build_testing)
    set(BUILD_TESTING ON CACHE BOOL "" FORCE)
else()
    set(BUILD_TESTING ON CACHE BOOL "" FORCE)
endif()

# 1. Zero-C Terminal OS PAL: 100% Pure-Kova OS FFI (`x/terminal/pal/*.kova`, TERMINA-36).
if(UNIX)
    find_package(Threads REQUIRED)
endif()

# 2. Pure-Kova Terminal Engine compiled via `kova build --emit-obj --export-only --release`.
set(KOVA_TERMINAL_PURE_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_pure${CMAKE_C_OUTPUT_EXTENSION}")
file(GLOB_RECURSE KOVA_TERMINAL_PURE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/x/terminal/*.kova"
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
)
set_target_properties(kova_terminal PROPERTIES LINKER_LANGUAGE CXX POSITION_INDEPENDENT_CODE ON)
target_include_directories(kova_terminal
    PUBLIC
        "${KOVA_UI_DIR}/include"
)
target_link_libraries(kova_terminal PUBLIC kova_ui kova_kview_rt kova_ui_runtime)
if(UNIX)
    target_link_libraries(kova_terminal PUBLIC Threads::Threads)
    if(NOT APPLE)
        target_link_libraries(kova_terminal PUBLIC util rt)
    endif()
endif()

# Resolve platform system linker flags for Kova-driven (`kova build --system-libs`) executables.
set(KOVA_MUX_LINK_ARGS "--link-lib=$<TARGET_FILE:kova_pal_sys>")
if(WIN32)
    list(APPEND KOVA_MUX_LINK_ARGS
        "--link-lib=ws2_32.lib"
        "--link-lib=advapi32.lib"
        "--link-lib=user32.lib"
    )
elseif(APPLE)
    list(APPEND KOVA_MUX_LINK_ARGS "--link-lib=-lpthread")
else()
    list(APPEND KOVA_MUX_LINK_ARGS
        "--link-lib=-lutil"
        "--link-lib=-lrt"
        "--link-lib=-ldl"
        "--link-lib=-lpthread"
    )
endif()

set(KOVA_FULL_ENGINE_LINK_ARGS
    "--link-lib=$<TARGET_FILE:kova_terminal>"
    "--link-lib=$<TARGET_FILE:kova_ui>"
    "--link-lib=$<TARGET_FILE:kova_kview_rt>"
)
set(KOVA_FULL_ENGINE_DEPS kova_terminal kova_ui kova_kview_rt)
if(TARGET kova_yyjson)
    list(APPEND KOVA_FULL_ENGINE_LINK_ARGS "--link-lib=$<TARGET_FILE:kova_yyjson>")
    list(APPEND KOVA_FULL_ENGINE_DEPS kova_yyjson)
endif()
if(WIN32)
    list(APPEND KOVA_FULL_ENGINE_LINK_ARGS
        "--link-lib=libcpmt.lib"
        "--link-lib=d2d1.lib"
        "--link-lib=dwrite.lib"
        "--link-lib=windowscodecs.lib"
        "--link-lib=ole32.lib"
        "--link-lib=icu.lib"
        "--link-lib=ws2_32.lib"
        "--link-lib=user32.lib"
        "--link-lib=gdi32.lib"
        "--link-lib=dwmapi.lib"
        "--link-lib=advapi32.lib"
    )
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(KOVA_TERM_CANVAS REQUIRED pangocairo harfbuzz)
    if(APPLE AND NOT ICU_ROOT)
        find_path(_KOVA_TERM_ICU_ROOT NAMES include/unicode/utypes.h
            PATHS /opt/homebrew/opt/icu4c /usr/local/opt/icu4c NO_DEFAULT_PATH)
        if(_KOVA_TERM_ICU_ROOT)
            set(ICU_ROOT "${_KOVA_TERM_ICU_ROOT}")
        endif()
    endif()
    find_package(ICU REQUIRED COMPONENTS uc i18n)
    foreach(_ldflag IN LISTS KOVA_TERM_CANVAS_LDFLAGS)
        list(APPEND KOVA_FULL_ENGINE_LINK_ARGS "--link-lib=${_ldflag}")
    endforeach()
    list(APPEND KOVA_FULL_ENGINE_LINK_ARGS
        "--link-lib=$<TARGET_LINKER_FILE:ICU::i18n>"
        "--link-lib=$<TARGET_LINKER_FILE:ICU::uc>"
    )
    if(APPLE)
        list(APPEND KOVA_FULL_ENGINE_DEPS kova_apple_common)
        list(APPEND KOVA_FULL_ENGINE_LINK_ARGS
            "--link-lib=$<TARGET_FILE:kova_apple_common>"
            "--link-lib=-framework" "--link-lib=Foundation"
            "--link-lib=-framework" "--link-lib=CoreText"
            "--link-lib=-framework" "--link-lib=CoreGraphics"
            "--link-lib=-framework" "--link-lib=ImageIO"
            "--link-lib=-lc++"
            "--link-lib=-lobjc"
            "--link-lib=-lpthread"
            "--link-lib=-lm"
        )
    else()
        list(APPEND KOVA_FULL_ENGINE_LINK_ARGS
            "--link-lib=-lstdc++"
            "--link-lib=-lutil"
            "--link-lib=-lrt"
            "--link-lib=-ldl"
            "--link-lib=-lpthread"
            "--link-lib=-lm"
        )
    endif()
endif()

# 3a. Pure-Kova Desktop Application & CLI Binary (`cmd/kova_terminal/main.kova`, TERMINA-37: zero local C/ObjC).
set(KOVA_TERMINAL_EXE "${CMAKE_CURRENT_BINARY_DIR}/kova-terminal${CMAKE_EXECUTABLE_SUFFIX}")
set(KOVA_TERMINAL_APP_EXTRA_LINK_ARGS "")
if(WIN32)
    list(APPEND KOVA_TERMINAL_APP_EXTRA_LINK_ARGS
        "--link-lib=/SUBSYSTEM:WINDOWS"
        "--link-lib=/ENTRY:mainCRTStartup"
    )
endif()
add_custom_command(
    OUTPUT "${KOVA_TERMINAL_EXE}"
    COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache-app"
        "${KOVA_TERMINAL_KOVA_BIN}" build
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal/main.kova"
        --release --system-libs
        ${KOVA_FULL_ENGINE_LINK_ARGS}
        ${KOVA_TERMINAL_APP_EXTRA_LINK_ARGS}
        -o "${KOVA_TERMINAL_EXE}"
    DEPENDS
        ${KOVA_FULL_ENGINE_DEPS}
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal/main.kova"
        "${CMAKE_CURRENT_SOURCE_DIR}/x/terminal/testing/process_args.kova"
        ${KOVA_TERMINAL_PURE_SOURCES}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM
)
add_custom_target(kova_terminal_cli ALL DEPENDS "${KOVA_TERMINAL_EXE}")

# 3b. Pure-Kova Standalone OpenSSH `SSH_ASKPASS` Helper (`kova-ssh-askpass`, TERMINA-36).
set(KOVA_SSH_ASKPASS_EXE "${CMAKE_CURRENT_BINARY_DIR}/kova-ssh-askpass${CMAKE_EXECUTABLE_SUFFIX}")
add_custom_command(
    OUTPUT "${KOVA_SSH_ASKPASS_EXE}"
    COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache-askpass"
        "${KOVA_TERMINAL_KOVA_BIN}" build
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_ssh_askpass/main.kova"
        --release --system-libs
        ${KOVA_MUX_LINK_ARGS}
        -o "${KOVA_SSH_ASKPASS_EXE}"
    DEPENDS
        kova_pal_sys
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_ssh_askpass/main.kova"
        ${KOVA_TERMINAL_PURE_SOURCES}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM
)
add_custom_target(kova_ssh_askpass_helper ALL DEPENDS "${KOVA_SSH_ASKPASS_EXE}")

# 3c. Pure-Kova Local & Remote-Stdio Session Persistence Mux Daemon (`kova-terminal-mux`, TERMINA-20 / TERMINA-34).
set(KOVA_TERMINAL_MUX_EXE "${CMAKE_CURRENT_BINARY_DIR}/kova-terminal-mux${CMAKE_EXECUTABLE_SUFFIX}")
add_custom_command(
    OUTPUT "${KOVA_TERMINAL_MUX_EXE}"
    COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache-mux"
        "${KOVA_TERMINAL_KOVA_BIN}" build
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal_mux/main.kova"
        --release --system-libs
        ${KOVA_MUX_LINK_ARGS}
        -o "${KOVA_TERMINAL_MUX_EXE}"
    DEPENDS
        kova_pal_sys
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal_mux/main.kova"
        "${CMAKE_CURRENT_SOURCE_DIR}/x/terminal/testing/process_args.kova"
        ${KOVA_TERMINAL_PURE_SOURCES}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM
)
add_custom_target(kova_terminal_mux ALL DEPENDS "${KOVA_TERMINAL_MUX_EXE}")

# 3d. Pure-Kova Offscreen Visual Test Evidence & APNG Report Generator CLI (`kova-terminal-visual-report`).
set(KOVA_TERMINAL_VISUAL_REPORT_EXE "${CMAKE_CURRENT_BINARY_DIR}/kova-terminal-visual-report${CMAKE_EXECUTABLE_SUFFIX}")
add_custom_command(
    OUTPUT "${KOVA_TERMINAL_VISUAL_REPORT_EXE}"
    COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache-report"
        "${KOVA_TERMINAL_KOVA_BIN}" build
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal_report/main.kova"
        --release --system-libs
        ${KOVA_FULL_ENGINE_LINK_ARGS}
        -o "${KOVA_TERMINAL_VISUAL_REPORT_EXE}"
    DEPENDS
        ${KOVA_FULL_ENGINE_DEPS}
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal_report/main.kova"
        "${CMAKE_CURRENT_SOURCE_DIR}/x/terminal/testing/process_args.kova"
        ${KOVA_TERMINAL_PURE_SOURCES}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM
)
add_custom_target(kova_terminal_visual_report ALL DEPENDS "${KOVA_TERMINAL_VISUAL_REPORT_EXE}")

# 3e. First Production Dynamic Shared-Library Plugin (`terrim.hosts` — SSH Host Directory, TERMINA-44 / H07).
# Built as a standalone shared library exporting frozen C11 ABI v1 `terrim_plugin_query` with zero link
# dependency on `kova_terminal` or `kova_ui`.
set(TERRIM_SSH_HOSTS_OBJ "${CMAKE_CURRENT_BINARY_DIR}/terrim_ssh_hosts_plugin${CMAKE_C_OUTPUT_EXTENSION}")
add_custom_command(
    OUTPUT "${TERRIM_SSH_HOSTS_OBJ}"
    COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache-plugin-ssh-hosts"
        "${KOVA_TERMINAL_KOVA_BIN}" build
        "${CMAKE_CURRENT_SOURCE_DIR}/plugins/terrim_ssh_hosts/main.kova"
        --emit-obj --export-only --release
        -o "${TERRIM_SSH_HOSTS_OBJ}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/plugins/terrim_ssh_hosts/main.kova"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/terrim/plugin_v1.h"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM
)
set_source_files_properties("${TERRIM_SSH_HOSTS_OBJ}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
get_filename_component(_KOVA_SDK_ROOT "${KOVA_TERMINAL_KOVA_BIN}" DIRECTORY)
get_filename_component(_KOVA_SDK_ROOT "${_KOVA_SDK_ROOT}" DIRECTORY)
add_library(terrim_ssh_hosts SHARED "${TERRIM_SSH_HOSTS_OBJ}")
set_target_properties(terrim_ssh_hosts PROPERTIES LINKER_LANGUAGE C POSITION_INDEPENDENT_CODE ON)
if(EXISTS "${_KOVA_SDK_ROOT}/lib/libkeel_rt.a")
    target_link_libraries(terrim_ssh_hosts PRIVATE
        "${_KOVA_SDK_ROOT}/lib/libkova_rt_core.a"
        "${_KOVA_SDK_ROOT}/lib/libkeel_rt.a"
        "${_KOVA_SDK_ROOT}/lib/libkeel_rt_obs_stub.a"
    )
    if(UNIX AND NOT APPLE)
        target_link_options(terrim_ssh_hosts PRIVATE "-Wl,--gc-sections" "-Wl,--exclude-libs,ALL")
        target_link_libraries(terrim_ssh_hosts PRIVATE Threads::Threads dl m)
    endif()
endif()

# 3f. Second Production Dynamic Shared-Library Plugin (`terrim.containers` — Container & DevContainer Directory).
# Built as a standalone shared library exporting frozen C11 ABI v1 `terrim_plugin_query` with zero link
# dependency on `kova_terminal` or `kova_ui`.
set(TERRIM_CONTAINERS_OBJ "${CMAKE_CURRENT_BINARY_DIR}/terrim_containers_plugin${CMAKE_C_OUTPUT_EXTENSION}")
add_custom_command(
    OUTPUT "${TERRIM_CONTAINERS_OBJ}"
    COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache-plugin-containers"
        "${KOVA_TERMINAL_KOVA_BIN}" build
        "${CMAKE_CURRENT_SOURCE_DIR}/plugins/terrim_containers/main.kova"
        --emit-obj --export-only --release
        -o "${TERRIM_CONTAINERS_OBJ}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/plugins/terrim_containers/main.kova"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/terrim/plugin_v1.h"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM
)
set_source_files_properties("${TERRIM_CONTAINERS_OBJ}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
add_library(terrim_containers SHARED "${TERRIM_CONTAINERS_OBJ}")
set_target_properties(terrim_containers PROPERTIES LINKER_LANGUAGE C POSITION_INDEPENDENT_CODE ON)
if(EXISTS "${_KOVA_SDK_ROOT}/lib/libkeel_rt.a")
    target_link_libraries(terrim_containers PRIVATE
        "${_KOVA_SDK_ROOT}/lib/libkova_rt_core.a"
        "${_KOVA_SDK_ROOT}/lib/libkeel_rt.a"
        "${_KOVA_SDK_ROOT}/lib/libkeel_rt_obs_stub.a"
    )
    if(UNIX AND NOT APPLE)
        target_link_options(terrim_containers PRIVATE "-Wl,--gc-sections" "-Wl,--exclude-libs,ALL")
        target_link_libraries(terrim_containers PRIVATE Threads::Threads dl m)
    endif()
endif()


option(
    KOVA_TERMINAL_ENABLE_DOCKER_TUI_TESTS
    "Register manual Docker Linux TUI visual tests in CTest (requires running Docker daemon)"
    OFF
)

include(CTest)
if(BUILD_TESTING)
    function(kova_add_pure_kova_test _target _kova_src)
        set(_exe "${CMAKE_CURRENT_BINARY_DIR}/${_target}${CMAKE_EXECUTABLE_SUFFIX}")
        add_custom_command(
            OUTPUT "${_exe}"
            COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache-${_target}"
                "${KOVA_TERMINAL_KOVA_BIN}" build
                "${CMAKE_CURRENT_SOURCE_DIR}/${_kova_src}"
                --release --system-libs
                ${KOVA_FULL_ENGINE_LINK_ARGS}
                -o "${_exe}"
            DEPENDS
                ${KOVA_FULL_ENGINE_DEPS}
                "${CMAKE_CURRENT_SOURCE_DIR}/${_kova_src}"
                "${CMAKE_CURRENT_SOURCE_DIR}/x/terminal/testing/vt_test_abi.kova"
                "${CMAKE_CURRENT_SOURCE_DIR}/x/terminal/testing/process_args.kova"
                "${CMAKE_CURRENT_SOURCE_DIR}/x/terminal/testing/os_test_metrics.kova"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
        add_custom_target(${_target}_bin ALL DEPENDS "${_exe}")
    endfunction()

    if(WIN32)
        set(KOVA_PTY_TEST_CHILD_EXE "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_pty_test_child${CMAKE_EXECUTABLE_SUFFIX}")
        add_custom_command(
            OUTPUT "${KOVA_PTY_TEST_CHILD_EXE}"
            COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache-pty-child"
                "${KOVA_TERMINAL_KOVA_BIN}" build
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/win/pty_test_child.kova"
                --release --system-libs
                "--link-lib=kernel32.lib"
                -o "${KOVA_PTY_TEST_CHILD_EXE}"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/win/pty_test_child.kova"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
        add_custom_target(kova_terminal_pty_test_child_bin ALL DEPENDS "${KOVA_PTY_TEST_CHILD_EXE}")
    endif()

    kova_add_pure_kova_test(kova_terminal_stage1_tests tests/test_terminal_stage1.kova)
    if(WIN32)
        add_dependencies(kova_terminal_stage1_tests_bin kova_terminal_pty_test_child_bin)
        add_test(NAME kova_terminal_stage1_tests
            COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_stage1_tests${CMAKE_EXECUTABLE_SUFFIX}" "--pty-child=${KOVA_PTY_TEST_CHILD_EXE}")
    else()
        add_test(NAME kova_terminal_stage1_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_stage1_tests${CMAKE_EXECUTABLE_SUFFIX}")
    endif()

    kova_add_pure_kova_test(kova_terminal_stage2_tests tests/test_terminal_stage2.kova)
    if(WIN32)
        add_dependencies(kova_terminal_stage2_tests_bin kova_terminal_pty_test_child_bin)
        add_test(NAME kova_terminal_stage2_tests
            COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_stage2_tests${CMAKE_EXECUTABLE_SUFFIX}" "--pty-child=${KOVA_PTY_TEST_CHILD_EXE}")
    else()
        add_test(NAME kova_terminal_stage2_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_stage2_tests${CMAKE_EXECUTABLE_SUFFIX}")
    endif()

    kova_add_pure_kova_test(kova_terminal_stage3_tests tests/test_terminal_stage3.kova)
    add_test(NAME kova_terminal_stage3_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_stage3_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_a01_host_tests tests/test_terminal_a01_host.kova)
    if(WIN32)
        add_dependencies(kova_terminal_a01_host_tests_bin kova_terminal_pty_test_child_bin)
        add_test(NAME kova_terminal_a01_host_tests
            COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_a01_host_tests${CMAKE_EXECUTABLE_SUFFIX}" "--pty-child=${KOVA_PTY_TEST_CHILD_EXE}")
    else()
        add_test(NAME kova_terminal_a01_host_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_a01_host_tests${CMAKE_EXECUTABLE_SUFFIX}")
    endif()

    kova_add_pure_kova_test(kova_terminal_input_encoder_tests tests/input_encoder/test_input_encoder_ctest.kova)
    add_test(NAME kova_terminal_input_encoder_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_input_encoder_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_public_surface_font_tests tests/view/test_public_surface_font.kova)
    add_test(NAME kova_terminal_public_surface_font_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_public_surface_font_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_public_desktop_host_tests tests/cli/test_public_desktop_host.kova)
    add_test(NAME kova_terminal_public_desktop_host_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_public_desktop_host_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_a04_config_ime_tests tests/test_terminal_a04_config_ime.kova)
    add_test(NAME kova_terminal_a04_config_ime_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_a04_config_ime_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_a03_scrollback_tests tests/test_terminal_a03_scrollback.kova)
    add_test(NAME kova_terminal_a03_scrollback_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_a03_scrollback_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_vt_editing_scroll_tests tests/vt_editing_scroll/test_vt_editing_scroll_ctest.kova)
    add_test(NAME kova_terminal_vt_editing_scroll_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_vt_editing_scroll_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_custom_glyphs_tests tests/custom_glyphs/test_custom_glyphs_ligatures.kova)
    add_test(NAME kova_terminal_custom_glyphs_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_custom_glyphs_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_chunk_invariance_tests tests/conformance/test_vt_chunk_invariance_and_corpora.kova)
    add_test(NAME kova_terminal_chunk_invariance_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_chunk_invariance_tests${CMAKE_EXECUTABLE_SUFFIX}" "--fixtures=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")

    kova_add_pure_kova_test(kova_terminal_fuzz_defense_tests tests/fuzz/test_vt_fuzz_defense.kova)
    add_test(NAME kova_terminal_fuzz_defense_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_fuzz_defense_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_d03_tabs_splits_tests tests/test_terminal_d03_tabs_splits.kova)
    add_test(NAME kova_terminal_d03_tabs_splits_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_d03_tabs_splits_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_vt_dec_modes_tests tests/vt_dec_modes/test_vt_dec_modes_ctest.kova)
    add_test(NAME kova_terminal_vt_dec_modes_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_vt_dec_modes_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_vi_hints_tests tests/vi_hints/test_vi_copy_and_quick_hints.kova)
    add_test(NAME kova_terminal_vi_hints_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_vi_hints_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_shell_integration_tests tests/shell_integration/test_shell_integration.kova)
    add_test(NAME kova_terminal_shell_integration_tests
        COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_shell_integration_tests${CMAKE_EXECUTABLE_SUFFIX}" "--source-dir=${CMAKE_CURRENT_SOURCE_DIR}")

    kova_add_pure_kova_test(kova_terminal_inspector_tests tests/inspector/test_terminal_inspector_cabi.kova)
    add_test(NAME kova_terminal_inspector_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_inspector_tests${CMAKE_EXECUTABLE_SUFFIX}")

    set(KOVA_SSH_MOCK_CHILD_EXE "${CMAKE_CURRENT_BINARY_DIR}/kova_ssh_mock_child${CMAKE_EXECUTABLE_SUFFIX}")
    add_custom_command(
        OUTPUT "${KOVA_SSH_MOCK_CHILD_EXE}"
        COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache-ssh-mock"
            "${KOVA_TERMINAL_KOVA_BIN}" build
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/ssh/ssh_askpass_mock_child.kova"
            --release --system-libs
            ${KOVA_MUX_LINK_ARGS}
            -o "${KOVA_SSH_MOCK_CHILD_EXE}"
        DEPENDS
            kova_pal_sys
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/ssh/ssh_askpass_mock_child.kova"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM
    )
    add_custom_target(kova_ssh_mock_child_bin ALL DEPENDS "${KOVA_SSH_MOCK_CHILD_EXE}")

    kova_add_pure_kova_test(kova_terminal_ssh_e01_tests tests/ssh/test_ssh_e01_cabi.kova)
    add_dependencies(kova_terminal_ssh_e01_tests_bin kova_ssh_askpass_helper kova_ssh_mock_child_bin)
    add_test(
        NAME kova_terminal_ssh_e01_tests
        COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_ssh_e01_tests${CMAKE_EXECUTABLE_SUFFIX}"
            "--askpass-helper=${KOVA_SSH_ASKPASS_EXE}"
            "--mock-child=${KOVA_SSH_MOCK_CHILD_EXE}"
    )

    kova_add_pure_kova_test(kova_terminal_semantic_lens_tests tests/semantic_lens/test_semantic_data_lens.kova)
    add_test(NAME kova_terminal_semantic_lens_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_semantic_lens_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_vt_colors_sgr_tests tests/vt_colors_sgr/test_vt_colors_sgr_ctest.kova)
    add_test(NAME kova_terminal_vt_colors_sgr_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_vt_colors_sgr_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_command_editor_tests tests/command_editor/test_command_editor.kova)
    if(WIN32)
        add_dependencies(kova_terminal_command_editor_tests_bin kova_terminal_pty_test_child_bin)
        add_test(NAME kova_terminal_command_editor_tests
            COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_command_editor_tests${CMAKE_EXECUTABLE_SUFFIX}" "--pty-child=${KOVA_PTY_TEST_CHILD_EXE}")
    else()
        add_test(NAME kova_terminal_command_editor_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_command_editor_tests${CMAKE_EXECUTABLE_SUFFIX}")
    endif()

    kova_add_pure_kova_test(kova_terminal_sdk_tests tests/sdk/test_terminal_sdk_cabi.kova)
    add_test(
        NAME kova_terminal_sdk_tests
        COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_sdk_tests${CMAKE_EXECUTABLE_SUFFIX}"
            "--source-dir=${CMAKE_CURRENT_SOURCE_DIR}"
    )

    kova_add_pure_kova_test(kova_terminal_c04_graphics_notifications_tests tests/graphics_notifications/test_graphics_notifications.kova)
    add_test(NAME kova_terminal_c04_graphics_notifications_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_c04_graphics_notifications_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_kitty_input_mouse_tests tests/kitty_input_mouse/test_kitty_input_mouse_ctest.kova)
    add_test(NAME kova_terminal_kitty_input_mouse_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_kitty_input_mouse_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_multifont_emoji_tests tests/multifont_emoji/test_multifont_emoji_hidpi.kova)
    add_test(NAME kova_terminal_multifont_emoji_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_multifont_emoji_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_unicode_grapheme_tests tests/unicode_grapheme/test_unicode_grapheme_ctest.kova)
    add_test(NAME kova_terminal_unicode_grapheme_tests COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_unicode_grapheme_tests${CMAKE_EXECUTABLE_SUFFIX}")

    kova_add_pure_kova_test(kova_terminal_mux_daemon_tests tests/mux_daemon/test_mux_daemon_runner.kova)
    add_dependencies(kova_terminal_mux_daemon_tests_bin kova_terminal_mux)
    if(WIN32)
        add_dependencies(kova_terminal_mux_daemon_tests_bin kova_terminal_pty_test_child_bin)
        add_test(
            NAME kova_terminal_mux_daemon_tests
            COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_mux_daemon_tests${CMAKE_EXECUTABLE_SUFFIX}"
                "--mux-bin=${KOVA_TERMINAL_MUX_EXE}"
                "--pty-child=${KOVA_PTY_TEST_CHILD_EXE}"
        )
    else()
        add_test(
            NAME kova_terminal_mux_daemon_tests
            COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_mux_daemon_tests${CMAKE_EXECUTABLE_SUFFIX}"
                "--mux-bin=${KOVA_TERMINAL_MUX_EXE}"
        )
    endif()
    add_test(NAME kova_terminal_mux_cli_smoke COMMAND "${KOVA_TERMINAL_MUX_EXE}" --version)

    kova_add_pure_kova_test(kova_terminal_soak_tests tests/soak/terminal_soak_workload.kova)
    if(WIN32)
        add_dependencies(kova_terminal_soak_tests_bin kova_terminal_pty_test_child_bin)
        add_test(
            NAME kova_terminal_soak_smoke
            COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_soak_tests${CMAKE_EXECUTABLE_SUFFIX}"
                "--duration-sec=2"
                "--pty-child=${KOVA_PTY_TEST_CHILD_EXE}"
        )
    elseif(APPLE)
        add_test(
            NAME kova_terminal_soak_smoke
            COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_soak_tests${CMAKE_EXECUTABLE_SUFFIX}"
                "--duration-sec=10"
                "--sample-interval-sec=1"
        )
    else()
        add_test(
            NAME kova_terminal_soak_smoke
            COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_soak_tests${CMAKE_EXECUTABLE_SUFFIX}"
                "--duration-sec=2"
        )
    endif()
    set_tests_properties(kova_terminal_soak_smoke PROPERTIES LABELS "soak")

    kova_add_pure_kova_test(kova_terminal_warp_bench benchmarks/bench_terminal_warp.kova)
    add_test(NAME kova_terminal_warp_bench COMMAND "${CMAKE_CURRENT_BINARY_DIR}/kova_terminal_warp_bench${CMAKE_EXECUTABLE_SUFFIX}")

    add_test(NAME kova_terminal_cli_smoke COMMAND "${KOVA_TERMINAL_EXE}" --version)
    add_test(NAME kova_terminal_cli_headless_smoke COMMAND "${KOVA_TERMINAL_EXE}" --smoke)
    kova_add_pure_kova_test(kova_terminal_ssh_host_list_plugin_tests tests/plugin/test_ssh_host_list_plugin.kova)
    add_dependencies(kova_terminal_ssh_host_list_plugin_tests_bin terrim_ssh_hosts)
    kova_add_pure_kova_test(kova_terminal_container_list_plugin_tests tests/plugin/test_container_list_plugin.kova)
    add_dependencies(kova_terminal_container_list_plugin_tests_bin terrim_containers)
    add_test(
        NAME kova_terminal_visual_report_tests
        COMMAND "${KOVA_TERMINAL_VISUAL_REPORT_EXE}"
            --out-dir "${CMAKE_CURRENT_BINARY_DIR}/visual-report-test-out"
    )

    find_package(Python3 QUIET COMPONENTS Interpreter)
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
