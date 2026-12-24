// A file system in the module's own memory. A WCLAP has no files: with memfs.cpp linked, `/` is a writable folder that
// lives as long as the module, so plugins that unpack, cache or read their resources by path run unchanged
// (fopen, open, stat, readdir, std::filesystem). circuit_forge_memfs(<target> ...) in cmake/circuit-forge.cmake links it
// and embeds files. Every call takes a mutex and may allocate: main thread only, like files anywhere.
#pragma once

#include <cstddef>

namespace wclap_memfs
{
/** Puts a file at an absolute path, creating its folders. The bytes are not copied until somebody writes to the file:
    they have to outlive the module. */
void add (const char* path, const void* data, std::size_t size);
}
