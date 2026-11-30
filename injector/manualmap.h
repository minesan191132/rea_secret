// manualmap.h - load a PE64 into a remote process without the Windows loader.
// No LDR_DATA_TABLE_ENTRY, no PEB module list, no load-image notify callback.
#pragma once

#include <windows.h>

#include <cstdint>
#include <string>

namespace mm {

struct Result {
    uintptr_t base = 0;   // remote image base
    bool ok = false;
    std::string error;
};

// Maps `path`, resolves its imports / relocations / TLS, calls DllMain via a
// remote thread, applies final section protections and erases the PE headers.
Result Map(HANDLE process, const std::wstring& path);

}  // namespace mm
