// luau.h - Luau C API (subset) used by the executor.
// Roblox does not export these symbols, so every entry point is resolved at
// runtime by signature scanning (see rbx.cpp / sigs.cpp / patterns.h).
//
// Every slot is optional: the executor checks before calling and degrades to a
// smaller feature set instead of dereferencing a null pointer inside the game.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

struct lua_State;

typedef int (*lua_CFunction)(lua_State* L);
typedef int (*lua_Continuation)(lua_State* L, int status);

// Lua/Luau type tags
enum {
    LUA_TNIL = 0,
    LUA_TBOOLEAN = 1,
    LUA_TLIGHTUSERDATA = 2,
    LUA_TNUMBER = 3,
    LUA_TSTRING = 4,
    LUA_TTABLE = 5,
    LUA_TFUNCTION = 6,
    LUA_TUSERDATA = 7,
    LUA_TTHREAD = 8,
};

enum { LUA_MULTRET = -1 };

// Chunk compile / pcall status codes
enum {
    LUA_OK = 0,
    LUA_ERRRUN = 2,
    LUA_ERRSYNTAX = 3,
    LUA_ERRMEM = 4,
    LUA_ERRERR = 5,
};

struct LuauApi {
    // --- state / stack -----------------------------------------------------
    lua_State* (*lua_newthread)(lua_State* L) = nullptr;
    int         (*lua_gettop)(lua_State* L) = nullptr;
    void        (*lua_settop)(lua_State* L, int idx) = nullptr;
    int         (*lua_type)(lua_State* L, int idx) = nullptr;
    const char* (*lua_typename)(lua_State* L, int tp) = nullptr;

    // --- data --------------------------------------------------------------
    const char* (*lua_tolstring)(lua_State* L, int idx, size_t* len) = nullptr;
    int         (*lua_toboolean)(lua_State* L, int idx) = nullptr;
    void        (*lua_getfield)(lua_State* L, int idx, const char* k) = nullptr;
    void        (*lua_getglobal)(lua_State* L, const char* k) = nullptr;

    // --- push --------------------------------------------------------------
    void (*lua_pushnil)(lua_State* L) = nullptr;
    void (*lua_pushnumber)(lua_State* L, double n) = nullptr;
    void (*lua_pushinteger)(lua_State* L, int n) = nullptr;
    void (*lua_pushboolean)(lua_State* L, int b) = nullptr;
    void (*lua_pushlstring)(lua_State* L, const char* s, size_t len) = nullptr;
    void (*lua_pushstring)(lua_State* L, const char* s) = nullptr;
    void (*lua_pushvalue)(lua_State* L, int idx) = nullptr;
    // Luau: pushcclosurek(L, fn, debugname, nupvalues, cont)
    void (*lua_pushcclosurek)(lua_State* L, lua_CFunction fn, const char* debugname,
                              int nup, lua_Continuation cont) = nullptr;
    void (*lua_createtable)(lua_State* L, int narr, int nrec) = nullptr;

    // --- set ---------------------------------------------------------------
    void (*lua_setfield)(lua_State* L, int idx, const char* k) = nullptr;
    void (*lua_setglobal)(lua_State* L, const char* k) = nullptr;

    // --- call --------------------------------------------------------------
    // Luau: luau_load(L, chunkname, data, size, env) -> 0 on success
    int (*luau_load)(lua_State* L, const char* chunkname, const char* data,
                     size_t size, int env) = nullptr;
    int (*lua_pcall)(lua_State* L, int nargs, int nresults, int errfunc) = nullptr;

    // --- metatable (C-level, skips __metatable string key on get) ----------
    // lua_getmetatable: pushes metatable of obj at idx; returns 0 (no MT) or 1.
    // lua_setmetatable: pops top-of-stack and sets as MT of obj at idx; still
    //   rejects when the existing MT has a __metatable field (use a Roblox-
    //   specific raw write for full bypass on protected objects).
    int  (*lua_getmetatable)(lua_State* L, int idx) = nullptr;
    int  (*lua_setmetatable)(lua_State* L, int idx) = nullptr;

    // --- number coercions --------------------------------------------------
    int (*lua_tointeger)(lua_State* L, int idx) = nullptr;

    // --- Roblox extensions (resolved from sigs.ini when present) -----------
    // lua_setreadonly / lua_getreadonly: Roblox's table lock API.
    void (*lua_setreadonly)(lua_State* L, int idx, int enabled) = nullptr;
    int  (*lua_getreadonly)(lua_State* L, int idx) = nullptr;

    // ScriptContext identity control.  Prototype observed in recent
    // Studio/client builds; adjust sigs.ini if your build differs.
    void (*rbx_setidentity)(lua_State* L, int level) = nullptr;
    int  (*rbx_getidentity)(lua_State* L) = nullptr;

    // --- capability checks -------------------------------------------------
    // Minimum needed to run anything at all: compile a chunk and call it.
    bool CoreReady() const { return luau_load != nullptr && lua_pcall != nullptr; }

    // Enough to fetch globals and move values around.
    bool StackReady() const {
        return lua_gettop && lua_settop && lua_type && lua_pushvalue &&
               lua_getglobal && lua_getfield && lua_tolstring;
    }

    // Enough to hand the chunk to task.spawn (yield-safe path).
    bool SpawnReady() const { return CoreReady() && StackReady(); }

    // Enough to inject print / warn / getgenv and a generator of our own.
    bool EnvReady() const {
        return lua_pushcclosurek && lua_setglobal && lua_getglobal &&
               lua_type && lua_tolstring && lua_createtable && lua_settop;
    }

    // Extension capability checks (optional; each guarded at install time).
    bool MetatableReady() const { return lua_getmetatable && lua_setmetatable; }
    bool ReadonlyReady()  const { return lua_setreadonly && lua_getreadonly; }
    bool IdentityReady()  const { return rbx_setidentity && rbx_getidentity &&
                                         lua_tointeger && lua_pushinteger; }

    int ResolvedCount() const;
    int MissingCount() const;
};

extern LuauApi luau;
