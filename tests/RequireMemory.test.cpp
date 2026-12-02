// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/RequireMemory.h"

#include "lua.h"
#include "luacode.h"
#include "lualib.h"

#include "doctest.h"

#include <deque>
#include <stdlib.h>
#include <optional>
#include <string>
#include <vector>

namespace
{

int loadSource(lua_State* ML, void*, const char* chunkname, const char* source, size_t size)
{
    size_t bytecodeSize = 0;
    char* bytecode = luau_compile(source, size, nullptr, &bytecodeSize);
    int status = luau_load(ML, chunkname, bytecode, bytecodeSize, 0);
    free(bytecode);
    return status;
}

int openSeven(lua_State* L)
{
    lua_pushnumber(L, 7);
    return 1;
}

struct MemoryRequireFixture
{
    std::deque<std::string> contents;
    std::vector<luarequire_MemoryFile> files;
    luarequire_MemoryOptions options = {};
    luarequire_MemorySource* source = nullptr;
    lua_State* L = nullptr;

    MemoryRequireFixture()
    {
        options.load_source = loadSource;
    }

    ~MemoryRequireFixture()
    {
        if (L)
            lua_close(L);
        luarequire_freememorysource(source);
    }

    void add(const char* path, std::string text, luarequire_MemoryFileKind kind = MEMORY_FILE_SOURCE)
    {
        const std::string& stored = contents.emplace_back(std::move(text));
        files.push_back({path, stored.data(), stored.size(), kind, nullptr});
    }

    void addBytecode(const char* path, const std::string& text)
    {
        size_t size = 0;
        char* bytecode = luau_compile(text.data(), text.size(), nullptr, &size);
        add(path, std::string(bytecode, size), MEMORY_FILE_BYTECODE);
        free(bytecode);
    }

    void addNative(const char* path, lua_CFunction open)
    {
        files.push_back({path, nullptr, 0, MEMORY_FILE_NATIVE, open});
    }

    void build()
    {
        source = luarequire_newmemorysource(files.data(), files.size(), &options);
        REQUIRE(source);

        L = luaL_newstate();
        luaL_openlibs(L);
        luaopen_require(L, luarequire_memoryconfiginit, source);
        luaL_sandbox(L);
    }

    // Requires `path` as if from a module "main.luau" at the source's root, leaving the result or error on the stack.
    bool require(const char* path)
    {
        luarequire_pushproxyrequire(L, luarequire_memoryconfiginit, source);
        lua_pushstring(L, path);
        lua_pushstring(L, "@main.luau");
        return lua_pcall(L, 2, 1, 0) == LUA_OK;
    }

    std::optional<std::string> requireString(const char* path)
    {
        bool ok = require(path);
        std::optional<std::string> result;
        if (ok && lua_isstring(L, -1))
            result = lua_tostring(L, -1);
        lua_pop(L, 1);
        return result;
    }

    std::string requireError(const char* path)
    {
        bool ok = require(path);
        std::string message = ok ? "" : lua_tostring(L, -1);
        lua_pop(L, 1);
        return message;
    }
};

} // namespace

TEST_SUITE_BEGIN("RequireMemoryTests");

