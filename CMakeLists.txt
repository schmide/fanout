cmake_minimum_required(VERSION 3.20)
project(mlp_bench LANGUAGES CXX)

# Default to Release on single-config generators (Ninja / Makefiles)
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_executable(mlp_bench main.cpp
        mlp_report.h)

target_compile_features(mlp_bench PRIVATE cxx_std_20)
set_target_properties(mlp_bench PROPERTIES CXX_EXTENSIONS OFF)

target_compile_definitions(mlp_bench PRIVATE
        MLP_DEFAULT_OUT="${CMAKE_SOURCE_DIR}/data/latest_run.js"
)

if(MSVC)
    set(WARN_FLAGS /W4)
    set(RELEASE_FLAGS /O2)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        # clang-cl on Windows needs /clang: to forward GNU-style flags
        list(APPEND RELEASE_FLAGS /clang:-march=native /clang:-fno-vectorize /clang:-fno-slp-vectorize)
    else()
        list(APPEND RELEASE_FLAGS /Qvec-)
    endif()
else()
    set(WARN_FLAGS -Wall -Wextra)
    set(RELEASE_FLAGS -O3)

    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
        list(APPEND RELEASE_FLAGS -mcpu=native)
    else()
        list(APPEND RELEASE_FLAGS -march=native)
    endif()

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        # Clang emits microcoded vpgatherqq on Zen 5 unless both vectorizers are disabled
        list(APPEND RELEASE_FLAGS -fno-vectorize -fno-slp-vectorize)
    endif()
endif()

target_compile_options(mlp_bench PRIVATE
        ${WARN_FLAGS}
        "$<$<CONFIG:Release>:${RELEASE_FLAGS}>"
)