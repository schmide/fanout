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
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        # clang-cl on Windows needs /clang: to forward GNU-style flags
        set(NO_VEC_FLAGS /clang:-fno-vectorize /clang:-fno-slp-vectorize)
    else()
        set(NO_VEC_FLAGS /Qvec-)
    endif()

    target_compile_options(mlp_bench PRIVATE
            $<$<CONFIG:Release>:/O2>
            $<$<CONFIG:Release>:${NO_VEC_FLAGS}>
            /W4
    )
else()
    # -mcpu=native is safer across ARM64 Clang/GCC; -march=native for x86-64
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
        set(NATIVE_ARCH_FLAG -mcpu=native)
    else()
        set(NATIVE_ARCH_FLAG -march=native)
    endif()

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(NO_VEC_FLAGS -fno-vectorize -fno-slp-vectorize)
    else()
        set(NO_VEC_FLAGS -fno-tree-vectorize)
    endif()

    target_compile_options(mlp_bench PRIVATE
            $<$<CONFIG:Release>:-O3>
            $<$<CONFIG:Release>:${NATIVE_ARCH_FLAG}>
            $<$<CONFIG:Release>:${NO_VEC_FLAGS}>
            -Wall -Wextra
    )
endif()