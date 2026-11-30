// sigs.h - runtime signature database.
//
// The byte patterns needed to bind the Luau C API change with every Roblox
// release. Instead of recompiling the DLL each time, the patterns live in a
// plain text file next to the DLL (or in %LOCALAPPDATA%\Zaka) that can be
// edited and reloaded from the console with `sigs reload`.
//
// File format (INI-ish, `#` / `;` start a comment):
//
//     [RobloxPlayerBeta 0.612]
//     luau_load  = 48 89 5C 24 ? 57 48 83 EC ? 48 8B FA
//     lua_pcall  = 0x39C8E0            ; a bare RVA from the module base works too
//     lua_gettop = 48 8B 41 ? C3
//
// Keys are matched case-insensitively. `sigs.h` documents the keys the
// resolver understands; unknown keys are ignored (so a file may carry extra
// notes for other tools).
#pragma once

#include <string>
#include <vector>

namespace sigs {

// Parses `text` and merges the entries into the current table. Returns the
// number of entries taken.
size_t LoadFromString(const std::string& text, const std::string& origin,
                      std::string* report = nullptr);

// Parses one file. Returns false when the file cannot be opened.
bool LoadFile(const std::string& path, std::string* report = nullptr);

// Loads every signature source found for this install, in this order:
//   <dir>\sigs\*.ini (sorted), <dir>\sigs.ini
// for <dir> = folder of executor.dll and %LOCALAPPDATA%\Zaka.
// Later files override earlier ones, so `sigs.ini` wins over `sigs\*.ini`.
size_t LoadAuto(std::string* report = nullptr);

// Empties the table (used before a reload).
void Clear();

// Case-insensitive lookup. Returns an empty string when the key is absent.
std::string Lookup(const char* key);

// Keys currently present, sorted, one per line.
std::vector<std::string> Keys();

// Files that were parsed by LoadAuto(), one per line.
const std::vector<std::string>& Sources();

// Build tag from the last `[section]` seen, e.g. "RobloxPlayerBeta 0.612".
const std::string& Build();

size_t Count();

// Folder of executor.dll. Uses the handle passed to DllMain, so it keeps
// working after the module has been unlinked from the PEB loader list.
std::string SelfDir();
void SetSelfModule(void* module);

}  // namespace sigs
