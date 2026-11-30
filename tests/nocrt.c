// nocrt.c - DLL without a C runtime and without TLS.
//
// Isolates the manual mapper itself: if this maps and runs, the stub, the
// import resolution and the section layout are fine and the crash comes from
// whatever the CRT/static TLS of a normal DLL does during entry.
#include <windows.h>

static void WriteMarker(void) {
    char temp[512];
    DWORD n = GetEnvironmentVariableA("TEMP", temp, sizeof(temp));
    if (!n || n >= sizeof(temp)) return;

    char dir[600];
    wsprintfA(dir, "%s\\zaka_test", temp);
    CreateDirectoryA(dir, nullptr);

    char path[640];
    wsprintfA(path, "%s\\nocrt.log", dir);

    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    const char msg[] = "attached=1\n";
    DWORD written = 0;
    WriteFile(f, msg, sizeof(msg) - 1, &written, nullptr);
    CloseHandle(f);
}

BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        WriteMarker();
    }
    return TRUE;
}
