// manualmap.cpp - PE64 manual mapper (x64 Windows).
//
// Differences from LoadLibrary: nothing is inserted into the PEB loader lists,
// no LdrpHashTable / module AVL entries are created, and no load-image notify
// callbacks fire. Imports and relocations are resolved by the injector, TLS
// callbacks and DllMain are invoked from a small remote stub.
#include "manualmap.h"

#include <windows.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace mm {
namespace {

constexpr DWORD kPageSize = 0x1000;

template <typename T>
bool ReadRemote(HANDLE proc, uintptr_t addr, T& out) {
    SIZE_T got = 0;
    return ReadProcessMemory(proc, reinterpret_cast<LPCVOID>(addr), &out, sizeof(T), &got) &&
           got == sizeof(T);
}

bool WriteRemote(HANDLE proc, uintptr_t addr, const void* data, size_t size) {
    SIZE_T written = 0;
    return WriteProcessMemory(proc, reinterpret_cast<LPVOID>(addr), data, size, &written) &&
           written == size;
}

// Zero padding beyond a section's raw data, in page-sized writes.
bool ZeroRemote(HANDLE proc, uintptr_t addr, size_t size) {
    static const unsigned char zeros[kPageSize] = {};
    while (size) {
        const size_t chunk = size > sizeof(zeros) ? sizeof(zeros) : size;
        if (!WriteRemote(proc, addr, zeros, chunk)) return false;
        addr += chunk;
        size -= chunk;
    }
    return true;
}

size_t RvaToOffset(const std::vector<unsigned char>& image, DWORD rva) {
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image.data());
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image.data() + dos->e_lfanew);
    const DWORD headers = nt->OptionalHeader.SizeOfHeaders;
    if (rva < headers) return rva;

    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        const DWORD size = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
        if (rva >= sec->VirtualAddress && rva < sec->VirtualAddress + size) {
            return sec->PointerToRawData + (rva - sec->VirtualAddress);
        }
    }
    return 0;
}

DWORD SectionProtection(const IMAGE_SECTION_HEADER& sec) {
    const bool exec = (sec.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
    const bool write = (sec.Characteristics & IMAGE_SCN_MEM_WRITE) != 0;
    if (exec && write) return PAGE_EXECUTE_READWRITE;
    if (exec) return PAGE_EXECUTE_READ;
    if (write) return PAGE_READWRITE;
    return PAGE_READONLY;
}

void EmitMov(std::vector<unsigned char>& c, unsigned char regOpcode, uintptr_t value) {
    c.push_back(0x48);
    c.push_back(regOpcode);  // B9 = rcx, BA = rdx, B8 = rax
    for (int i = 0; i < 8; ++i) {
        c.push_back(static_cast<unsigned char>(value >> (8 * i)));
    }
}

void EmitCall(std::vector<unsigned char>& c, uintptr_t fn, uintptr_t a1, uintptr_t a2,
              uintptr_t a3) {
    EmitMov(c, 0xB9, a1);                     // mov rcx, a1
    EmitMov(c, 0xBA, a2);                     // mov rdx, a2
    if (a3) {
        c.push_back(0x49); c.push_back(0xB8); // mov r8, a3
        for (int i = 0; i < 8; ++i) c.push_back(static_cast<unsigned char>(a3 >> (8 * i)));
    } else {
        c.push_back(0x4C); c.push_back(0x31); c.push_back(0xC0);  // xor r8, r8
    }
    EmitMov(c, 0xB8, fn);                     // mov rax, fn
    c.push_back(0xFF); c.push_back(0xD0);     // call rax
}

// ------------------------------------------------------ remote resolution ---

// Base of `name` inside the target process, 0 when it is not loaded there.
bool ModuleBaseInTarget(DWORD pid, const wchar_t* name, uintptr_t& base) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    bool found = false;
    if (Module32FirstW(snap, &me)) {
        do {
            if (_wcsicmp(me.szModule, name) == 0) {
                base = reinterpret_cast<uintptr_t>(me.modBaseAddr);
                found = true;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

// Maps an address of the injector onto the same RVA inside the target.
// The module that *owns* the address is resolved first, so forwarded exports
// (GetProcAddress returns the final target) and API-set contracts
// (api-ms-win-crt-*.dll forwards to ucrtbase) both rebase correctly. Returns
// 0 when the owning module is not loaded in the target.
uintptr_t RemoteAddressOf(DWORD pid, uintptr_t local) {
    if (!local) return 0;
    HMODULE owner = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(local), &owner) ||
        !owner) {
        return 0;
    }
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(owner, path, MAX_PATH)) return 0;
    std::wstring name(path);
    const size_t slash = name.find_last_of(L"\\/");
    if (slash != std::wstring::npos) name = name.substr(slash + 1);
    uintptr_t remoteOwner = 0;
    if (!ModuleBaseInTarget(pid, name.c_str(), remoteOwner)) return 0;
    return remoteOwner + (local - reinterpret_cast<uintptr_t>(owner));
}

}  // namespace

