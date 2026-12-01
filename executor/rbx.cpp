#include "rbx.h"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <sstream>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "luau.h"
#include "patterns.h"
#include "sigs.h"

LuauApi luau;

int LuauApi::ResolvedCount() const {
    const void* const slots[] = {
        // standard API (22 slots)
        reinterpret_cast<const void*>(lua_newthread),
        reinterpret_cast<const void*>(lua_gettop),
        reinterpret_cast<const void*>(lua_settop),
        reinterpret_cast<const void*>(lua_type),
        reinterpret_cast<const void*>(lua_typename),
        reinterpret_cast<const void*>(lua_tolstring),
        reinterpret_cast<const void*>(lua_toboolean),
        reinterpret_cast<const void*>(lua_getfield),
        reinterpret_cast<const void*>(lua_getglobal),
        reinterpret_cast<const void*>(lua_pushnil),
        reinterpret_cast<const void*>(lua_pushnumber),
        reinterpret_cast<const void*>(lua_pushinteger),
        reinterpret_cast<const void*>(lua_pushboolean),
        reinterpret_cast<const void*>(lua_pushlstring),
        reinterpret_cast<const void*>(lua_pushstring),
        reinterpret_cast<const void*>(lua_pushvalue),
        reinterpret_cast<const void*>(lua_pushcclosurek),
        reinterpret_cast<const void*>(lua_createtable),
        reinterpret_cast<const void*>(lua_setfield),
        reinterpret_cast<const void*>(lua_setglobal),
        reinterpret_cast<const void*>(luau_load),
        reinterpret_cast<const void*>(lua_pcall),
        // extension slots (7 slots, optional)
        reinterpret_cast<const void*>(lua_getmetatable),
        reinterpret_cast<const void*>(lua_setmetatable),
        reinterpret_cast<const void*>(lua_tointeger),
        reinterpret_cast<const void*>(lua_setreadonly),
        reinterpret_cast<const void*>(lua_getreadonly),
        reinterpret_cast<const void*>(rbx_setidentity),
        reinterpret_cast<const void*>(rbx_getidentity),
    };
    int n = 0;
    for (const void* s : slots) {
        if (s) ++n;
    }
    return n;
}

// 22 standard + 7 optional extension slots (task_step not counted: not in LuauApi).
int LuauApi::MissingCount() const { return 29 - ResolvedCount(); }

