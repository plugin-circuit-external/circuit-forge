# Toolchain file for a threaded WCLAP build with wasi-sdk (>= 34).
#
# wasi-sdk 34 still ships share/cmake/wasi-sdk-pthread.cmake with the triple
# wasm32-wasi-threads, an alias wasi-sdk 34 removed, so we keep our own copy
# with the wasm32-wasip1-threads triple.
#
# Usage: cmake -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-threaded.cmake -DWASI_SDK_PREFIX=/path/to/wasi-sdk ...

set(CMAKE_SYSTEM_NAME WASI)
set(CMAKE_SYSTEM_VERSION 1)
set(CMAKE_SYSTEM_PROCESSOR wasm32)
set(triple wasm32-wasip1-threads)

if(NOT WASI_SDK_PREFIX)
    if(DEFINED ENV{WASI_SDK_PREFIX})
        set(WASI_SDK_PREFIX $ENV{WASI_SDK_PREFIX})
    else()
        message(FATAL_ERROR "Set WASI_SDK_PREFIX to the wasi-sdk install directory")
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

# Threads: shared memory, atomics, bulk memory. The memory must be imported for
# wasi-threads (the host instantiates every thread against the same memory) and
# exported for WASI.
set(CMAKE_C_FLAGS_INIT "-pthread")
set(CMAKE_CXX_FLAGS_INIT "-pthread")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-pthread -Wl,--import-memory -Wl,--export-memory")
set(CMAKE_EXECUTABLE_SUFFIX .wasm)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
