cmake_minimum_required(VERSION 3.22)
project(robotjeans C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(DYNARMIC_DIR "" CACHE PATH "dynarmic source tree (not part of this repository)")
set(DYNARMIC_TESTS OFF CACHE BOOL "")
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "")
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "")
set(DYNARMIC_FRONTENDS "A32" CACHE STRING "")
add_subdirectory(${DYNARMIC_DIR} dynarmic EXCLUDE_FROM_ALL)

set(K ${CMAKE_CURRENT_SOURCE_DIR}/../kernel)
add_library(kernel STATIC ${K}/memory.cpp ${K}/kernel.cpp ${K}/regf.cpp ${K}/sys_memory.cpp
            ${K}/sys_object.cpp ${K}/sys_registry.cpp ${K}/sys_file.cpp ${K}/sys_process.cpp
            ${K}/sys_port.cpp ${K}/sys_window.cpp ${K}/ntoskrnl.cpp)
target_include_directories(kernel PUBLIC ${K})
target_link_libraries(kernel PUBLIC dynarmic)

if(ANDROID)
    add_library(robotjeans SHARED ${K}/jni.cpp)
    target_link_libraries(robotjeans kernel log android EGL GLESv3)
    target_link_options(robotjeans PRIVATE -Wl,-z,max-page-size=16384)
else()
    add_executable(rjrun ${K}/main.cpp)
    target_link_libraries(rjrun kernel)
endif()
