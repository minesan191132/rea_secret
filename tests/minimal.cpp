// minimal.cpp - smallest DLL that still exercises the paths manual mapping
// has to get right: CRT init, C++ static initialisers, TLS callbacks and a
// HMODULE with no LDR entry.
//
// On DLL_PROCESS_ATTACH it writes %TEMP%\zaka_test\minimal.log with
//   attached=1            DllMain ran
//   ctor=1                static initialiser ran (CRT did its job)
//   module_name=<n>       GetModuleFileNameW(self): 0 means no LDR entry
//   tls=<v>               __declspec(thread) value (0 = TLS block missing)
//   mz=<n>                'M' 'Z' still readable at the image base?
//
// The test script compares that file with the expected values after an
// injection with --method manualmap.
#include <windows.h>

#include <cstdio>
#include <string>

namespace {

std::string TestDir() {
    char buf[MAX_PATH * 2]{};
    DWORD n = GetEnvironmentVariableA("TEMP", buf, sizeof(buf));
    if (!n || n >= sizeof(buf)) return {};
    std::string dir = std::string(buf) + "\\zaka_test";
    CreateDirectoryA(dir.c_str(), nullptr);
    return dir;
}

int g_ctorRan = 0;
__thread int g_tlsValue = 7;

struct CtorProbe {
    CtorProbe() { g_ctorRan = 1; }
};
CtorProbe g_probe;

void WriteLog(HMODULE self, const char* file) {
    const std::string dir = TestDir();
    if (dir.empty()) return;
    const std::string path = dir + "\\" + file;

    wchar_t wname[MAX_PATH]{};
    const DWORD nameLen = GetModuleFileNameW(self, wname, MAX_PATH);

    const unsigned char* base = reinterpret_cast<const unsigned char*>(self);
    unsigned char mz[2] = {'-', '-'};
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(base, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_COMMIT &&
        !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
        mz[0] = base[0] ? base[0] : '-';
        mz[1] = base[1] ? base[1] : '-';
    }

    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return;
    fprintf(f, "attached=1\n");
    fprintf(f, "ctor=%d\n", g_ctorRan);
    fprintf(f, "module_name=%lu\n", static_cast<unsigned long>(nameLen));
    fprintf(f, "tls=%d\n", g_tlsValue);
    fprintf(f, "mz=%c%c\n", mz[0] ? mz[0] : '-', mz[1] ? mz[1] : '-');
    fclose(f);
}

}  // namespace

extern "C" __declspec(dllexport) int ZakaProbe() {
    return g_ctorRan * 10 + g_tlsValue;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        // Touch the CRT so a missing CRT init shows up as a crash here rather
        // than later, and keep the module resident for the duration of the test.
        std::string probe("min");
        probe += "imal";
        volatile size_t keep = probe.size();
        (void)keep;
        WriteLog(module, "minimal.log");
        // Second snapshot, after the mapper has finished (it erases the image
        // signatures once DllMain returns): proves the process survives the
        // header change and that the signatures are really gone.
        struct Late {
            static DWORD WINAPI Run(void* arg) {
                Sleep(800);
                WriteLog(static_cast<HMODULE>(arg), "minimal.after.log");
                return 0;
            }
        };
        HANDLE th = CreateThread(nullptr, 0, Late::Run, module, 0, nullptr);
        if (th) CloseHandle(th);
    }
    return TRUE;
}
