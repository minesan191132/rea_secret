// lineoffset.cpp - assertions for executor/errline.h.
//
// The fallback spawn wrapper prepends a line to the source, so Luau reports
// every location one too high. This checks that UnwrapLines puts it back and
// leaves anything that is not a "<chunk>:<line>:" location alone.
//
//   g++ -O2 -Iexecutor tests/lineoffset.cpp -o build/lineoffset.exe
#include <cstdio>
#include <string>

#include "errline.h"

namespace {

int g_fail = 0;

void Eq(const char* what, const std::string& got, const std::string& want) {
    if (got == want) return;
    ++g_fail;
    printf("FAIL %s\n  got  %s\n  want %s\n", what, got.c_str(), want.c_str());
}

void EqLong(const char* what, long got, long want) {
    if (got == want) return;
    ++g_fail;
    printf("FAIL %s: got %ld want %ld\n", what, got, want);
}

}  // namespace

int main() {
    // --- how Luau renders a chunk id ------------------------------------
    Eq("@file", errline::RenderedId("@C:\\s\\a.lua"), "C:\\s\\a.lua");
    Eq("=literal", errline::RenderedId("=console"), "console");
    Eq("bare", errline::RenderedId("foo"), "[string \"foo\"]");

    Eq("display @", errline::DisplayName("@C:\\s\\a.lua"), "C:\\s\\a.lua");
    Eq("display =", errline::DisplayName("=console"), "console");
    Eq("display bare", errline::DisplayName("foo"), "foo");

    // --- the actual correction ------------------------------------------
    Eq("file error",
       errline::UnwrapLines("@C:\\s\\a.lua", "C:\\s\\a.lua:11: boom"),
       "C:\\s\\a.lua:10: boom");
    Eq("console error",
       errline::UnwrapLines("=console", "console:2: Unexpected end of script"),
       "console:1: Unexpected end of script");
    Eq("bare error",
       errline::UnwrapLines("foo", "[string \"foo\"]:5: oops"),
       "[string \"foo\"]:4: oops");
    // The wrapper's own first line becomes 0 - never report that.
    Eq("clamp",
       errline::UnwrapLines("=console", "console:1: boom"), "console:1: boom");

    // --- things that must NOT change ------------------------------------
    Eq("no location", errline::UnwrapLines("=console", "plain message"),
       "plain message");
    Eq("other chunk", errline::UnwrapLines("=console", "a.lua:3: boom"),
       "a.lua:3: boom");
    // The chunk appears, but only later in the text (the "(chunk)" suffix we
    // append ourselves) - the leading text is not a location for it.
    Eq("id later",
       errline::UnwrapLines("@a.lua", "weird prefix a.lua:3: boom"),
       "weird prefix a.lua:3: boom");
    Eq("no line digits", errline::UnwrapLines("=console", "console: boom"),
       "console: boom");
    Eq("empty id", errline::UnwrapLines("", "5: boom"), "5: boom");
    Eq("id longer than msg", errline::UnwrapLines("@a.lua", "a"), "a");

    // --- sanity on the function itself ----------------------------------
    EqLong("digits kept", static_cast<long>(errline::UnwrapLines(
                              "=console", "console:100: x").size()),
           static_cast<long>(std::string("console:99: x").size()));

    if (g_fail == 0) {
        printf("PASS - error line numbers match the unwrapped source\n");
        return 0;
    }
    printf("%d assertion(s) failed\n", g_fail);
    return 1;
}
