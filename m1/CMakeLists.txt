cmake_minimum_required(VERSION 3.22)
project(robotjeans_m1 C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(DYNARMIC_DIR "" CACHE PATH "dynarmic source tree (not part of this repository)")
set(DYNARMIC_TESTS OFF CACHE BOOL "")
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "")
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "")
set(DYNARMIC_FRONTENDS "A32" CACHE STRING "")
add_subdirectory(${DYNARMIC_DIR} dynarmic EXCLUDE_FROM_ALL)

# The native reference build of the same kernels.
add_library(bench_native STATIC guest/bench.c)
target_compile_options(bench_native PRIVATE -O2 -ffreestanding -fno-builtin -ffp-contract=off)
target_include_directories(bench_native PUBLIC guest)

add_library(runner STATIC runner/runner.cpp)
target_include_directories(runner PUBLIC runner)
target_link_libraries(runner PUBLIC bench_native dynarmic)

if(ANDROID)
    add_library(m1 SHARED runner/jni.cpp)
    target_link_libraries(m1 runner log)
    target_link_options(m1 PRIVATE -Wl,-z,max-page-size=16384)
else()
    add_executable(m1_host runner/main.cpp)
    target_link_libraries(m1_host runner)
endif()
