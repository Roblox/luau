// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Require.h"

#include "lua.h"

#include <stddef.h>

////////////////////////////////////////////////////////////////////////////////
//
// An in-memory module source for require-by-string: a fixed list of files that
// require navigates exactly as it would a directory tree on disk.
//
// Paths are relative to the source's root and use '/' separators, for example
// "lib/init.luau" or "lib/.luaurc". As on disk, "x.luau" or "x.lua" is module
// "x", a directory "x" containing "init.luau" or "init.lua" is also module "x",
// and having both is ambiguous. Configuration files apply to the directory
// that contains them.
//
// Modules loaded from the source run on their own sandboxed thread, as the
// REPL's requirer does.
//
////////////////////////////////////////////////////////////////////////////////

typedef enum luarequire_MemoryFileKind
{
    // Luau source, loaded with luarequire_MemoryOptions::load_source.
    MEMORY_FILE_SOURCE,
    // Bytecode produced by luau_compile, loaded with luau_load.
    MEMORY_FILE_BYTECODE,
    // A .luaurc (JSON) or .config.luau configuration file.
    MEMORY_FILE_CONFIG,
    // A module implemented in C. Its path has no extension, e.g. "lib/native".
    MEMORY_FILE_NATIVE,
} luarequire_MemoryFileKind;

typedef struct luarequire_MemoryFile
{
    const char* path;
    const char* contents;
    size_t size;
    luarequire_MemoryFileKind kind;
    // Opens a MEMORY_FILE_NATIVE module, pushing its value. Ignored for other kinds.
    lua_CFunction open;
} luarequire_MemoryFile;

typedef struct luarequire_MemoryOptions
{
    // Passed to the callbacks below.
    void* ctx;

    // Prefix of the chunknames given to modules from this source, and of the
    // chunknames this source accepts requires from. Defaults to "@".
    const char* chunkname_prefix;

    // Compiles and loads a MEMORY_FILE_SOURCE file onto ML, the module's
    // thread, with the host's compile options. Returns luau_load's result: 0
    // with the function pushed, or nonzero with an error message pushed.
    // Required if any file is MEMORY_FILE_SOURCE.
    int (*load_source)(lua_State* ML, void* ctx, const char* chunkname, const char* source, size_t size);

    // Returns the root-relative path an alias points to (e.g. "std" for
    // "@std"), checked before configuration files, or NULL to use them. Can be
    // left undefined.
    const char* (*resolve_alias)(void* ctx, const char* alias_unprefixed);
} luarequire_MemoryOptions;

typedef struct luarequire_MemorySource luarequire_MemorySource;

// Creates a source over `files`, which must outlive it; paths are indexed when
// the source is created, contents are read in place. `options` is copied and
// can be NULL. Returns NULL if a path is listed twice.
LUALIB_API luarequire_MemorySource* luarequire_newmemorysource(
    const luarequire_MemoryFile* files,
    size_t count,
    const luarequire_MemoryOptions* options
);

LUALIB_API void luarequire_freememorysource(luarequire_MemorySource* source);

// Returns the file at `path` (a loadname passed to load, for hosts that load
// modules themselves), or NULL.
LUALIB_API const luarequire_MemoryFile* luarequire_findmemoryfile(const luarequire_MemorySource* source, const char* path);

// A luarequire_Configuration_init that fills in every callback from a memory
// source. Pass the source as `ctx` to luaopen_require or luarequire_pushrequire.
// A host combining several module sources can also call these callbacks from
// its own configuration for the paths that belong to this source.
//
// The source keeps the current navigation state, so it must be used by one
// lua_State at a time.
LUALIB_API void luarequire_memoryconfiginit(luarequire_Configuration* config);