namespace rbx {

uintptr_t g_luauLoad = 0;
uintptr_t g_taskStep = 0;
uintptr_t g_pcall = 0;

namespace {

std::vector<Resolution> g_res;
ModuleInfo g_mod;

int HexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool ParsePattern(const char* pattern, std::vector<int>& out) {
    out.clear();
    for (const char* p = pattern; *p;) {
        if (*p == ' ') { ++p; continue; }
        if (*p == '?') {
            out.push_back(-1);
            ++p;
            if (*p == '?') ++p;
            continue;
        }
        int hi = HexVal(p[0]);
        int lo = p[1] ? HexVal(p[1]) : -1;
        if (hi < 0 || lo < 0) return false;
        out.push_back((hi << 4) | lo);
        p += 2;
    }
    return out.size() >= 4;
}

uintptr_t ScanRange(const uint8_t* lo, const uint8_t* hi, const std::vector<int>& b) {
    const size_t n = b.size();
    size_t ff = 0;
    while (ff < n && b[ff] < 0) ++ff;
    if (ff == n || lo > hi) return 0;
    if (static_cast<size_t>(hi - lo) < ff) return 0;

    const uint8_t first = static_cast<uint8_t>(b[ff]);
    const uint8_t* p = lo + ff;
    while (p <= hi) {
        p = static_cast<const uint8_t*>(memchr(p, first, static_cast<size_t>(hi - p) + 1));
        if (!p) break;
        const uint8_t* s = p - ff;
        size_t i = 0;
        for (; i < n; ++i) {
            if (b[i] >= 0 && s[i] != static_cast<uint8_t>(b[i])) break;
        }
        if (i == n) return reinterpret_cast<uintptr_t>(s);
        ++p;
    }
    return 0;
}

uintptr_t ScanParsed(const ModuleInfo& mod, const std::vector<int>& bytes) {
    const size_t n = bytes.size();
    if (!mod.base || mod.size <= n) return 0;

    const uint8_t* start = reinterpret_cast<const uint8_t*>(mod.base);
    const uint8_t* last = start + (mod.size - n);

    // Split the start range over N threads; the first hit wins, so taking the
    // lowest address found is correct.
    unsigned hw = std::thread::hardware_concurrency();
    unsigned threads = hw ? std::min<unsigned>(hw, 8u) : 1u;
    const size_t total = mod.size - n;
    if (threads <= 1 || total < (4u << 20)) {
        return ScanRange(start, last, bytes);
    }

    std::vector<uintptr_t> found(threads, 0);
    std::vector<std::thread> pool;
    const size_t chunk = total / threads;
    for (unsigned t = 0; t < threads; ++t) {
        const uint8_t* lo = start + t * chunk;
        const uint8_t* hi = (t + 1 == threads) ? last : start + (t + 1) * chunk - 1;
        pool.emplace_back([lo, hi, &bytes, &found, t] { found[t] = ScanRange(lo, hi, bytes); });
    }
    for (auto& th : pool) th.join();

    uintptr_t best = 0;
    for (uintptr_t a : found) {
        if (a && (!best || a < best)) best = a;
    }
    return best;
}

bool ParseNumber(const std::string& s, uintptr_t& out) {
    if (s.empty()) return false;
    const char* p = s.c_str();
    bool hex = false;
    if (s.size() > 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        hex = true;
        p += 2;
    }
    if (!*p) return false;
    char* end = nullptr;
    unsigned long long v = strtoull(p, &end, hex ? 16 : 10);
    if (!end || *end) return false;
    out = static_cast<uintptr_t>(v);
    return true;
}

const Resolution* FindRes(const std::string& key) {
    for (const Resolution& r : g_res) {
        if (r.ok && r.key == key) return &r;
    }
    return nullptr;
}

// Evaluates one signature value against the module.
uintptr_t EvalValue(const ModuleInfo& mod, const std::string& value, std::string& kind, bool& ok) {
    ok = false;
    kind = "pattern";

    if (value.empty()) return 0;

    if (value[0] == '@') {
        // @key+0x1234  /  @key-0x40
        kind = "relative";
        size_t i = 1;
        while (i < value.size() && (std::isalnum(static_cast<unsigned char>(value[i])) ||
                                    value[i] == '_')) {
            ++i;
        }
        const std::string baseKey = value.substr(1, i - 1);
        uintptr_t off = 0;
        std::string tail = (i < value.size()) ? value.substr(i) : std::string();
        if (!tail.empty() && (tail[0] == '+' || tail[0] == '-')) {
            uintptr_t mag = 0;
            if (!ParseNumber(tail.substr(1), mag)) return 0;
            off = tail[0] == '-' ? static_cast<uintptr_t>(-static_cast<intptr_t>(mag)) : mag;
        }
        const Resolution* base = FindRes(baseKey);
        if (!base) return 0;
        uintptr_t a = base->addr + off;
        ok = a >= mod.base && a < mod.base + mod.size;
        return a;
    }

    uintptr_t rva = 0;
    if (ParseNumber(value, rva)) {
        kind = "rva";
        if (rva < mod.size) {
            ok = true;
            return mod.base + rva;
        }
        return 0;
    }

    std::vector<int> bytes;
    if (!ParsePattern(value.c_str(), bytes)) return 0;
    uintptr_t a = ScanParsed(mod, bytes);
    ok = a != 0;
    return a;
}

void Bind(const ModuleInfo& mod, const char* key, const std::string& value, Resolution& r) {
    r.key = key;
    r.pattern = value;
    std::string kind;
    r.addr = EvalValue(mod, value, kind, r.ok);
}

std::string Fallback(const std::string& key) {
    for (const sig::DefaultPattern& d : sig::kDefaults) {
        if (key == d.key) return d.pattern ? d.pattern : "";
    }
    return {};
}

}  // namespace

bool FindModule(ModuleInfo& out) {
    static const wchar_t* kNames[] = {
        L"RobloxPlayerBeta.exe",
        L"Windows10Universal.exe",  // store build
        L"RobloxStudioBeta.exe",    // useful while developing hooks
    };
    for (const wchar_t* name : kNames) {
        HMODULE h = GetModuleHandleW(name);
        if (!h) continue;
        MODULEINFO mi{};
        if (!GetModuleInformation(GetCurrentProcess(), h, &mi, sizeof(mi))) continue;
        out.base = reinterpret_cast<uintptr_t>(mi.lpBaseOfDll);
        out.size = mi.SizeOfImage;
        char narrow[MAX_PATH]{};
        WideCharToMultiByte(CP_UTF8, 0, name, -1, narrow, MAX_PATH, nullptr, nullptr);
        out.name = narrow;
        return true;
    }
    return false;
}

uintptr_t Scan(const ModuleInfo& mod, const char* pattern) {
    if (!mod.base || !pattern || !*pattern) return 0;
    std::vector<int> bytes;
    if (!ParsePattern(pattern, bytes)) return 0;
    return ScanParsed(mod, bytes);
}

bool Resolve(const ModuleInfo& mod, bool verbose) {
    g_mod = mod;
    g_res.clear();
    g_luauLoad = g_taskStep = g_pcall = 0;

    static const char* kKeys[] = {
        // standard API
        "luau_load", "lua_pcall", "lua_gettop", "lua_settop", "lua_type",
        "lua_typename", "lua_newthread", "lua_tolstring", "lua_toboolean",
        "lua_getglobal", "lua_getfield", "lua_setglobal", "lua_setfield",
        "lua_pushnil", "lua_pushnumber", "lua_pushinteger", "lua_pushboolean",
        "lua_pushlstring", "lua_pushstring", "lua_pushvalue", "lua_pushcclosurek",
        "lua_createtable", "task_step",
        // optional extensions
        "lua_getmetatable", "lua_setmetatable", "lua_tointeger",
        "lua_setreadonly", "lua_getreadonly",
        "rbx_setidentity", "rbx_getidentity",
    };

    if (sigs::Count() == 0) {
        std::string report;
        sigs::LoadAuto(&report);
        if (verbose && !report.empty()) printf("%s\n", report.c_str());
    }

    for (const char* key : kKeys) {
        std::string value = sigs::Lookup(key);
        if (value.empty()) value = Fallback(key);
        Resolution r;
        Bind(mod, key, value, r);
        g_res.push_back(r);
    }

    // lua_pcall fallbacks: RVA delta from luau_load, then the compiled-in delta.
    if (!g_res[1].ok) {
        std::string rel = sigs::Lookup("lua_pcall_from_load");
        if (rel.empty() && sig::LUA_PCALL_FROM_LOAD) {
            rel = "+" + std::to_string(sig::LUA_PCALL_FROM_LOAD);
        }
        if (!rel.empty() && g_res[0].ok) {
            uintptr_t off = 0;
            const std::string tail = (rel[0] == '+' || rel[0] == '-') ? rel.substr(1) : rel;
            if (ParseNumber(tail, off)) {
                uintptr_t a = rel[0] == '-' ? g_res[0].addr - off : g_res[0].addr + off;
                if (a >= mod.base && a < mod.base + mod.size) {
                    g_res[1].addr = a;
                    g_res[1].ok = true;
                    g_res[1].pattern = "@luau_load" + rel;
                }
            }
        }
    }

    auto set = [](int index, auto& slot) {
        slot = g_res[index].ok ? reinterpret_cast<std::decay_t<decltype(slot)>>(g_res[index].addr)
                               : nullptr;
    };

    enum {
        kLoad, kPcall, kGettop, kSettop, kType, kTypename, kNewthread, kTolstring,
        kToboolean, kGetglobal, kGetfield, kSetglobal, kSetfield, kPushnil,
        kPushnumber, kPushinteger, kPushboolean, kPushlstring, kPushstring,
        kPushvalue, kPushcclosurek, kCreatetable, kTaskStep,
        // extension slots
        kGetmetatable, kSetmetatable, kTointeger,
        kSetreadonly, kGetreadonly,
        kRbxSetidentity, kRbxGetidentity,
    };

    set(kLoad, luau.luau_load);
    set(kPcall, luau.lua_pcall);
    set(kGettop, luau.lua_gettop);
    set(kSettop, luau.lua_settop);
    set(kType, luau.lua_type);
    set(kTypename, luau.lua_typename);
    set(kNewthread, luau.lua_newthread);
    set(kTolstring, luau.lua_tolstring);
    set(kToboolean, luau.lua_toboolean);
    set(kGetglobal, luau.lua_getglobal);
    set(kGetfield, luau.lua_getfield);
    set(kSetglobal, luau.lua_setglobal);
    set(kSetfield, luau.lua_setfield);
    set(kPushnil, luau.lua_pushnil);
    set(kPushnumber, luau.lua_pushnumber);
    set(kPushinteger, luau.lua_pushinteger);
    set(kPushboolean, luau.lua_pushboolean);
    set(kPushlstring, luau.lua_pushlstring);
    set(kPushstring, luau.lua_pushstring);
    set(kPushvalue, luau.lua_pushvalue);
    set(kPushcclosurek, luau.lua_pushcclosurek);
    set(kCreatetable, luau.lua_createtable);
    (void)kTaskStep;
    set(kGetmetatable,   luau.lua_getmetatable);
    set(kSetmetatable,   luau.lua_setmetatable);
    set(kTointeger,      luau.lua_tointeger);
    set(kSetreadonly,    luau.lua_setreadonly);
    set(kGetreadonly,    luau.lua_getreadonly);
    set(kRbxSetidentity, luau.rbx_setidentity);
    set(kRbxGetidentity, luau.rbx_getidentity);

    g_luauLoad = g_res[kLoad].addr;
    g_pcall = g_res[kPcall].addr;
    g_taskStep = g_res[kTaskStep].addr;

    if (verbose) {
        printf("%s", SignatureReport().c_str());
        if (!luau.CoreReady()) {
            printf("  [x] core not resolved - nothing can run yet (executor only attaches a state)\n");
        } else if (!luau.SpawnReady()) {
            printf("  [!] running in fallback mode (chunk wrapped in task.spawn, no console print)\n");
        }
    }
    return luau.CoreReady();
}

std::string SignatureReport() {
    std::string out;
    for (const Resolution& r : g_res) {
        char line[512];
        if (r.ok) {
            snprintf(line, sizeof(line), "  %-18s %p  +0x%llX\n", r.key.c_str(),
                     reinterpret_cast<void*>(r.addr),
                     static_cast<unsigned long long>(r.addr - g_mod.base));
        } else {
            snprintf(line, sizeof(line), "  %-18s -- (missing)\n", r.key.c_str());
        }
        out += line;
    }
    if (!g_mod.base) return out;
    char head[256];
    snprintf(head, sizeof(head), "  module %s base %p size 0x%zX\n", g_mod.name.c_str(),
             reinterpret_cast<void*>(g_mod.base), g_mod.size);
    return std::string(head) + out;
}

const std::vector<Resolution>& Resolutions() { return g_res; }

}  // namespace rbx
