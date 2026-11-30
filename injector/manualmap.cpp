// manualmap.cpp - PE64 manual mapper (x64 Windows).
//
// Differences from LoadLibrary: nothing is inserted into the PEB loader lists,
// no LdrpHashTable / module AVL entries are created, and no load-image notify
// callbacks fire. Imports and relocations are resolved by the injector, TLS
// callbacks and DllMain are invoked from a small remote stub.
#include "manualmap.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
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

}  // namespace

Result Map(HANDLE process, const std::wstring& path) {
    Result result;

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
                uintptr_t address = reinterpret_cast<uintptr_t>(fn);
                const uintptr_t slot = remote + iat;
                WriteRemote(process, slot, &address, sizeof(address));
                lookup += sizeof(IMAGE_THUNK_DATA64);
                iat += sizeof(IMAGE_THUNK_DATA64);
            }
        }
    }

    // TLS callbacks: their addresses are VAs linked at the preferred base.
    std::vector<uintptr_t> tlsCallbacks;
    const auto& tlsDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    if (tlsDir.VirtualAddress && tlsDir.Size) {
        IMAGE_TLS_DIRECTORY64 tls{};
        const uintptr_t tlsVa = RvaToOffset(image, tlsDir.VirtualAddress);
        if (tlsVa) {
            std::memcpy(&tls, image.data() + tlsVa, sizeof(tls));
            if (tls.AddressOfCallBacks) {
                LPVOID remoteCallbacks = VirtualAllocEx(process, nullptr, 4096,
                                                        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                if (remoteCallbacks) {
                    uintptr_t table[512]{};
                    size_t count = 0;
                    for (;;) {
                        uintptr_t cb = 0;
                        if (!ReadRemote(process, static_cast<uintptr_t>(tls.AddressOfCallBacks) +
                                                     count * sizeof(cb), cb) || !cb) break;
                        cb += static_cast<uintptr_t>(delta);
                        table[count++] = cb;
                        if (count == 512) break;
                    }
                    WriteRemote(process, reinterpret_cast<uintptr_t>(remoteCallbacks), table,
                                count * sizeof(uintptr_t));
                    for (size_t i = 0; i < count; ++i) tlsCallbacks.push_back(table[i]);
                }
            }
        }
    }

    // Remote stub: TLS callbacks, DllMain(base, DLL_PROCESS_ATTACH, 0), ExitThread(0).
    std::vector<unsigned char> code;
    code.push_back(0x48); code.push_back(0x83); code.push_back(0xE4); code.push_back(0xF0);
    code.push_back(0x48); code.push_back(0x83); code.push_back(0xEC); code.push_back(0x20);
    for (uintptr_t cb : tlsCallbacks) EmitCall(code, cb, remote, DLL_PROCESS_ATTACH, 0);
    EmitCall(code, remote + entryRva, remote, DLL_PROCESS_ATTACH, 0);
    code.push_back(0x48); code.push_back(0x31); code.push_back(0xC9);  // xor rcx, rcx
    EmitMov(code, 0xB8, reinterpret_cast<uintptr_t>(
                            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "ExitThread")));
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

    // Final protections per section, then erase MZ/PE so a memory walk over
    // committed pages cannot recognise the mapped image.
    sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        DWORD old = 0;
        VirtualProtectEx(process, reinterpret_cast<LPVOID>(remote + sec->VirtualAddress),
                         sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData,
                         SectionProtection(*sec), &old);
    }

    DWORD old = 0;
    if (VirtualProtectEx(process, reinterpret_cast<LPVOID>(remote), headersSize,
                         PAGE_READWRITE, &old)) {
        std::vector<unsigned char> zeros(headersSize, 0);
        WriteRemote(process, remote, zeros.data(), zeros.size());
        VirtualProtectEx(process, reinterpret_cast<LPVOID>(remote), headersSize, old, &old);
    }

    result.base = remote;
    result.ok = true;
    return result;
}

}  // namespace mm
