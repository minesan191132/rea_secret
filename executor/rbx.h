// rbx.h - module lookup, signature scanning, Luau resolution.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rbx {

struct ModuleInfo {
    uintptr_t   base = 0;
    size_t      size = 0;
    std::string name;
};

struct Resolution {
    std::string key;
    std::string pattern;   // as given in the file / compiled-in default
    uintptr_t   addr = 0;  // absolute
    bool        ok = false;
};

// Finds RobloxPlayerBeta.exe (or RobloxStudioBeta.exe while testing).
bool FindModule(ModuleInfo& out);

// "48 89 5C 24 ? 57" -> bytes + wildcard mask. Returns 0 when not found.
uintptr_t Scan(const ModuleInfo& mod, const char* pattern);

// Resolves every Luau entry point the executor knows about, using the runtime
// signature table (sigs.cpp) and falling back to the compiled-in defaults in
// patterns.h. Safe to call repeatedly.
bool Resolve(const ModuleInfo& mod, bool verbose);

// Human readable one-line-per-entry report of the last Resolve().
std::string SignatureReport();

// Machine readable view of the last Resolve().
const std::vector<Resolution>& Resolutions();

// Addresses needed by dllmain to install the hooks (0 when unresolved).
extern uintptr_t g_luauLoad;
extern uintptr_t g_taskStep;
extern uintptr_t g_pcall;

}  // namespace rbx
