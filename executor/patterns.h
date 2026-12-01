// patterns.h - compiled-in fallback signatures.
//
// Nothing here has to be edited to update the executor: at runtime the DLL
// reads sigs.ini (see sigs.h) and that file wins. These entries are only used
// when the key is missing from the runtime table, which makes it possible to
// ship a "hardcoded" build for a single Roblox version as well.
//
// Each entry is { "key", "pattern" }. A pattern is either
//   * a byte string with wildcards:  48 89 5C 24 ? 57 48 83 EC ? ...
//   * an RVA from the module base:   0x39C8E0
//   * a relative reference:          @luau_load+0x1A2C  /  @lua_pcall-0x40
//
// Leave a pattern empty ("") and the resolver reports it as missing instead of
// failing the whole attach.
//
// docs/FINDING_SIGS.md explains how to dump each one for the version you run.
#pragma once

namespace sig {

struct DefaultPattern {
    const char* key;
    const char* pattern;
};

// clang-format off
constexpr DefaultPattern kDefaults[] = {
    // core (minimum to execute anything)
    {"luau_load",          ""},
    {"lua_pcall",          ""},

    // stack / state
    {"lua_gettop",         ""},
    {"lua_settop",         ""},
    {"lua_type",           ""},
    {"lua_typename",       ""},
    {"lua_newthread",      ""},

    // values
    {"lua_tolstring",      ""},
    {"lua_toboolean",      ""},
    {"lua_getglobal",      ""},
    {"lua_getfield",       ""},
    {"lua_setglobal",      ""},
    {"lua_setfield",       ""},
    {"lua_pushnil",        ""},
    {"lua_pushnumber",     ""},
    {"lua_pushinteger",    ""},
    {"lua_pushboolean",    ""},
    {"lua_pushlstring",    ""},
    {"lua_pushstring",     ""},
    {"lua_pushvalue",      ""},
    {"lua_pushcclosurek",  ""},
    {"lua_createtable",    ""},

    // scheduler hook: TaskScheduler::step(self, tag, dt, now)
    {"task_step",          ""},

    // --- optional identity / metatable extensions (sigs.ini only) ---------
    // Standard Luau (open-source binary; offsets differ per Roblox build).
    {"lua_getmetatable",   ""},
    {"lua_setmetatable",   ""},
    {"lua_tointeger",      ""},

    // Roblox-specific extensions; not present in vanilla Luau builds.
    {"lua_setreadonly",    ""},
    {"lua_getreadonly",    ""},

    // ScriptContext identity control (varies significantly per build).
    {"rbx_setidentity",    ""},
    {"rbx_getidentity",    ""},
};
// clang-format on

// Only used when both `lua_pcall` and `lua_pcall_from_load` are absent: RVA
// delta from luau_load to lua_pcall for this exact build (0 = disabled).
constexpr int LUA_PCALL_FROM_LOAD = 0;

// ScriptContext identity field. Writing 7 (or 8) here gives the thread
// "script" level permissions. Version specific, resolved separately.
constexpr int SCRIPT_CONTEXT_IDENTITY = 0;

}  // namespace sig
