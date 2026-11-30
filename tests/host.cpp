// host.cpp - stand-in target process for injector / manual-map tests.
//
// The real acceptance test needs a live process to map a DLL into. This host:
//   * stays alive until told to quit and keeps a heartbeat file updated, so a
//     test script can tell whether injection crashed it,
//   * prints its own module list on demand (`mods`), which is how we check
//     that a manual-mapped image never appears in the loader list,
//   * keeps stdin/stdout wired to the console when started interactively and
//     runs headless when its stdio is a pipe (same as the executor does).
#include <windows.h>
#include <psapi.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

namespace {

std::string TestDir() {
    char buf[MAX_PATH * 2]{};
    DWORD n = GetEnvironmentVariableA("TEMP", buf, sizeof(buf));
    if (!n || n >= sizeof(buf)) return {};
    std::string dir = std::string(buf) + "\\zaka_test";
    CreateDirectoryA(dir.c_str(), nullptr);
    return dir;
}

void Heartbeat(const std::string& path, const char* tag) {
    for (;;) {
        FILE* f = fopen(path.c_str(), "wb");
        if (f) {
            fprintf(f, "%s alive pid=%lu tick=%llu\n", tag, GetCurrentProcessId(),
                    static_cast<unsigned long long>(GetTickCount64()));
            fclose(f);
        }
        Sleep(250);
    }
}

void PrintModules() {
    HMODULE mods[1024];
    DWORD needed = 0;
    const BOOL ok = EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed);
    const DWORD count = ok ? needed / sizeof(HMODULE) : 0;
    printf("  modules (%lu):\n", static_cast<unsigned long>(count));
    for (DWORD i = 0; i < count; ++i) {
        char name[MAX_PATH]{};
        if (GetModuleFileNameA(mods[i], name, MAX_PATH)) {
            const char* base = strrchr(name, '\\');
            printf("    %-40s %p\n", base ? base + 1 : name,
                   reinterpret_cast<void*>(mods[i]));
        }
    }
    printf("  end\n");
    fflush(stdout);
}

}  // namespace

int main() {
    SetConsoleOutputCP(CP_UTF8);
    const std::string dir = TestDir();
    const std::string beat = dir.empty() ? std::string() : dir + "\\host.beat";

    printf("[host] pid %lu\n", GetCurrentProcessId());
    fflush(stdout);

    if (!beat.empty()) {
        std::thread(Heartbeat, beat, "[host]").detach();
    }

    char buf[512]{};
    std::string line;
    while (fgets(buf, sizeof(buf), stdin)) {
        line.assign(buf);
        if (line.rfind("mods", 0) == 0) {
            PrintModules();
        } else if (line.rfind("pid", 0) == 0) {
            printf("  %lu\n", GetCurrentProcessId());
            fflush(stdout);
        } else if (line.rfind("quit", 0) == 0) {
            break;
        } else if (!line.empty() && line[0] != '\n') {
            printf("  commands: mods | pid | quit\n");
            fflush(stdout);
        }
        line.clear();
    }
    printf("[host] bye\n");
    return 0;
}