Result Map(HANDLE process, const std::wstring& path) {
    Result result;

    const DWORD pid = GetProcessId(process);
    if (!pid) { result.error = "cannot query the target process"; return result; }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) { result.error = "cannot open the DLL"; return result; }
    const DWORD fileSize = GetFileSize(file, nullptr);
    std::vector<unsigned char> image(fileSize);
    DWORD got = 0;
    if (fileSize) ReadFile(file, image.data(), fileSize, &got, nullptr);
    CloseHandle(file);
    image.resize(got);
    if (image.size() < sizeof(IMAGE_DOS_HEADER)) { result.error = "file too small"; return result; }

    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) { result.error = "not a PE file"; return result; }
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image.data() + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) {
        result.error = "not a PE64 image";
        return result;
    }

    const uintptr_t preferred = static_cast<uintptr_t>(nt->OptionalHeader.ImageBase);
    const DWORD imageSize = nt->OptionalHeader.SizeOfImage;
    const DWORD headersSize = nt->OptionalHeader.SizeOfHeaders;
    const DWORD entryRva = nt->OptionalHeader.AddressOfEntryPoint;
    if (!imageSize || !entryRva) { result.error = "bad image headers"; return result; }

    LPVOID mem = VirtualAllocEx(process, reinterpret_cast<LPVOID>(preferred), imageSize,
                                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) {
        mem = VirtualAllocEx(process, nullptr, imageSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    }
    if (!mem) { result.error = "VirtualAllocEx failed"; return result; }
    const uintptr_t remote = reinterpret_cast<uintptr_t>(mem);
    const intptr_t delta = static_cast<intptr_t>(remote) - static_cast<intptr_t>(preferred);

    // Headers + sections.
    if (!WriteRemote(process, remote, image.data(), headersSize)) {
        result.error = "header write failed"; return result;
    }

    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        const uintptr_t dst = remote + sec->VirtualAddress;
        if (sec->SizeOfRawData) {
            if (sec->PointerToRawData + sec->SizeOfRawData > image.size()) {
                result.error = "truncated section"; return result;
            }
            if (!WriteRemote(process, dst, image.data() + sec->PointerToRawData,
                             sec->SizeOfRawData)) {
                result.error = "section write failed"; return result;
            }
        }
        const DWORD virtualSize = sec->Misc.VirtualSize ? sec->Misc.VirtualSize
                                                        : sec->SizeOfRawData;
        if (virtualSize > sec->SizeOfRawData) {
            if (!ZeroRemote(process, dst + sec->SizeOfRawData,
                            virtualSize - sec->SizeOfRawData)) {
                result.error = "padding failed"; return result;
            }
        }
    }

    // Base relocations (x64 uses IMAGE_REL_BASED_DIR64).
    const auto& relocDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    if (delta && relocDir.VirtualAddress && relocDir.Size) {
        DWORD offset = 0;
        while (offset + sizeof(IMAGE_BASE_RELOCATION) <= relocDir.Size) {
            const size_t blockOffset = RvaToOffset(image, relocDir.VirtualAddress + offset);
            if (!blockOffset) break;
            auto* block = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(image.data() + blockOffset);
            if (!block->SizeOfBlock || block->SizeOfBlock > relocDir.Size - offset) break;
            const DWORD count = (block->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / 2;
            const auto* entries = reinterpret_cast<const uint16_t*>(
                reinterpret_cast<const unsigned char*>(block) + sizeof(IMAGE_BASE_RELOCATION));
            for (DWORD i = 0; i < count; ++i) {
                const uint16_t type = entries[i] >> 12;
                const uint16_t rva = entries[i] & 0x0FFF;
                if (type == IMAGE_REL_BASED_DIR64) {
                    uintptr_t value = 0;
                    const uintptr_t where = remote + block->VirtualAddress + rva;
                    if (!ReadRemote(process, where, value)) continue;
                    value += static_cast<uintptr_t>(delta);
                    WriteRemote(process, where, &value, sizeof(value));
                }
            }
            offset += block->SizeOfBlock;
        }
    }

    // Imports. GetProcAddress on the injector resolves forwarders too; system
    // DLLs have the same base across processes in a session.
    const auto& importDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (importDir.VirtualAddress && importDir.Size) {
        DWORD offset = 0;
        while (offset + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= importDir.Size) {
            const size_t descOffset = RvaToOffset(image, importDir.VirtualAddress + offset);
            if (!descOffset) break;
            auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(image.data() + descOffset);
            offset += sizeof(IMAGE_IMPORT_DESCRIPTOR);
            if (!desc->Name && !desc->FirstThunk) break;

            const char* dllName = reinterpret_cast<const char*>(
                image.data() + RvaToOffset(image, desc->Name));
            HMODULE lib = LoadLibraryA(dllName);
            if (!lib) { result.error = std::string("missing dependency ") + dllName; return result; }

            uintptr_t lookup = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
            uintptr_t iat = desc->FirstThunk;
            for (;;) {
                IMAGE_THUNK_DATA64 thunk{};
                const size_t src = RvaToOffset(image, static_cast<DWORD>(lookup));
                if (!src || src + sizeof(thunk) > image.size()) break;
                std::memcpy(&thunk, image.data() + src, sizeof(thunk));
                if (!thunk.u1.AddressOfData) break;

                FARPROC fn = nullptr;
                if (thunk.u1.Ordinal & IMAGE_ORDINAL_FLAG64) {
                    fn = GetProcAddress(lib, reinterpret_cast<LPCSTR>(
                        static_cast<uintptr_t>(IMAGE_ORDINAL64(thunk.u1.Ordinal))));
                } else {
                    auto* byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
                        image.data() + RvaToOffset(
                                           image, static_cast<DWORD>(thunk.u1.AddressOfData)));
                    fn = GetProcAddress(lib, byName->Name);
                }

                // The IAT has to hold an address valid *inside the target*:
                // ASLR rebases DLLs per process, so the injector's own address
                // only works while both processes happen to agree (system DLLs
                // do, per boot). RemoteAddressOf rebases through the module
                // that owns the resolved function, which also covers API-set
                // forwarders such as api-ms-win-crt-*.dll.
                uintptr_t address = reinterpret_cast<uintptr_t>(fn);
                if (address) {
                    const uintptr_t remoteFn = RemoteAddressOf(pid, address);
                    if (remoteFn) {
                        address = remoteFn;
                    } else if (result.note.empty()) {
                        result.note =
                            std::string("dependency not loaded in the target: ") + dllName;
                    }
                }
                const uintptr_t slot = remote + iat;
                WriteRemote(process, slot, &address, sizeof(address));
                lookup += sizeof(IMAGE_THUNK_DATA64);
                iat += sizeof(IMAGE_THUNK_DATA64);
            }
        }
    }

    // TLS callbacks. AddressOfCallBacks is a VA linked at the preferred base,
    // so the array lives at `preferred + delta` inside the target: reading it
    // from the preferred base (unmapped after a rebase) silently yields none.
    // Reading the array out of the local file image and relocating by hand is
    // equivalent and survives a failed remote read; the delta is applied once.
    std::vector<uintptr_t> tlsCallbacks;
    const auto& tlsDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    if (tlsDir.VirtualAddress && tlsDir.Size) {
        IMAGE_TLS_DIRECTORY64 tls{};
        const size_t tlsOff = RvaToOffset(image, tlsDir.VirtualAddress);
        if (tlsOff && tlsOff + sizeof(tls) <= image.size()) {
            std::memcpy(&tls, image.data() + tlsOff, sizeof(tls));
            const uintptr_t cbVa = static_cast<uintptr_t>(tls.AddressOfCallBacks);
            if (cbVa >= preferred && cbVa - preferred < imageSize) {
                const size_t arrOff = RvaToOffset(image, static_cast<DWORD>(cbVa - preferred));
                if (arrOff) {
                    for (size_t i = 0; i < 512; ++i) {
                        uintptr_t cb = 0;
                        if (arrOff + (i + 1) * sizeof(cb) > image.size()) break;
                        std::memcpy(&cb, image.data() + arrOff + i * sizeof(cb), sizeof(cb));
                        if (!cb) break;
                        tlsCallbacks.push_back(static_cast<uintptr_t>(
                            static_cast<intptr_t>(cb) + delta));
                    }
                }
            }
        }
    }

    // Section protections must be in place *before* the init thread runs:
    // until here the image is one big RW region, and executing the entry point
    // out of a non-executable .text faults with STATUS_ACCESS_VIOLATION on the
    // first instruction - that is the old "init thread exit=0xc0000005".
    sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        const DWORD span = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
        if (!span) continue;
        DWORD oldProt = 0;
        VirtualProtectEx(process, reinterpret_cast<LPVOID>(remote + sec->VirtualAddress),
                         span, SectionProtection(*sec), &oldProt);
    }

    // Address of a kernel32 export *inside the target* (GetProcAddress may
    // return a forwarded address, so the module that owns the result is
    // resolved first and only then rebased).
    auto remoteExport = [&](const char* name) -> uintptr_t {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        if (!k32) return 0;
        FARPROC p = GetProcAddress(k32, name);
        if (!p) return 0;
        return RemoteAddressOf(pid, reinterpret_cast<uintptr_t>(p));
    };

    // Remote stub:
    //   RtlAddFunctionTable(pdata, count, base)    unwind info without an LDR entry
    //   TLS callbacks                               (static/dynamic TLS, dll init)
    //   DllMain(base, DLL_PROCESS_ATTACH, 0)
    //   ExitThread(0)
    std::vector<unsigned char> code;
    code.push_back(0x48); code.push_back(0x83); code.push_back(0xE4); code.push_back(0xF0);
    code.push_back(0x48); code.push_back(0x83); code.push_back(0xEC); code.push_back(0x20);

    const auto& excDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (excDir.VirtualAddress && excDir.Size) {
        const uintptr_t addFn = remoteExport("RtlAddFunctionTable");
        if (addFn) {
            EmitCall(code, addFn, remote + excDir.VirtualAddress,
                     excDir.Size / sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY), remote);
        } else {
            result.note = "RtlAddFunctionTable unavailable: unwind info not registered";
        }
    }

    for (uintptr_t cb : tlsCallbacks) EmitCall(code, cb, remote, DLL_PROCESS_ATTACH, 0);
    EmitCall(code, remote + entryRva, remote, DLL_PROCESS_ATTACH, 0);

    const uintptr_t exitThread = remoteExport("ExitThread");
    if (!exitThread) {
        result.error = "cannot resolve ExitThread inside the target";
        return result;
    }
    code.push_back(0x48); code.push_back(0x31); code.push_back(0xC9);  // xor rcx, rcx
    EmitMov(code, 0xB8, exitThread);
    code.push_back(0xFF); code.push_back(0xD0);

    LPVOID stub = VirtualAllocEx(process, nullptr, code.size(), MEM_COMMIT | MEM_RESERVE,
                                 PAGE_EXECUTE_READWRITE);
    if (!stub || !WriteRemote(process, reinterpret_cast<uintptr_t>(stub), code.data(),
                              code.size())) {
        result.error = "stub allocation failed"; return result;
    }

    HANDLE th = CreateRemoteThread(process, nullptr, 0,
                                   reinterpret_cast<LPTHREAD_START_ROUTINE>(stub), nullptr, 0,
                                   nullptr);
    if (!th) { result.error = "DllMain thread failed"; return result; }
    const DWORD waited = WaitForSingleObject(th, 15000);
    DWORD exitCode = 0;
    GetExitCodeThread(th, &exitCode);
    char detail[96];
    snprintf(detail, sizeof(detail), "init thread wait=%lu exit=0x%lx", waited, exitCode);
    CloseHandle(th);
    VirtualFreeEx(process, stub, 0, MEM_RELEASE);
    if (waited != WAIT_OBJECT_0 || exitCode != 0) { result.error = detail; return result; }

    // Erase the image signatures without destroying the structure the CRT
    // still walks at runtime:
    //   * "MZ" at the base and the PE signature behind e_lfanew -> zeroed,
    //     so neither a byte scan nor a header walk can recognise the image;
    //   * e_lfanew and the section table -> untouched: they are offsets, and
    //     MinGW's `__mingw_GetSectionForAddress` and other header walkers read
    //     them after init; the loader itself leaves this page intact too;
    //   * the header page -> left read-only, so it can be walked but not
    //     rewritten.
    // Exception handling for the image itself is covered by
    // RtlAddFunctionTable above: without an LDR entry the loader never
    // registers this image's RUNTIME_FUNCTION entries, and the first C++
    // exception thrown inside the mapped module would terminate the process.
    DWORD old = 0;
    result.headerErased = false;
    if (VirtualProtectEx(process, reinterpret_cast<LPVOID>(remote), headersSize,
                         PAGE_READWRITE, &old)) {
        // Only the 2 bytes of e_magic: the DOS header is 0x40 bytes long and
        // e_lfanew lives at 0x3C, so wiping more than 2 bytes would destroy
        // the very offset the comment above promises to leave intact.
        unsigned char zero[2]{};
        const bool dosCleared = WriteRemote(process, remote, zero, sizeof(zero));
        const size_t ntOff = RvaToOffset(image, dos->e_lfanew);
        bool sigCleared = false;
        if (ntOff && ntOff + sizeof(DWORD) <= image.size()) {
            DWORD sig = 0;
            std::memcpy(&sig, image.data() + ntOff, sizeof(DWORD));
            sigCleared = (sig != IMAGE_NT_SIGNATURE) ||
                         WriteRemote(process, remote + dos->e_lfanew, zero, sizeof(DWORD));
        }
        DWORD protNow = 0;
        VirtualProtectEx(process, reinterpret_cast<LPVOID>(remote), headersSize, PAGE_READONLY,
                         &protNow);

        // Read the signatures back instead of trusting the writes.
        unsigned char probe[2]{};
        SIZE_T got = 0;
        const bool dosOk = ReadProcessMemory(process, reinterpret_cast<LPCVOID>(remote), probe,
                                             2, &got) &&
                           got == 2 && !(probe[0] == 'M' && probe[1] == 'Z');
        DWORD sigNow = 0;
        const bool sigOk = ntOff && ReadProcessMemory(process,
                                                      reinterpret_cast<LPCVOID>(
                                                          remote + dos->e_lfanew),
                                                      &sigNow, sizeof(sigNow), &got) &&
                           got == sizeof(sigNow) && sigNow != IMAGE_NT_SIGNATURE;
        result.headerErased = dosCleared && sigCleared && dosOk && sigOk;
        if (!result.headerErased) {
            result.note = "image signatures are still readable at the base";
        }
    }

    result.base = remote;
    result.ok = true;
    return result;
}

}  // namespace mm
