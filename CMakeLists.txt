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
    elseif(DEFINED KOVA_SDK_DIR AND EXISTS "${KOVA_SDK_DIR}/bin/kova")
        set(KOVA_TERMINAL_KOVA_BIN "${KOVA_SDK_DIR}/bin/kova")
    elseif(NOT "$ENV{KOVA_SDK_DIR}" STREQUAL "" AND EXISTS "$ENV{KOVA_SDK_DIR}/bin/kova")
        set(KOVA_TERMINAL_KOVA_BIN "$ENV{KOVA_SDK_DIR}/bin/kova")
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
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/deps/kova-ui")
    file(CREATE_LINK "${KOVA_UI_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/deps/kova-ui" SYMBOLIC)
endif()
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/x/ui")
    file(CREATE_LINK "${KOVA_UI_DIR}/x/ui" "${CMAKE_CURRENT_SOURCE_DIR}/x/ui" SYMBOLIC)
endif()
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/x/infra")
    file(CREATE_LINK "${KOVA_UI_DIR}/x/infra" "${CMAKE_CURRENT_SOURCE_DIR}/x/infra" SYMBOLIC)
endif()

set(_saved_build_testing "${BUILD_TESTING}")
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(KOVA_UI_BUILD_WORKBENCH OFF CACHE BOOL "" FORCE)
set(KOVA_UI_BUILD_TUI OFF CACHE BOOL "" FORCE)
add_subdirectory("${KOVA_UI_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/kova-ui" EXCLUDE_FROM_ALL)
if(_saved_build_testing)
    set(BUILD_TESTING ON CACHE BOOL "" FORCE)
else()
    set(BUILD_TESTING ON CACHE BOOL "" FORCE)
endif()

# 1. Ultra-thin Pure C11 OS PTY / ConPTY PAL (<= 400 LOC total in include/ + src/, 0 C++ lines).
add_library(kova_terminal_pal STATIC
    src/pal/pty_pal_posix.c
    src/pal/pty_pal_win32.c
)
target_include_directories(kova_terminal_pal PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
set_target_properties(kova_terminal_pal PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(UNIX AND NOT APPLE)
    target_link_libraries(kova_terminal_pal PUBLIC util)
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
    src/pal/pty_pal_posix.c
    src/pal/pty_pal_win32.c
)
target_include_directories(kova_terminal
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${KOVA_UI_DIR}/include"
)
target_link_libraries(kova_terminal PUBLIC kova_ui kova_kview_rt kova_ui_runtime)
set_target_properties(kova_terminal PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(UNIX AND NOT APPLE)
    target_link_libraries(kova_terminal PUBLIC util)
endif()

# 3. Standalone Pure-Kova CLI binary (`cmd/kova_terminal/main.kova`).
set(KOVA_TERMINAL_CLI_BIN "${CMAKE_CURRENT_BINARY_DIR}/kova-terminal${CMAKE_EXECUTABLE_SUFFIX}")
add_custom_command(
    OUTPUT "${KOVA_TERMINAL_CLI_BIN}"
    COMMAND "${CMAKE_COMMAND}" -E env "KOVA_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/.kova-cache"
        "${KOVA_TERMINAL_KOVA_BIN}" build
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal/main.kova"
        --system-libs
        "--link-lib=$<TARGET_FILE:kova_terminal_pal>"
        --release
        -o "${KOVA_TERMINAL_CLI_BIN}"
    DEPENDS
        kova_terminal_pal
        "${CMAKE_CURRENT_SOURCE_DIR}/cmd/kova_terminal/main.kova"
        ${KOVA_TERMINAL_PURE_SOURCES}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM
)
add_custom_target(kova_terminal_cli ALL DEPENDS "${KOVA_TERMINAL_CLI_BIN}")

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

    add_executable(kova_terminal_warp_bench benchmarks/bench_terminal_warp.cpp)
    target_include_directories(kova_terminal_warp_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/compat")
    target_link_libraries(kova_terminal_warp_bench PRIVATE kova_terminal)
    add_test(NAME kova_terminal_warp_bench COMMAND kova_terminal_warp_bench)

    add_test(NAME kova_terminal_cli_smoke COMMAND "${KOVA_TERMINAL_CLI_BIN}" --version)

    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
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
endif()
