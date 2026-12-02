// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/RequireMemory.h"

#include "Luau/Common.h"

#include "lua.h"
#include "lualib.h"

#include <array>
#include <string.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

LUAU_FASTFLAG(LuauCyclicRequireShortCircuit)

struct luarequire_MemorySource
{
    std::unordered_map<std::string, const luarequire_MemoryFile*> files;
    std::unordered_set<std::string> directories;
    luarequire_MemoryOptions options = {};
    std::string chunknamePrefix;

    // Root-relative module or directory path that navigation is currently at; "" is the root.
    std::string current;
};

namespace
{

constexpr std::array<std::string_view, 2> kSuffixes = {".luau", ".lua"};
constexpr std::array<std::string_view, 2> kInitSuffixes = {"/init.luau", "/init.lua"};

enum class Resolution
{
    Module,
    Directory,
    Ambiguous,
    NotFound,
};

struct Resolved
{
    Resolution resolution = Resolution::NotFound;
    const luarequire_MemoryFile* file = nullptr;
};

luarequire_MemorySource& sourceOf(void* ctx)
{
    return *static_cast<luarequire_MemorySource*>(ctx);
}

bool hasSuffix(std::string_view str, std::string_view suffix)
{
    return str.size() >= suffix.size() && str.substr(str.size() - suffix.size()) == suffix;
}

std::string joinPath(const std::string& base, std::string_view name)
{
    return base.empty() ? std::string(name) : base + "/" + std::string(name);
}

const luarequire_MemoryFile* findFile(const luarequire_MemorySource& source, const std::string& path)
{
    auto it = source.files.find(path);
    return it == source.files.end() ? nullptr : it->second;
}

// Mirrors how the file system navigator resolves a module path to a file.
Resolved resolve(const luarequire_MemorySource& source, const std::string& path)
{
    Resolved resolved;

    if (const luarequire_MemoryFile* native = findFile(source, path); native && native->kind == MEMORY_FILE_NATIVE)
        resolved = {Resolution::Module, native};

    std::string_view lastComponent = path;
    if (size_t slash = path.find_last_of('/'); slash != std::string::npos)
        lastComponent.remove_prefix(slash + 1);

    if (lastComponent != "init")
    {
        for (std::string_view suffix : kSuffixes)
        {
            if (const luarequire_MemoryFile* file = findFile(source, path + std::string(suffix)))
            {
                if (resolved.resolution != Resolution::NotFound)
                    return {Resolution::Ambiguous};
                resolved = {Resolution::Module, file};
            }
        }
    }

    if (source.directories.count(path) != 0)
    {
        if (resolved.resolution != Resolution::NotFound)
            return {Resolution::Ambiguous};

        resolved = {Resolution::Directory};
        for (std::string_view suffix : kInitSuffixes)
        {
            std::string initPath = path.empty() ? std::string(suffix.substr(1)) : path + std::string(suffix);
            if (const luarequire_MemoryFile* file = findFile(source, initPath))
            {
                if (resolved.resolution == Resolution::Module)
                    return {Resolution::Ambiguous};
                resolved = {Resolution::Module, file};
            }
        }
    }

    return resolved;
}

std::string modulePathOf(std::string_view filePath)
{
    for (std::string_view suffix : kInitSuffixes)
    {
        if (filePath == suffix.substr(1))
            return "";
        if (hasSuffix(filePath, suffix))
            return std::string(filePath.substr(0, filePath.size() - suffix.size()));
    }
    for (std::string_view suffix : kSuffixes)
    {
        if (hasSuffix(filePath, suffix))
            return std::string(filePath.substr(0, filePath.size() - suffix.size()));
    }
    return std::string(filePath);
}

luarequire_NavigateResult navigateTo(luarequire_MemorySource& source, std::string path)
{
    switch (resolve(source, path).resolution)
    {
    case Resolution::Module:
    case Resolution::Directory:
        source.current = std::move(path);
        return NAVIGATE_SUCCESS;
    case Resolution::Ambiguous:
        return NAVIGATE_AMBIGUOUS;
    case Resolution::NotFound:
        break;
    }
    return NAVIGATE_NOT_FOUND;
}

luarequire_WriteResult write(std::string_view contents, char* buffer, size_t bufferSize, size_t* sizeOut)
{
    *sizeOut = contents.size() + 1;
    if (bufferSize < *sizeOut)
        return WRITE_BUFFER_TOO_SMALL;

    memcpy(buffer, contents.data(), contents.size());
    buffer[contents.size()] = '\0';
    return WRITE_SUCCESS;
}

bool isRequireAllowed(lua_State*, void* ctx, const char* requirerChunkname)
{
    std::string_view chunkname = requirerChunkname;
    return chunkname.substr(0, sourceOf(ctx).chunknamePrefix.size()) == sourceOf(ctx).chunknamePrefix;
}

// The requirer doesn't have to be a file in the source, so a host can require its entry module through
// luarequire_pushproxyrequire with a chunkname such as "@main.luau".
luarequire_NavigateResult reset(lua_State*, void* ctx, const char* requirerChunkname)
{
    luarequire_MemorySource& source = sourceOf(ctx);
    std::string_view chunkname = requirerChunkname;
    if (chunkname.substr(0, source.chunknamePrefix.size()) != source.chunknamePrefix)
        return NAVIGATE_NOT_FOUND;

    chunkname.remove_prefix(source.chunknamePrefix.size());
    source.current = modulePathOf(chunkname);
    return NAVIGATE_SUCCESS;
}

luarequire_NavigateResult jumpToAlias(lua_State*, void* ctx, const char* path)
{
    std::string_view target = path;
    while (!target.empty() && target.front() == '/')
        target.remove_prefix(1);
    return navigateTo(sourceOf(ctx), std::string(target));
}

luarequire_NavigateResult toAliasOverride(lua_State*, void* ctx, const char* aliasUnprefixed)
{
    luarequire_MemorySource& source = sourceOf(ctx);
    if (!source.options.resolve_alias)
        return NAVIGATE_NOT_FOUND;

    const char* target = source.options.resolve_alias(source.options.ctx, aliasUnprefixed);
    if (!target)
        return NAVIGATE_NOT_FOUND;
    return navigateTo(source, target);
}

luarequire_NavigateResult toParent(lua_State*, void* ctx)
{
    std::string& current = sourceOf(ctx).current;
    if (current.empty())
        return NAVIGATE_NOT_FOUND;

    size_t slash = current.find_last_of('/');
    current.resize(slash == std::string::npos ? 0 : slash);
    return NAVIGATE_SUCCESS;
}

luarequire_NavigateResult toChild(lua_State*, void* ctx, const char* name)
{
    luarequire_MemorySource& source = sourceOf(ctx);
    return navigateTo(source, joinPath(source.current, name));
}

bool isModulePresent(lua_State*, void* ctx)
{
    luarequire_MemorySource& source = sourceOf(ctx);
    return resolve(source, source.current).resolution == Resolution::Module;
}

const luarequire_MemoryFile& currentFile(void* ctx)
{
    luarequire_MemorySource& source = sourceOf(ctx);
    Resolved resolved = resolve(source, source.current);
    LUAU_ASSERT(resolved.resolution == Resolution::Module);
    return *resolved.file;
}

luarequire_WriteResult getChunkname(lua_State*, void* ctx, char* buffer, size_t bufferSize, size_t* sizeOut)
{
    return write(sourceOf(ctx).chunknamePrefix + currentFile(ctx).path, buffer, bufferSize, sizeOut);
}

luarequire_WriteResult getLoadname(lua_State*, void* ctx, char* buffer, size_t bufferSize, size_t* sizeOut)
{
    return write(currentFile(ctx).path, buffer, bufferSize, sizeOut);
}

const luarequire_MemoryFile* configFile(const luarequire_MemorySource& source, std::string_view name)
{
    const luarequire_MemoryFile* file = findFile(source, joinPath(source.current, name));
    return file && file->kind == MEMORY_FILE_CONFIG ? file : nullptr;
}

luarequire_ConfigStatus getConfigStatus(lua_State*, void* ctx)
{
    luarequire_MemorySource& source = sourceOf(ctx);
    bool json = configFile(source, ".luaurc") != nullptr;
    bool luau = configFile(source, ".config.luau") != nullptr;
    if (json && luau)
        return CONFIG_AMBIGUOUS;
    if (json)
        return CONFIG_PRESENT_JSON;
    if (luau)
        return CONFIG_PRESENT_LUAU;
    return CONFIG_ABSENT;
}

luarequire_WriteResult getConfig(lua_State*, void* ctx, char* buffer, size_t bufferSize, size_t* sizeOut)
{
    luarequire_MemorySource& source = sourceOf(ctx);
    const luarequire_MemoryFile* file = configFile(source, ".luaurc");
    if (!file)
        file = configFile(source, ".config.luau");
    if (!file)
        return WRITE_FAILURE;
    return write(std::string_view(file->contents, file->size), buffer, bufferSize, sizeOut);
}

int loadFile(lua_State* L, void* ctx, const char*, const char* chunkname, const char* loadname)
{
    luarequire_MemorySource& source = sourceOf(ctx);
    const luarequire_MemoryFile* file = findFile(source, loadname);
    if (!file)
        luaL_error(L, "no module '%s' in memory source", loadname);

    if (file->kind == MEMORY_FILE_NATIVE)
    {
        lua_pushcfunction(L, file->open, loadname);
        lua_call(L, 0, 1);
        return 1;
    }

    // As ReplRequirer: the module runs on a thread created from the main thread, so it doesn't inherit L's environment.
    lua_State* GL = lua_mainthread(L);
    lua_State* ML = lua_newthread(GL);
    lua_xmove(GL, L, 1);
    luaL_sandboxthread(ML);

    int status = 0;
    if (file->kind == MEMORY_FILE_BYTECODE)
    {
        status = luau_load(ML, chunkname, file->contents, file->size, 0);
    }
    else
    {
        if (!source.options.load_source)
            luaL_error(L, "module '%s' is source, but the memory source has no load_source callback", loadname);

        status = source.options.load_source(ML, source.options.ctx, chunkname, file->contents, file->size);
    }

    if (status != 0)
        luaL_error(L, "error loading module '%s': %s", loadname, lua_isstring(ML, -1) ? lua_tostring(ML, -1) : "unknown error");

    if (FFlag::LuauCyclicRequireShortCircuit && lua_usesexport(ML, -1) != 0)
        luarequire_createplaceholder(L);

    status = lua_resume(ML, L, 0);
    if (status == 0)
    {
        if (lua_gettop(ML) != 1)
            luaL_error(L, "module must return a single value");
    }
    else if (status == LUA_YIELD)
    {
        luaL_error(L, "module can not yield");
    }
    else if (!lua_isstring(ML, -1))
    {
        luaL_error(L, "unknown error while running module");
    }
    else
    {
        luaL_error(L, "error while running module: %s", lua_tostring(ML, -1));
    }

    lua_xmove(ML, L, 1);
    lua_remove(L, -2);
    return 1;
}

} // namespace

