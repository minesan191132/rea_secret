// env.h - script execution + the small library surface exposed to scripts.
#pragma once

#include <string>

struct lua_State;

namespace env {

// Injects print / warn / getgenv into the captured game state. Does nothing
// (and reports false) when the signature table did not resolve the API needed
// to build C closures - the game's own print is then left untouched.
bool Install(lua_State* L);

// Compiles + runs `src` on the game thread (L must be a live game thread).
// Returns false on compile/spawn errors; a failed script never kills the game.
bool Execute(lua_State* L, const std::string& src, const std::string& chunkname);

// Last compile/runtime error, already prefixed for the console.
std::string LastError();

// True once Install() succeeded: script output then shows up in the zaka
// console instead of the Roblox log. When false the executor still runs
// scripts, they just print through the game's own print.
bool CapturesOutput();

// Re-checks extension capability flags and installs any newly resolved
// globals (getrawmetatable, setreadonly, setidentity, …) into an already-
// attached state.  Safe to call more than once; already-installed globals
// are simply overwritten with the same function.  Call after sigs reload.
void InstallExtensions(lua_State* L);

}  // namespace env
