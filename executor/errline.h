// errline.h - error locations that match the script the user actually wrote.
//
// The fallback spawn wrapper (env.cpp::WrapForSpawn) prepends
// "task.spawn(function()\n" to the source, so every line number Luau reports
// for that chunk is one too high - `foo.lua:10` shows up as `foo.lua:11`.
// UnwrapLines puts it back. It only touches a real location
// ("<rendered chunk id>:<digits>:") at the start of the message, so a message
// without a location, or one that merely mentions the chunk later on, is left
// exactly as Luau wrote it.
//
// Header-only and free of dependencies so tests/lineoffset.cpp can assert on
// it directly.
#pragma once

#include <cstdio>
#include <string>

namespace errline {

// How Luau renders a chunk id inside an error message (luaO_chunkid):
//   "@name"  ->  name              (source from a file)
//   "=name"  ->  name              (literal source)
//   "name"   ->  [string "name"]   (everything else)
inline std::string RenderedId(const std::string& chunkname) {
    if (!chunkname.empty() && (chunkname[0] == '@' || chunkname[0] == '='))
        return chunkname.substr(1);
    return "[string \"" + chunkname + "\"]";
}

// Same as RenderedId, for putting the chunk next to an error we assemble
// ourselves: the "@"/"=" prefix is Luau syntax, not part of the name the user
// knows the file by.
inline std::string DisplayName(const std::string& chunkname) {
    if (!chunkname.empty() && (chunkname[0] == '@' || chunkname[0] == '='))
        return chunkname.substr(1);
    return chunkname;
}

// Decrement the line number of the leading "<rendered id>:<n>:" by one,
// clamped at 1. Returns `msg` untouched when it does not start with a
// location for `chunkname`.
inline std::string UnwrapLines(const std::string& chunkname, const std::string& msg) {
    const std::string id = RenderedId(chunkname);
    if (id.empty() || msg.size() <= id.size()) return msg;
    if (msg.compare(0, id.size(), id) != 0) return msg;

    size_t p = id.size();
    if (msg[p] != ':') return msg;
    ++p;
    const size_t digits = p;
    long line = 0;
    while (p < msg.size() && msg[p] >= '0' && msg[p] <= '9') {
        line = line * 10 + (msg[p] - '0');
        ++p;
        if (line > 100000000) line = 100000000;  // no overflow on absurd input
    }
    if (p == digits) return msg;  // no line number there

    // The wrapper only ever shifts code *down* the file, so the first line of
    // the chunk can become line 0 - clamp instead of reporting 0 or -1.
    line = line > 1 ? line - 1 : 1;

    char num[16];
    snprintf(num, sizeof num, "%ld", line);
    return id + ":" + num + msg.substr(p);
}

}  // namespace errline