TEST_CASE_FIXTURE(MemoryRequireFixture, "RequiresByRelativePath")
{
    add("a.luau", "return require('./b') .. 'a'");
    add("b.luau", "return 'b'");
    build();

    CHECK_EQ(requireString("./a"), "ba");
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "InitModulesAndSelf")
{
    add("lib/init.luau", "return require('@self/helper')");
    add("lib/helper.luau", "return require('../other')");
    add("other.lua", "return 'other'");
    build();

    CHECK_EQ(requireString("./lib"), "other");
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "AmbiguousModule")
{
    add("a.luau", "return 'file'");
    add("a/init.luau", "return 'directory'");
    build();

    CHECK(requireError("./a").find("ambiguous") != std::string::npos);
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "MissingModule")
{
    add("a.luau", "return 'a'");
    build();

    CHECK(!requireError("./missing").empty());
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "DirectoryWithoutInitIsNotAModule")
{
    add("dir/a.luau", "return 'a'");
    build();

    CHECK(!requireError("./dir").empty());
    CHECK_EQ(requireString("./dir/a"), "a");
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "AliasesFromLuaurc")
{
    add(".luaurc", R"({ "aliases": { "util": "./tools/util" } })", MEMORY_FILE_CONFIG);
    add("tools/util.luau", "return 'util'");
    add("a.luau", "return require('@util')");
    build();

    CHECK_EQ(requireString("./a"), "util");
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "LuaurcAppliesToItsDirectory")
{
    add("nested/.luaurc", R"({ "aliases": { "dep": "./dep" } })", MEMORY_FILE_CONFIG);
    add("nested/dep.luau", "return 'dep'");
    add("nested/a.luau", "return require('@dep')");
    add("b.luau", "return require('@dep')");
    build();

    CHECK_EQ(requireString("./nested/a"), "dep");
    CHECK(!requireError("./b").empty());
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "AliasesFromConfigLuau")
{
    add(".config.luau", "return { luau = { aliases = { util = './util' } } }", MEMORY_FILE_CONFIG);
    add("util.luau", "return 'util'");
    add("a.luau", "return require('@util')");
    build();

    CHECK_EQ(requireString("./a"), "util");
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "ResolveAliasHook")
{
    options.resolve_alias = [](void*, const char* alias) -> const char*
    {
        return std::string(alias) == "std" ? "libs/std" : nullptr;
    };
    add("libs/std/init.luau", "return 'std'");
    add("a.luau", "return require('@std')");
    build();

    CHECK_EQ(requireString("./a"), "std");
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "BytecodeAndNativeModules")
{
    addBytecode("compiled.luau", "return 'compiled'");
    addNative("native/seven", openSeven);
    add("a.luau", "return require('./compiled') .. require('./native/seven')");
    build();

    CHECK_EQ(requireString("./a"), "compiled7");
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "ModulesAreCached")
{
    add("a.luau", "return {}");
    add("b.luau", "return require('./a') == require('./a')");
    build();

    REQUIRE(require("./b"));
    CHECK(lua_toboolean(L, -1));
    lua_pop(L, 1);
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "ModulesRunSandboxed")
{
    add("a.luau", "leaked = true return true");
    add("b.luau", "require('./a') return leaked == nil");
    build();

    REQUIRE(require("./b"));
    CHECK(lua_toboolean(L, -1));
    lua_pop(L, 1);
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "RequiresOnlyFromItsChunknames")
{
    options.chunkname_prefix = "@bundle/";
    add("a.luau", "return 'a'");
    build();

    luarequire_pushproxyrequire(L, luarequire_memoryconfiginit, source);
    lua_pushstring(L, "./a");
    lua_pushstring(L, "@elsewhere/main.luau");
    CHECK(lua_pcall(L, 2, 1, 0) != LUA_OK);
    lua_pop(L, 1);

    luarequire_pushproxyrequire(L, luarequire_memoryconfiginit, source);
    lua_pushstring(L, "./a");
    lua_pushstring(L, "@bundle/main.luau");
    REQUIRE(lua_pcall(L, 2, 1, 0) == LUA_OK);
    CHECK_EQ(std::string(lua_tostring(L, -1)), "a");
    lua_pop(L, 1);
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "SourceWithoutLoadSourceCallback")
{
    options.load_source = nullptr;
    add("a.luau", "return 'a'");
    build();

    CHECK(requireError("./a").find("load_source") != std::string::npos);
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "ModuleThatFailsToLoad")
{
    add("a.luau", "return (");
    build();

    CHECK(requireError("./a").find("error loading module 'a.luau'") != std::string::npos);
}

TEST_CASE_FIXTURE(MemoryRequireFixture, "FindsFilesByLoadname")
{
    add("lib/init.luau", "return 'lib'");
    build();

    const luarequire_MemoryFile* file = luarequire_findmemoryfile(source, "lib/init.luau");
    REQUIRE(file);
    CHECK_EQ(std::string(file->contents, file->size), "return 'lib'");
    CHECK(luarequire_findmemoryfile(source, "lib") == nullptr);
}

TEST_CASE("DuplicatePathsAreRejected")
{
    luarequire_MemoryFile files[] = {
        {"a.luau", "return 1", 8, MEMORY_FILE_SOURCE, nullptr},
        {"a.luau", "return 2", 8, MEMORY_FILE_SOURCE, nullptr},
    };
    CHECK(luarequire_newmemorysource(files, 2, nullptr) == nullptr);
}

TEST_SUITE_END();
