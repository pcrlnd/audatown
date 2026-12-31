# SPDX-License-Identifier: GPL-3.0-only
# Standalone contract tests. No editor, companion DLL, audio device or Qt required.
cmake_minimum_required(VERSION 3.21)
project(audatown_control_checks LANGUAGES C CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The control host requires 64-bit Windows")
endif()

enable_testing()
add_executable(control_abi ../control_abi.c)
add_executable(control_clock clock.cpp)
add_executable(control_pcm24 ../pcm24_test.cpp)

foreach(target IN ITEMS control_abi control_clock control_pcm24)
    set_target_properties(${target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON
                                              CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
    target_include_directories(${target} PRIVATE ../../../src ../../../src/controlbridge)
    target_compile_definitions(${target} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /utf-8 /UNDEBUG)
    else()
        target_compile_options(${target} PRIVATE -UNDEBUG)
    endif()
    add_test(NAME ${target} COMMAND ${target})
    set_tests_properties(${target} PROPERTIES TIMEOUT 60)
endforeach()
