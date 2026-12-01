// main.cpp - Zaka Injector
//
// Maps executor.dll into a Roblox process with the manual mapper (mm::Map):
// no LDR entry is created, no load-image callback fires, and the PE header is
// erased after init - so there is no loader list entry to unlink afterwards.
//
// Manual mapping is the *only* path here (docs/ROADMAP.md P1-4): the former
// LoadLibrary-based methods (createthread / ntcreatethread / hijack) left an
// entry in ntdll's internal LdrpHashTable and AVL module indexes, which only a
// per-Windows-version unlink could cover - so the whole path was removed
// instead. It never falls back to anything: a failed map stops with exit 8.
//
// usage:
//   zaka-injector.exe <full\path\executor.dll> [process.exe] [options]
//   zaka-injector.exe <dll> --pid 1234 [options]
//
// options:
//   --method auto|manualmap    both are the manual map (kept for compat)
//   --timeout <seconds>   how long to wait for the process (20)
//   --delay <ms>          wait before injecting (0)
//   --kernel              BYOVD: load iqvw64e.sys, remove anticheat callbacks
//   --driver <path>       path to iqvw64e.sys (default: next to injector)
//   --list                list running Roblox processes and exit
#include <windows.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "manualmap.h"
#include "../driver/kdutil.h"

namespace {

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

// True when `moduleName` shows up in the target's loader list. After a manual
// map it must NOT - a hit here means the image really did get a loader entry
// (i.e. something fell back to LoadLibrary), which the injector reports.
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
        printf("       method: manual map only (no loader entry, nothing to unlink)\n");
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
    std::wstring driverPath;
    DWORD explicitPid = 0;
    int timeout = 20;
    int delayMs = 0;
    bool listOnly = false;
    bool useKernel = false;

    for (int i = 2; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--no-hide") {
            printf("[*] --no-hide ignored: manual map never creates a loader entry\n");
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
        } else if (a == L"--kernel") {
            useKernel = true;
        } else if (a == L"--driver" && i + 1 < argc) {
            driverPath = argv[++i];
            useKernel = true;
        } else if (!a.empty() && a[0] != L'-') {
            target = a;
        }
    }

    if (listOnly) {
        ListProcesses();
        return 0;
    }

    // The LoadLibrary-based methods left an entry in ntdll's LdrpHashTable and
    // AVL indexes (docs/ROADMAP.md P1-4) and are gone; refuse their names
    // instead of silently mapping something different from what was asked.
    if (method != L"auto" && method != L"manualmap") {
        printf("[!] --method %s was removed: manual map is the only path now\n",
               Narrow(method).c_str());
        printf("    (a manual-mapped image has no loader entry at all, so there is\n");
        printf("     nothing left in LdrpHashTable / the AVL indexes to erase)\n");
        return 1;
    }

    if (GetFileAttributesW(dllPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("[!] %s does not exist\n", Narrow(dllPath).c_str());
        return 1;
    }
    wchar_t full[MAX_PATH * 2]{};
    if (GetFullPathNameW(dllPath.c_str(), MAX_PATH * 2, full, nullptr)) dllPath = full;

    EnableDebugPrivilege();
    SetConsoleOutputCP(CP_UTF8);

    // --- kernel-mode bypass (BYOVD) ----------------------------------------
    if (useKernel) {
        printf("[*] kernel bypass requested\n");

        // Resolve driver path: --driver <path>, or iqvw64e.sys next to injector.
        std::string drvNarrow;
        if (!driverPath.empty()) {
            drvNarrow = Narrow(driverPath);
        } else {
            wchar_t self[MAX_PATH * 2]{};
            GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
            std::wstring selfStr(self);
            size_t slash = selfStr.find_last_of(L"\\/");
            if (slash != std::wstring::npos)
                drvNarrow = Narrow(selfStr.substr(0, slash + 1)) + "iqvw64e.sys";
        }

        if (drvNarrow.empty() || GetFileAttributesA(drvNarrow.c_str()) == INVALID_FILE_ATTRIBUTES) {
            printf("[!] driver not found: %s\n", drvNarrow.c_str());
            printf("    place iqvw64e.sys next to the injector or use --driver <path>\n");
            return 9;
        }

        std::string kdErr;
        if (!kd::Init(drvNarrow, kdErr)) {
            printf("[!] BYOVD init failed: %s\n", kdErr.c_str());
            return 9;
        }
        printf("  [+] vulnerable driver loaded (%s)\n", drvNarrow.c_str());

        kd::NeutraliseResult nr = kd::NeutraliseByName("hyperion");
        // Also try "byfron" in case the driver name changed.
        kd::NeutraliseResult nr2 = kd::NeutraliseByName("byfron");
        nr.processNotify += nr2.processNotify;
        nr.threadNotify  += nr2.threadNotify;
        nr.imageNotify   += nr2.imageNotify;
        nr.obCallbacks   += nr2.obCallbacks;

        const int total = nr.processNotify + nr.threadNotify +
                          nr.imageNotify + nr.obCallbacks;
        if (total > 0) {
            printf("  [+] neutralised %d callback(s): process=%d thread=%d image=%d ob=%d\n",
                   total, nr.processNotify, nr.threadNotify, nr.imageNotify, nr.obCallbacks);
        } else {
            printf("  [*] no anticheat callbacks found (may not be loaded yet)\n");
        }
    }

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

    WriteBootstrap(dllPath);

    const std::wstring moduleName = BaseName(dllPath);

    // The only injection path: no LDR entry, no load-image callbacks, PE header
    // erased after init. On failure the injector stops - it never falls back to
    // LoadLibrary, which would create exactly the loader entry (and the
    // LdrpHashTable / AVL residue this project removed) that the manual map
    // exists to avoid.
    printf("  [*] method manualmap\n");
    mm::Result mapped = mm::Map(proc, dllPath);
    if (!mapped.ok) {
        printf("  [!] manual map failed: %s\n", mapped.error.c_str());
        if (!mapped.note.empty()) printf("  [!] %s\n", mapped.note.c_str());
        printf("[!] no fallback path (LoadLibrary-based methods were removed, P1-4)\n");
        CloseHandle(proc);
        return 8;
    }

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
    if (useKernel) kd::Shutdown();
    printf("[+] done - check the log channel\n");
    return 0;
}
