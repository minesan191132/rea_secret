#include "env.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>

#include "errline.h"
#include "luau.h"
#include "obf.h"

namespace env {
namespace {

std::string g_lastError;
std::mutex g_errMutex;
std::atomic<bool> g_captures{false};

void SetError(const std::string& e) {
    std::lock_guard<std::mutex> lock(g_errMutex);
    g_lastError = e;
}

const char* TypeNameOf(lua_State* L, int idx) {
    if (luau.lua_typename && luau.lua_type) {
        if (const char* n = luau.lua_typename(L, luau.lua_type(L, idx))) return n;
    }
    if (!luau.lua_type) return "value";
    switch (luau.lua_type(L, idx)) {
        case LUA_TNIL: return "nil";
        case LUA_TBOOLEAN: return "boolean";
        case LUA_TNUMBER: return "number";
        case LUA_TSTRING: return "string";
        case LUA_TTABLE: return "table";
        case LUA_TFUNCTION: return "function";
        case LUA_TUSERDATA: return "userdata";
        case LUA_TTHREAD: return "thread";
        default: return "value";
    }
}

// Joins the string arguments on the stack with tabs, like Roblox's print.
std::string ConcatArgs(lua_State* L) {
    if (!luau.lua_gettop) return "<print needs lua_gettop>";
    const int n = luau.lua_gettop(L);
    std::string out;
    for (int i = 1; i <= n; ++i) {
        const int t = luau.lua_type ? luau.lua_type(L, i) : LUA_TSTRING;
        if (i > 1) out += '\t';

        if (t == LUA_TSTRING || t == LUA_TNUMBER) {
            size_t len = 0;
            const char* s = luau.lua_tolstring ? luau.lua_tolstring(L, i, &len) : nullptr;
            if (s) {
                out.append(s, len);
                continue;
            }
        } else if (t == LUA_TBOOLEAN) {
            out += luau.lua_toboolean && luau.lua_toboolean(L, i) ? "true" : "false";
            continue;
        } else if (t == LUA_TNIL) {
            out += "nil";
            continue;
        }
        out += std::string("<") + TypeNameOf(L, i) + ">";
    }
    return out;
}

int PrintImpl(lua_State* L) {
    const std::string s = ConcatArgs(L);
    printf("%s\n", s.c_str());
    fflush(stdout);
    return 0;
}

int WarnImpl(lua_State* L) {
    const std::string s = ConcatArgs(L);
    printf("%s %s\n", OB("[warn]").c_str(), s.c_str());
    fflush(stdout);
    return 0;
}

// loadstring(src) -> compiled chunk in the game's global env. Roblox disables
// the stock loadstring in most published places, so expose ours when the
// closure/global API is available. Returns the error object on compile failure
// (standard Luau behaviour: loadstring returns nil, err).
int LoadstringImpl(lua_State* L) {
    size_t len = 0;
    const char* src = luau.lua_tolstring ? luau.lua_tolstring(L, 1, &len) : nullptr;
    if (!src) {
        if (luau.lua_pushnil) luau.lua_pushnil(L);
        return luau.lua_pushnil ? 1 : 0;
    }
    // Chunk name is user visible in every traceback, so it must not spell out
    // the tool that compiled it.
    const std::string chunkname = OB("@loadstring");
    if (luau.luau_load(L, chunkname.c_str(), src, len, 0) != 0) {
        if (luau.lua_pushnil && luau.lua_pushvalue) {
            luau.lua_pushnil(L);        // f = nil
            luau.lua_pushvalue(L, -2);  // err = message from luau_load
            return 2;
        }
        return 1;
    }
    return 1;      // compiled chunk
}

// The table behind getgenv() used to live under a global named after the
// tool - a free signature for anything walking the game's global table.
// Pick a name once per injection instead; scripts only ever reach it through
// the `getgenv` function, so nothing about the API changes.
const std::string& GenvKey() {
    static const std::string key = [] {
        char buf[32];
        const unsigned long long seed =
            (static_cast<unsigned long long>(GetCurrentProcessId()) << 32) ^
            GetTickCount64();
        snprintf(buf, sizeof(buf), "_%016llx", seed & 0xFFFFFFFFFFFFULL);
        return std::string(buf);
    }();
    return key;
}

// getgenv() -> shared table scripts use to talk to each other.
int GetgenvImpl(lua_State* L) {
    const std::string& key = GenvKey();
    luau.lua_getglobal(L, key.c_str());
    if (luau.lua_type(L, -1) != LUA_TTABLE) {
        luau.lua_settop(L, -2);  // drop the nil
        luau.lua_createtable(L, 0, 0);
        luau.lua_pushvalue(L, -1);
        luau.lua_setglobal(L, key.c_str());
    }
    return 1;
}

void SetGlobal(lua_State* L, const char* name, lua_CFunction fn) {
    luau.lua_pushcclosurek(L, fn, name, 0, nullptr);
    luau.lua_setglobal(L, name);
}

// Fallback path: no lua_getglobal / lua_pushvalue available, so the source is
// compiled as one chunk that hands the body to task.spawn itself. That prepends
// a line, so every location Luau reports would be +1 - PopError runs it through
// errline::UnwrapLines to put it back (see executor/errline.h).
std::string WrapForSpawn(const std::string& src) {
    std::string out;
    out.reserve(src.size() + 48);
    out += "task.spawn(function()\n";
    out += src;
    out += "\nend)\n";
    return out;
}

// Pops the error object and formats it. `wrapped` says the source handed to
// luau_load was the fallback spawn wrapper, whose leading
// "task.spawn(function()\n" line makes every location one too high - the line
// is put back *before* the "[stage] " prefix goes on, while the message still
// starts with Luau's own "<chunk>:<line>:" location.
std::string PopError(lua_State* L, const char* stage, const std::string& chunkname = std::string(),
                     bool wrapped = false) {
    std::string msg;
    if (luau.lua_tolstring) {
        size_t len = 0;
        if (const char* s = luau.lua_tolstring(L, -1, &len)) msg.assign(s, len);
    }
    if (msg.empty()) {
        msg = "unknown error";
    } else if (wrapped) {
        msg = errline::UnwrapLines(chunkname, msg);
    }
    return std::string("[") + stage + "] " + msg;
}

}  // namespace

// Luau keeps the *pointer* handed to lua_pushcclosurek as the closure's
// debug name, so a decrypted literal must outlive the statement. Copies go
// into a pool that lives for the rest of the process (heap, never in the
// module's own pages) and the caller gets a stable c_str().
const char* Pooled(const std::string& s) {
    static std::deque<std::string> pool;
    pool.push_back(s);  // deque: elements are never relocated by push_back
    return pool.back().c_str();
}

// --- identity / metatable API -------------------------------------------

// getrawmetatable(val) → table or nil
// Calls the C-level lua_getmetatable, which skips the __metatable string-key
// check that guards the script-level getmetatable.
int GetrawmetatableImpl(lua_State* L) {
    if (!luau.lua_getmetatable) {
        if (luau.lua_pushnil) luau.lua_pushnil(L);
        return 1;
    }
    if (!luau.lua_getmetatable(L, 1)) {
        if (luau.lua_pushnil) luau.lua_pushnil(L);
        return 1;
    }
    return 1;
}

// setrawmetatable(obj, mt|nil) → obj
// Sets the metatable at the C level.  Note: lua_setmetatable still rejects
// if the existing MT has a __metatable field (a Roblox Instance does).  A
// true raw write for those requires a direct struct-level patch; that path
// needs struct offsets derived from the specific build.
int SetrawmetatableImpl(lua_State* L) {
    if (!luau.lua_setmetatable || !luau.lua_pushvalue) return 0;
    if (!luau.lua_gettop) return 0;
    // Ensure exactly 2 values on the stack: obj(1) mt(2).
    const int n = luau.lua_gettop(L);
    if (n < 1) return 0;
    if (n < 2) {
        if (luau.lua_pushnil) luau.lua_pushnil(L);
    } else if (n > 2) {
        luau.lua_settop(L, 2);
    }
    // lua_setmetatable(L, 1): pops top (-1 == mt) and sets it on obj at idx 1.
    luau.lua_setmetatable(L, 1);
    luau.lua_pushvalue(L, 1);
    return 1;
}

// setreadonly(table, bool)
int SetreadonlyImpl(lua_State* L) {
    if (!luau.lua_setreadonly || !luau.lua_toboolean || !luau.lua_gettop) return 0;
    if (luau.lua_gettop(L) < 2) return 0;
    const int enabled = luau.lua_toboolean(L, 2);
    luau.lua_setreadonly(L, 1, enabled);
    return 0;
}

// getreadonly(table) → bool
int GetreadonlyImpl(lua_State* L) {
    if (!luau.lua_getreadonly || !luau.lua_pushboolean) {
        if (luau.lua_pushboolean) luau.lua_pushboolean(L, 0);
        return 1;
    }
    luau.lua_pushboolean(L, luau.lua_getreadonly(L, 1));
    return 1;
}

// setidentity(level) — sets the script identity level for the current thread.
int SetidentityImpl(lua_State* L) {
    if (!luau.rbx_setidentity || !luau.lua_tointeger) return 0;
    luau.rbx_setidentity(L, luau.lua_tointeger(L, 1));
    return 0;
}

// getidentity() → int
int GetidentityImpl(lua_State* L) {
    if (!luau.lua_pushinteger) return 0;
    luau.lua_pushinteger(L, luau.rbx_getidentity ? luau.rbx_getidentity(L) : 0);
    return 1;
}

static void InstallImpl(lua_State* L) {
    SetGlobal(L, Pooled(OB("print")), PrintImpl);
    SetGlobal(L, Pooled(OB("warn")), WarnImpl);
    SetGlobal(L, Pooled(OB("loadstring")), LoadstringImpl);
    SetGlobal(L, Pooled(OB("getgenv")), GetgenvImpl);

    if (luau.MetatableReady()) {
        SetGlobal(L, Pooled(OB("getrawmetatable")), GetrawmetatableImpl);
        SetGlobal(L, Pooled(OB("setrawmetatable")), SetrawmetatableImpl);
    }
    if (luau.ReadonlyReady()) {
        SetGlobal(L, Pooled(OB("setreadonly")), SetreadonlyImpl);
        SetGlobal(L, Pooled(OB("getreadonly")), GetreadonlyImpl);
    }
    if (luau.IdentityReady()) {
        SetGlobal(L, Pooled(OB("setidentity")), SetidentityImpl);
        SetGlobal(L, Pooled(OB("getidentity")), GetidentityImpl);
    }
    g_captures.store(true);
}

bool Install(lua_State* L) {
    if (!L || !luau.EnvReady()) return false;
    InstallImpl(L);
    return true;
}

void InstallExtensions(lua_State* L) {
    if (!L || !luau.EnvReady()) return;
    if (luau.MetatableReady()) {
        SetGlobal(L, Pooled(OB("getrawmetatable")), GetrawmetatableImpl);
        SetGlobal(L, Pooled(OB("setrawmetatable")), SetrawmetatableImpl);
    }
    if (luau.ReadonlyReady()) {
        SetGlobal(L, Pooled(OB("setreadonly")), SetreadonlyImpl);
        SetGlobal(L, Pooled(OB("getreadonly")), GetreadonlyImpl);
    }
    if (luau.IdentityReady()) {
        SetGlobal(L, Pooled(OB("setidentity")), SetidentityImpl);
        SetGlobal(L, Pooled(OB("getidentity")), GetidentityImpl);
    }
}

bool Execute(lua_State* L, const std::string& src, const std::string& chunkname) {
    if (!L) {
        SetError(OB("[zaka] no live lua_State yet"));
        return false;
    }
    if (!luau.CoreReady()) {
        SetError(OB("[zaka] luau_load / lua_pcall are not resolved for this build"));
        return false;
    }

    const bool spawnPath = luau.SpawnReady();
    const std::string code = spawnPath ? src : WrapForSpawn(src);
    const int base = luau.lua_gettop ? luau.lua_gettop(L) : 0;
    // `wrapped` = the source handed to luau_load is WrapForSpawn(src), so its
    // line numbers need the correction in PopError.
    const bool wrapped = !spawnPath;

    if (luau.luau_load(L, chunkname.c_str(), code.data(), code.size(), 0) != 0) {
        SetError(PopError(L, "compile", chunkname, wrapped) + " (" +
                 errline::DisplayName(chunkname) + ")");
        if (luau.lua_settop) luau.lua_settop(L, base);
        return false;
    }

    int rc = LUA_OK;
    bool spawned = false;

    if (spawnPath) {
        luau.lua_getglobal(L, "task");
        if (luau.lua_type(L, -1) == LUA_TTABLE) {
            luau.lua_getfield(L, -1, "spawn");
            luau.lua_pushvalue(L, base + 1);  // compiled chunk
            rc = luau.lua_pcall(L, 1, 0, 0);  // spawn(chunk)
            spawned = true;
        } else {
            // No task library in this state: run the chunk directly.
            luau.lua_settop(L, base + 1);
            rc = luau.lua_pcall(L, 0, 0, 0);
        }
    } else {
        rc = luau.lua_pcall(L, 0, 0, 0);
    }

    if (rc != LUA_OK) {
        SetError(PopError(L, spawned ? "spawn" : "run", chunkname, wrapped) + " (" +
                 errline::DisplayName(chunkname) + ")");
        if (luau.lua_settop) luau.lua_settop(L, base);
        return false;
    }

    if (luau.lua_settop) luau.lua_settop(L, base);
    return true;
}

std::string LastError() {
    std::lock_guard<std::mutex> lock(g_errMutex);
    return g_lastError;
}

bool CapturesOutput() { return g_captures.load(); }

}  // namespace env