luarequire_MemorySource* luarequire_newmemorysource(const luarequire_MemoryFile* files, size_t count, const luarequire_MemoryOptions* options)
{
    luarequire_MemorySource* source = new luarequire_MemorySource();
    if (options)
        source->options = *options;
    source->chunknamePrefix = source->options.chunkname_prefix ? source->options.chunkname_prefix : "@";

    source->directories.insert("");
    for (size_t i = 0; i < count; i++)
    {
        std::string path = files[i].path;
        if (!source->files.emplace(path, &files[i]).second)
        {
            delete source;
            return nullptr;
        }

        for (size_t slash = path.find('/'); slash != std::string::npos; slash = path.find('/', slash + 1))
            source->directories.insert(path.substr(0, slash));
    }

    return source;
}

void luarequire_freememorysource(luarequire_MemorySource* source)
{
    delete source;
}

const luarequire_MemoryFile* luarequire_findmemoryfile(const luarequire_MemorySource* source, const char* path)
{
    return findFile(*source, path);
}

void luarequire_memoryconfiginit(luarequire_Configuration* config)
{
    if (!config)
        return;

    config->is_require_allowed = isRequireAllowed;
    config->reset = reset;
    config->jump_to_alias = jumpToAlias;
    config->to_alias_override = toAliasOverride;
    config->to_parent = toParent;
    config->to_child = toChild;
    config->is_module_present = isModulePresent;
    config->get_chunkname = getChunkname;
    config->get_loadname = getLoadname;
    config->get_cache_key = getChunkname;
    config->get_config_status = getConfigStatus;
    config->get_config = getConfig;
    config->load = loadFile;
}
