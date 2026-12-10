cmake_minimum_required(VERSION 3.20)
project(kova-terminal LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Locate kova-pl/ui public package (consumes only public kova_ui target & C11 ABI header
# include/kova/ffi/kova_app_infra_abi.h; zero coupling to private ui sources).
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

add_library(kova_terminal STATIC
    src/terminal/terminal_vt_abi.cpp
    src/terminal/terminal_vt_v2_abi.cpp
    src/terminal/terminal_vt_v3_abi.cpp
)

target_include_directories(kova_terminal
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${KOVA_UI_DIR}/include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/terminal"
)

target_link_libraries(kova_terminal PUBLIC kova_ui)
set_target_properties(kova_terminal PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(UNIX AND NOT APPLE)
    target_link_libraries(kova_terminal PUBLIC util)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(kova_terminal_stage1_tests tests/test_terminal_stage1.cpp)
    target_link_libraries(kova_terminal_stage1_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_stage1_tests COMMAND kova_terminal_stage1_tests)

    add_executable(kova_terminal_stage2_tests tests/test_terminal_stage2.cpp)
    target_link_libraries(kova_terminal_stage2_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_stage2_tests COMMAND kova_terminal_stage2_tests)

    add_executable(kova_terminal_stage3_tests tests/test_terminal_stage3.cpp)
    target_link_libraries(kova_terminal_stage3_tests PRIVATE kova_terminal)
    add_test(NAME kova_terminal_stage3_tests COMMAND kova_terminal_stage3_tests)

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
