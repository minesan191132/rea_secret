// main.cpp - Zaka Injector
//
// Loads executor.dll into a Roblox process and optionally unlinks the module
// from the PEB loader lists so a casual module walk does not see it.
//
// Three injection mechanisms are available, tried in order by `--method auto`:
//   createthread     CreateRemoteThread + LoadLibraryW            (fastest)
//   ntcreatethread   NtCreateThreadEx + LoadLibraryW             (skips the
//                    CreateRemoteThread hook some ACs install)
//   hijack           suspend one of the target's threads, point its RIP at
//                    LoadLibraryW, let it return normally        (no new thread)
//
// usage:
//   zaka-injector.exe <full\path\executor.dll> [process.exe] [options]
//   zaka-injector.exe <dll> --pid 1234 [options]
//
// options:
//   --method auto|createthread|ntcreatethread|hijack
//   --timeout <seconds>   how long to wait for the process / the module (20)
//   --delay <ms>          wait before injecting (0)
//   --no-hide             keep the module in the PEB loader list
//   --list                list running Roblox processes and exit
#include <windows.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "manualmap.h"

namespace {

constexpr int kPebLdrOffset         = 0x18;  // x64 PEB->Ldr
constexpr int kEntryFlinkOffset     = 0x00;  // InLoadOrderLinks.Flink
constexpr int kEntryBlinkOffset     = 0x08;  // InLoadOrderLinks.Blink
constexpr int kEntryDllBaseOffset   = 0x30;

// ---------------------------------------------------------------- helpers ---

DWORD FindProcessId(const wchar_t* name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD pid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, name) == 0) {
                pid = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

std::string Narrow(const std::wstring& w);

void ListProcesses() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"RobloxPlayerBeta.exe") == 0 ||
                _wcsicmp(pe.szExeFile, L"RobloxStudioBeta.exe") == 0 ||
                _wcsicmp(pe.szExeFile, L"Windows10Universal.exe") == 0) {
                printf("  %-28s pid %lu\n", Narrow(pe.szExeFile).c_str(), pe.th32ProcessID);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

void EnableDebugPrivilege() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
        return;
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(nullptr, L"SeDebugPrivilege", &tp.Privileges[0].Luid))
        AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    CloseHandle(token);
}

template <typename T>
bool RemoteRead(HANDLE proc, uintptr_t addr, T& out) {
    SIZE_T got = 0;
    return ReadProcessMemory(proc, reinterpret_cast<LPCVOID>(addr), &out, sizeof(T), &got) &&
           got == sizeof(T);
}

std::wstring BaseName(const std::wstring& p) {
    const size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

// Narrow (UTF-8) copy of a wide string. Mixing printf and wprintf on the same
// stream leaves it in one orientation and garbles the other, so the injector
// prints everything narrow and sets the console to UTF-8 instead.
std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0,
                                nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), &out[0], n, nullptr,
                        nullptr);
    return out;
}

