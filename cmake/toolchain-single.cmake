# Toolchain file for a single-threaded WCLAP build with wasi-sdk (>= 34): non-shared memory, no wasi-threads,
# for web hosts whose pages aren't cross-origin isolated (no SharedArrayBuffer). The threaded build is
# cmake/toolchain-threaded.cmake; both come from the same sources.
#
# Usage: cmake -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-single.cmake ...

set(CMAKE_SYSTEM_NAME WASI)
set(CMAKE_SYSTEM_VERSION 1)
set(CMAKE_SYSTEM_PROCESSOR wasm32)
set(triple wasm32-wasip1)

if(NOT WASI_SDK_PREFIX)
    if(DEFINED ENV{WASI_SDK_PREFIX})
        set(WASI_SDK_PREFIX $ENV{WASI_SDK_PREFIX})
    else()
        set(WASI_SDK_PREFIX "${CMAKE_CURRENT_LIST_DIR}/../.toolchains/wasi-sdk-34") # scripts/fetch-toolchains.sh
    endif()
endif()
# Make the prefix visible to try_compile projects too
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES WASI_SDK_PREFIX)

set(CMAKE_C_COMPILER ${WASI_SDK_PREFIX}/bin/clang)
set(CMAKE_CXX_COMPILER ${WASI_SDK_PREFIX}/bin/clang++)
set(CMAKE_ASM_COMPILER ${WASI_SDK_PREFIX}/bin/clang)
set(CMAKE_AR ${WASI_SDK_PREFIX}/bin/llvm-ar)
set(CMAKE_RANLIB ${WASI_SDK_PREFIX}/bin/llvm-ranlib)
set(CMAKE_C_COMPILER_TARGET ${triple})
set(CMAKE_CXX_COMPILER_TARGET ${triple})
set(CMAKE_ASM_COMPILER_TARGET ${triple})

set(CMAKE_EXECUTABLE_SUFFIX .wasm)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
