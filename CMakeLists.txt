cmake_minimum_required(VERSION 3.20)
project(mlp_bench LANGUAGES CXX)

# Default to Release on single-config generators (Ninja / Makefiles)
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_executable(mlp_bench main.cpp)

target_compile_features(mlp_bench PRIVATE cxx_std_20)
set_target_properties(mlp_bench PROPERTIES CXX_EXTENSIONS OFF)

if(MSVC)
    target_compile_options(mlp_bench PRIVATE
            $<$<CONFIG:Release>:/O2>
            /W4
    )
else()
    # -mcpu=native is safer across ARM64 Clang/GCC; -march=native for x86-64
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
        set(NATIVE_ARCH_FLAG -mcpu=native)
    else()
        set(NATIVE_ARCH_FLAG -march=native)
    endif()

    target_compile_options(mlp_bench PRIVATE
            $<$<CONFIG:Release>:-O3 ${NATIVE_ARCH_FLAG}>
            -Wall -Wextra
    )
endif()