// Base address of kernel32 inside the target, so LoadLibraryW is resolved with
// the target's own module layout instead of assuming a shared ASLR base.
bool RemoteModuleInfo(DWORD pid, const wchar_t* name, uintptr_t& base, size_t& size) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    bool found = false;
    if (Module32FirstW(snap, &me)) {
        do {
            if (_wcsicmp(me.szModule, name) == 0) {
                base = reinterpret_cast<uintptr_t>(me.modBaseAddr);
                size = me.modBaseSize;
                found = true;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

uintptr_t RemoteKernel32Base(DWORD pid) {
    uintptr_t base = 0;
    size_t size = 0;
    return RemoteModuleInfo(pid, L"kernel32.dll", base, size) ? base : 0;
}

uintptr_t RemoteLoadLibraryW(DWORD pid) {
    const uintptr_t local = reinterpret_cast<uintptr_t>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
    const uintptr_t remote = RemoteKernel32Base(pid);
    const uintptr_t localBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"kernel32.dll"));
    if (!remote || !local || !localBase) return 0;
    return remote + (local - localBase);
}

// Waits for `moduleName` to show up in the target and returns its base.
bool ModulePresent(DWORD pid, const std::wstring& moduleName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    bool found = false;
    if (Module32FirstW(snap, &me)) {
        do {
            if (_wcsicmp(me.szModule, moduleName.c_str()) == 0) { found = true; break; }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

uintptr_t WaitForModule(DWORD pid, const std::wstring& moduleName, int seconds) {
    for (int i = 0; i < seconds * 10; ++i) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (snap != INVALID_HANDLE_VALUE) {
            MODULEENTRY32W me{};
            me.dwSize = sizeof(me);
            uintptr_t base = 0;
            if (Module32FirstW(snap, &me)) {
                do {
                    if (_wcsicmp(me.szModule, moduleName.c_str()) == 0) {
                        base = reinterpret_cast<uintptr_t>(me.modBaseAddr);
                        break;
                    }
                } while (Module32NextW(snap, &me));
            }
            CloseHandle(snap);
            if (base) return base;
        }
        Sleep(100);
    }
    return 0;
}

// ----------------------------------------------------------------- methods --

using NtCreateThreadExFn = LONG(NTAPI*)(PHANDLE, ACCESS_MASK, PVOID, HANDLE, PVOID, PVOID,
                                        ULONG, SIZE_T, SIZE_T, SIZE_T, PVOID);

bool InjectCreateThread(HANDLE proc, uintptr_t loadLibrary, LPVOID remote) {
    HANDLE th = CreateRemoteThread(proc, nullptr, 0,
                                   reinterpret_cast<LPTHREAD_START_ROUTINE>(loadLibrary),
                                   remote, 0, nullptr);
    if (!th) {
        printf("  [!] CreateRemoteThread failed (%lu)\n", GetLastError());
        return false;
    }
    WaitForSingleObject(th, 15000);
    CloseHandle(th);
    return true;
}

bool InjectNtCreateThread(HANDLE proc, uintptr_t loadLibrary, LPVOID remote) {
    auto fn = reinterpret_cast<NtCreateThreadExFn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateThreadEx"));
    if (!fn) {
        printf("  [!] NtCreateThreadEx unavailable\n");
        return false;
    }
    HANDLE th = nullptr;
    LONG st = fn(&th, THREAD_ALL_ACCESS, nullptr, proc,
                 reinterpret_cast<PVOID>(loadLibrary), remote, 0, 0, 0, 0, nullptr);
    if (st != 0 || !th) {
        printf("  [!] NtCreateThreadEx failed (0x%lX)\n", static_cast<unsigned long>(st));
        return false;
    }
    WaitForSingleObject(th, 15000);
    CloseHandle(th);
    return true;
}

// Suspends one thread of the target, runs LoadLibraryW from a small remote
// stub, then restores the thread exactly with NtContinue. Works when thread
// creation is being watched and when the thread was suspended inside a syscall
// (a plain "set RIP to LoadLibraryW, push a return address" fails there).
bool InjectHijack(HANDLE proc, DWORD pid, uintptr_t loadLibrary, LPVOID remote) {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const uintptr_t ntContinue = reinterpret_cast<uintptr_t>(GetProcAddress(ntdll, "NtContinue"));
    if (!ntContinue) {
        printf("  [!] NtContinue unavailable\n");
        return false;
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        printf("  [!] thread snapshot failed (%lu)\n", GetLastError());
        return false;
    }

    std::vector<DWORD> tids;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID == pid) tids.push_back(te.th32ThreadID);
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    if (tids.empty()) {
        printf("  [!] no thread found to hijack\n");
        return false;
    }

    // A thread suspended inside NtDelayExecution / NtWaitForSingleObject loses
    // a SetThreadContext RIP when the kernel restores its trap frame on resume.
    // Prefer a thread currently executing normal user code.
    struct Range { uintptr_t base, size; };
    std::vector<Range> waitRanges;
    for (const wchar_t* name : {L"ntdll.dll", L"win32u.dll", L"kernelbase.dll", L"kernel32.dll"}) {
        uintptr_t b = 0;
        size_t s = 0;
        if (RemoteModuleInfo(pid, name, b, s) && s) waitRanges.push_back({b, s});
    }

    DWORD tid = tids.front();
    int bestScore = -1;
    for (DWORD candidate : tids) {
        HANDLE probe = OpenThread(THREAD_QUERY_INFORMATION | THREAD_GET_CONTEXT, FALSE, candidate);
        if (!probe) continue;
        CONTEXT c{};
        c.ContextFlags = CONTEXT_CONTROL;
        int score = 0;
        if (GetThreadContext(probe, &c)) {
            bool inWait = false;
            for (const Range& r : waitRanges) {
                if (c.Rip >= r.base && c.Rip < r.base + r.size) { inWait = true; break; }
            }
            score = inWait ? 0 : 2;
        }
        CloseHandle(probe);
        if (score > bestScore) {
            bestScore = score;
            tid = candidate;
        }
        if (bestScore == 2) break;
    }

    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT |
                               THREAD_QUERY_INFORMATION,
                           FALSE, tid);
    if (!th) {
        printf("  [!] OpenThread(%lu) failed (%lu)\n", tid, GetLastError());
        return false;
    }

    if (SuspendThread(th) == static_cast<DWORD>(-1)) {
        printf("  [!] SuspendThread failed (%lu)\n", GetLastError());
        CloseHandle(th);
        return false;
    }

    CONTEXT original{};
    original.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(th, &original)) {
        printf("  [!] GetThreadContext failed (%lu)\n", GetLastError());
        ResumeThread(th);
        CloseHandle(th);
        return false;
    }

    // Two remote buffers: the saved context and the stub. Both are freed once
    // the DLL has appeared.
    LPVOID savedCtxMem = VirtualAllocEx(proc, nullptr, sizeof(original),
                                        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    LPVOID stubMem = VirtualAllocEx(proc, nullptr, 128, MEM_COMMIT | MEM_RESERVE,
                                    PAGE_EXECUTE_READWRITE);
    if (!savedCtxMem || !stubMem) {
        printf("  [!] cannot allocate stub memory (%lu)\n", GetLastError());
        if (savedCtxMem) VirtualFreeEx(proc, savedCtxMem, 0, MEM_RELEASE);
        if (stubMem) VirtualFreeEx(proc, stubMem, 0, MEM_RELEASE);
        ResumeThread(th);
        CloseHandle(th);
        return false;
    }
    WriteProcessMemory(proc, savedCtxMem, &original, sizeof(original), nullptr);

    // x64 stub:
    //   and  rsp, -16
    //   sub  rsp, 0x20              ; shadow space for both calls
    //   mov  rax, LoadLibraryW
    //   mov  rcx, dllPath
    //   call rax
    //   mov  rcx, savedContext
    //   xor  rdx, rdx               ; NtContinue(ctx, FALSE)
    //   mov  rax, NtContinue
    //   call rax                    ; never returns
    std::vector<unsigned char> code;
    auto bytes = [&](std::initializer_list<unsigned char> b) {
        code.insert(code.end(), b.begin(), b.end());
    };
    auto imm64 = [&](uintptr_t v) {
        for (int i = 0; i < 8; ++i) code.push_back(static_cast<unsigned char>(v >> (8 * i)));
    };
    bytes({0x48, 0x83, 0xE4, 0xF0});
    bytes({0x48, 0x83, 0xEC, 0x20});
    bytes({0x48, 0xB8}); imm64(loadLibrary);
    bytes({0x48, 0xB9}); imm64(reinterpret_cast<uintptr_t>(remote));
    bytes({0xFF, 0xD0});
    bytes({0x48, 0xB9}); imm64(reinterpret_cast<uintptr_t>(savedCtxMem));
    bytes({0x48, 0x31, 0xD2});
    bytes({0x48, 0xB8}); imm64(ntContinue);
    bytes({0xFF, 0xD0});

    if (!WriteProcessMemory(proc, stubMem, code.data(), code.size(), nullptr)) {
        printf("  [!] cannot write the stub (%lu)\n", GetLastError());
        VirtualFreeEx(proc, savedCtxMem, 0, MEM_RELEASE);
        VirtualFreeEx(proc, stubMem, 0, MEM_RELEASE);
        ResumeThread(th);
        CloseHandle(th);
        return false;
    }

    CONTEXT hijack = original;
    hijack.Rip = reinterpret_cast<DWORD64>(stubMem);
    if (!SetThreadContext(th, &hijack)) {
        printf("  [!] SetThreadContext failed (%lu)\n", GetLastError());
        VirtualFreeEx(proc, savedCtxMem, 0, MEM_RELEASE);
        VirtualFreeEx(proc, stubMem, 0, MEM_RELEASE);
        ResumeThread(th);
        CloseHandle(th);
        return false;
    }

    ResumeThread(th);
    CloseHandle(th);
    printf("  [*] hijacked thread %lu via NtContinue stub\n", tid);

    // Give the stub time to finish before its memory is released. The caller
    // waits for the module anyway, so only a short guard is needed here.
    Sleep(150);
    VirtualFreeEx(proc, savedCtxMem, 0, MEM_RELEASE);
    VirtualFreeEx(proc, stubMem, 0, MEM_RELEASE);
    return true;
}

// Removes the injected module from the remote PEB loader lists (all three).
bool UnlinkModule(HANDLE proc, uintptr_t base) {
    using NtQueryInformationProcessFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    auto ntQuery = reinterpret_cast<NtQueryInformationProcessFn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    if (!ntQuery) return false;

    struct {
        PVOID Reserved1;
        PVOID PebBaseAddress;
        PVOID Reserved2[2];
        ULONG_PTR UniqueProcessId;
        PVOID Reserved3;
    } pbi{};

    if (ntQuery(proc, 0 /*ProcessBasicInformation*/, &pbi, sizeof(pbi), nullptr) != 0)
        return false;

    const uintptr_t peb = reinterpret_cast<uintptr_t>(pbi.PebBaseAddress);
    uintptr_t ldr = 0;
    if (!RemoteRead(proc, peb + kPebLdrOffset, ldr) || !ldr) return false;

    // All three loader lists hold the same entry structure; unlinking every
    // list covers every walker (load order, memory order, init order).
    const int listOffsets[] = {0x10, 0x20, 0x30};
    bool unlinked = false;

    for (int listOffset : listOffsets) {
        uintptr_t head = 0;
        if (!RemoteRead(proc, ldr + listOffset, head) || !head) continue;

        uintptr_t entry = 0;
        if (!RemoteRead(proc, head + kEntryFlinkOffset, entry)) continue;

        int guard = 0;
        while (entry && entry != head && guard++ < 512) {
            uintptr_t dllBase = 0, flink = 0;
            if (!RemoteRead(proc, entry + kEntryDllBaseOffset, dllBase)) break;
            if (!RemoteRead(proc, entry + kEntryFlinkOffset, flink)) break;

            if (dllBase == base) {
                uintptr_t blink = 0;
                if (RemoteRead(proc, entry + kEntryBlinkOffset, blink) && blink && flink) {
                    WriteProcessMemory(proc, reinterpret_cast<LPVOID>(blink + kEntryFlinkOffset),
                                       &flink, sizeof(flink), nullptr);
                    WriteProcessMemory(proc, reinterpret_cast<LPVOID>(flink + kEntryBlinkOffset),
                                       &blink, sizeof(blink), nullptr);
                    // Wipe the entry so a stale pointer reveals nothing.
                    unsigned char zero[0x40]{};
                    WriteProcessMemory(proc, reinterpret_cast<LPVOID>(entry), zero, sizeof(zero),
                                       nullptr);
                    unlinked = true;
                }
                break;
            }
            entry = flink;
        }
    }
    return unlinked;
}

// The DLL cannot call GetModuleFileName on a manually mapped module (no LDR
// entry). Leave its directory in an encoded local config it can read instead.
// `z.ini` is created once; dj can edit it to switch console/file channels.
void WriteBootstrap(const std::wstring& dllPath) {
    char app[MAX_PATH * 2]{};
    DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", app, sizeof(app));
    if (!n || n >= sizeof(app)) return;
    const std::string dir = std::string(app) + "\\Zaka";
    CreateDirectoryA(dir.c_str(), nullptr);

    const size_t slash = dllPath.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    const std::string plain = Narrow(dllPath.substr(0, slash));
    std::string encoded;
    encoded.reserve(plain.size());
    for (char c : plain) encoded.push_back(static_cast<char>(c ^ 0x5A));

    const std::string cfg = dir + "\\z.cfg";
    HANDLE f = CreateFileA(cfg.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(f, encoded.data(), static_cast<DWORD>(encoded.size()), &written, nullptr);
        CloseHandle(f);
    }

    const std::string ini = dir + "\\z.ini";
    static const char kDefaults[] =
        "; zaka runtime config\n"
        "console=0\n"
        "log=z.log\n"
        "cmd=z.cmd\n"
        "; dr = debug-register hooks (target bytes stay as on disk)\n"
        "; minhook = classic inline hook\n"
        "hook=dr\n";
    HANDLE g = CreateFileA(ini.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(g, kDefaults, sizeof(kDefaults) - 1, &written, nullptr);
        CloseHandle(g);
    }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        printf("usage: zaka-injector.exe <path\\to\\executor.dll> [process.exe] [options]\n");
        printf("       methods: manualmap (default in auto), createthread, ntcreatethread, hijack\n");
        printf("       default target: RobloxPlayerBeta.exe\n");
        printf("       run with --list to see running Roblox processes\n");
        return 1;
    }

    if (_wcsicmp(argv[1], L"--list") == 0) {
        ListProcesses();
        return 0;
    }

    std::wstring dllPath = argv[1];
    std::wstring target = L"RobloxPlayerBeta.exe";
    std::wstring method = L"auto";
    DWORD explicitPid = 0;
    int timeout = 20;
    int delayMs = 0;
    bool hide = true;
    bool listOnly = false;

    for (int i = 2; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--no-hide") {
            hide = false;
        } else if (a == L"--list") {
            listOnly = true;
        } else if (a == L"--method" && i + 1 < argc) {
            method = argv[++i];
        } else if (a == L"--timeout" && i + 1 < argc) {
            timeout = _wtoi(argv[++i]);
            if (timeout <= 0) timeout = 20;
        } else if (a == L"--delay" && i + 1 < argc) {
            delayMs = _wtoi(argv[++i]);
        } else if (a == L"--pid" && i + 1 < argc) {
            explicitPid = static_cast<DWORD>(_wtoi(argv[++i]));
        } else if (!a.empty() && a[0] != L'-') {
            target = a;
        }
    }

    if (listOnly) {
        ListProcesses();
        return 0;
    }

    if (GetFileAttributesW(dllPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("[!] %s does not exist\n", Narrow(dllPath).c_str());
        return 1;
    }
    wchar_t full[MAX_PATH * 2]{};
    if (GetFullPathNameW(dllPath.c_str(), MAX_PATH * 2, full, nullptr)) dllPath = full;

    EnableDebugPrivilege();
    SetConsoleOutputCP(CP_UTF8);

    DWORD pid = explicitPid;
    if (!pid) {
        for (int i = 0; i < timeout * 2 && !pid; ++i) {
            pid = FindProcessId(target.c_str());
            if (!pid) Sleep(500);
        }
    }
    if (!pid) {
        printf("[!] %s not running (waited %ds)\n", Narrow(target).c_str(), timeout);
        return 2;
    }
    printf("[+] target %s pid %lu\n", Narrow(target).c_str(), pid);

    if (delayMs > 0) Sleep(delayMs);

    HANDLE proc = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
    if (!proc) {
        proc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                               PROCESS_VM_WRITE | PROCESS_VM_READ | PROCESS_SUSPEND_RESUME,
                           FALSE, pid);
    }
    if (!proc) {
        printf("[!] OpenProcess failed (%lu) - run as administrator\n", GetLastError());
        return 3;
    }

    if (method == L"auto" || method == L"hijack" || method == L"manualmap") {
        WriteBootstrap(dllPath);
    }

    const std::wstring moduleName = BaseName(dllPath);

    // Stealthiest path first: no LDR entry, no load-image callbacks, PE header
    // erased after init. Falls through to the LoadLibrary based methods when
    // the image cannot be mapped (e.g. unusual TLS / dependency layout).
    if (method == L"auto" || method == L"manualmap") {
        printf("  [*] method manualmap\n");
        mm::Result mapped = mm::Map(proc, dllPath);
        if (mapped.ok) {
            printf("[+] mapped at %p (no loader entry)\n", reinterpret_cast<void*>(mapped.base));
            if (!mapped.note.empty()) printf("  [!] %s\n", mapped.note.c_str());
            if (ModulePresent(pid, moduleName)) {
                printf("  [!] module name is visible in the target loader list\n");
            } else {
                printf("  [+] not in the loader list (GetModuleFileName returns 0)\n");
            }
            printf(mapped.headerErased
                       ? "  [+] MZ / PE signatures cleared at %p (header page read-only)\n"
                       : "  [!] MZ / PE signatures still readable at %p\n",
                   reinterpret_cast<void*>(mapped.base));
            CloseHandle(proc);
            printf("[+] done - check the log channel\n");
            return 0;
        }
        printf("  [!] manual map failed: %s\n", mapped.error.c_str());
        if (!mapped.note.empty()) printf("  [!] %s\n", mapped.note.c_str());
        if (method == L"manualmap") {
            // An explicit --method must not silently fall back to another
            // technique: the user asked for a specific visibility profile.
            printf("[!] --method manualmap was requested, not retrying with LoadLibrary\n");
            CloseHandle(proc);
            return 8;
        }
    }

    const SIZE_T bytes = (dllPath.size() + 1) * sizeof(wchar_t);
    LPVOID remote = VirtualAllocEx(proc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) {
        printf("[!] VirtualAllocEx failed (%lu)\n", GetLastError());
        CloseHandle(proc);
        return 4;
    }
    if (!WriteProcessMemory(proc, remote, dllPath.c_str(), bytes, nullptr)) {
        printf("[!] WriteProcessMemory failed (%lu)\n", GetLastError());
        VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
        CloseHandle(proc);
        return 5;
    }

    const uintptr_t loadLibrary = RemoteLoadLibraryW(pid);
    if (!loadLibrary) {
        printf("[!] cannot resolve LoadLibraryW in the target\n");
        VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
        CloseHandle(proc);
        return 6;
    }

    auto tryMethod = [&](const std::wstring& name) -> uintptr_t {
        printf("  [*] method %s\n", std::string(name.begin(), name.end()).c_str());
        bool ok = false;
        if (name == L"createthread") {
            ok = InjectCreateThread(proc, loadLibrary, remote);
        } else if (name == L"ntcreatethread") {
            ok = InjectNtCreateThread(proc, loadLibrary, remote);
        } else if (name == L"hijack") {
            ok = InjectHijack(proc, pid, loadLibrary, remote);
        } else {
            return 0;
        }
        if (!ok) return 0;
        return WaitForModule(pid, moduleName, timeout > 5 ? 5 : timeout);
    };

    std::vector<std::wstring> order;
    if (method == L"auto") {
        order = {L"createthread", L"ntcreatethread", L"hijack"};
    } else {
        order = {method};
    }

    uintptr_t base = 0;
    for (const std::wstring& m : order) {
        base = tryMethod(m);
        if (base) break;
    }

    // Do not leave the full DLL path sitting in freed remote memory.
    if (remote) {
        std::vector<unsigned char> scrub(bytes, 0);
        WriteProcessMemory(proc, remote, scrub.data(), scrub.size(), nullptr);
        VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
    }

    if (!base) {
        printf("[!] module never appeared in the target.\n");
        printf("    If this is the current Roblox client, Hyperion blocked the load:\n");
        printf("    run as admin, or use the kernel/loader stage described in the README.\n");
        CloseHandle(proc);
        return 7;
    }

    printf("[+] %s loaded at %p\n", Narrow(moduleName).c_str(), reinterpret_cast<void*>(base));

    if (hide) {
        const bool ok = UnlinkModule(proc, base);
        printf(ok ? "[+] unlinked from the PEB loader list\n"
                  : "[!] PEB unlink failed (module is still listed)\n");
    }

    CloseHandle(proc);
    printf("[+] done - the executor console is in the target process\n");
    return 0;
}
