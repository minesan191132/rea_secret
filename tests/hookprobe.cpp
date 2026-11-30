// hookprobe.cpp - acceptance target for the debug-register hook engine
// (docs/ROADMAP.md, "Giấu vùng hook inline").
//
// tests/test_hook_stealth.py maps this into host.exe, then checks what the
// engine promises:
//
//   * the two hooked functions' bytes in memory are still the bytes that sit
//     in hookprobe.dll on disk - nothing was overwritten, no 5-byte jump,
//     no trampoline - *while the hooks are live*,
//   * every call went through the detour and back into the original exactly
//     once,
//   * threads created *after* the hook was installed are hooked too, which is
//     only possible if the sweeper arms new threads (they inherit no debug
//     registers from their creator - measured),
//   * nothing re-fires: the process finishes instead of hanging.
//
// Everything it finds is written to %TEMP%\zaka_test\hookprobe.log; the byte
// comparison itself happens on the Python side, which has the file.
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#include "drhook.h"

namespace {

HMODULE g_self = nullptr;

volatile LONG g_nativeA = 0, g_nativeB = 0;
volatile LONG g_detourA = 0, g_detourB = 0;
volatile LONG g_forwardA = 0, g_forwardB = 0;
volatile LONG g_armTimeout = 0;

constexpr int kBaselineA = 10;
constexpr int kBaselineB = 5;
constexpr int kSelfCalls = 20;
constexpr int kWorkerThreads = 4;
constexpr int kWorkerCalls = 100;

std::string g_log;
CRITICAL_SECTION g_logLock;
bool g_logLockReady = false;

void Appendf(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    const size_t take = static_cast<size_t>(n) < sizeof buf - 1
                            ? static_cast<size_t>(n)
                            : sizeof buf - 1;
    // The workers log too. The sweeper never touches this lock, so a thread
    // suspended mid-append only delays the writer for the length of one arm.
    if (g_logLockReady) EnterCriticalSection(&g_logLock);
    g_log.append(buf, take);
    if (g_logLockReady) LeaveCriticalSection(&g_logLock);
}

// ------------------------------------------------------------- targets ----
//
// noipa, not merely noinline/noclone: the caller must not be allowed to reason
// about what these bodies do to registers. GCC keeps a caller's loop counter
// in a volatile register across `call TargetA` when it can see the body never
// touches it - legal IPA, and exactly what a debug-register detour destroys,
// because execution is redirected to DetourA, which clobbers volatiles per the
// ABI. The address drhook registers must also stay the address that is called,
// so noclone remains part of it.

extern "C" __attribute__((noinline, noclone, used, noipa)) int TargetA(int x) {
    InterlockedIncrement(&g_nativeA);
    return x + 1;
}

extern "C" __attribute__((noinline, noclone, used, noipa)) int TargetB(int x) {
    InterlockedIncrement(&g_nativeB);
    return x * 3 + 7;
}

std::string DrString();  // defined with the image helpers below

volatile LONG g_loggedEntry = 0;
volatile LONG g_loggedExit = 0;

void LogOnce(volatile LONG* flag, const char* tag) {
    if (InterlockedCompareExchange(flag, 1, 0) == 0) {
        Appendf("%s=%s\n", tag, DrString().c_str());
    }
}

extern "C" __attribute__((noinline, noclone)) int DetourA(int x) {
    drhook::Scope scope;  // first statement: masks this thread, re-arms on exit
    LogOnce(&g_loggedEntry, "detour_entry_dr");
    InterlockedIncrement(&g_detourA);
    const int r = TargetA(x);  // the original, called in place
    LogOnce(&g_loggedExit, "detour_exit_dr");
    InterlockedIncrement(&g_forwardA);
    return r;
}

extern "C" __attribute__((noinline, noclone)) int DetourB(int x) {
    drhook::Scope scope;
    InterlockedIncrement(&g_detourB);
    const int r = TargetB(x);
    InterlockedIncrement(&g_forwardB);
    return r;
}

// ---------------------------------------------------------------- image ----

bool Readable(const void* p) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(p, &mbi, sizeof mbi)) return false;
    if (mbi.State != MEM_COMMIT) return false;
    switch (mbi.Protect & 0xFF) {
        case PAGE_READONLY:
        case PAGE_READWRITE:
        case PAGE_WRITECOPY:
        case PAGE_EXECUTE_READ:
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY:
            return true;
        default:
            return false;
    }
}

// The mapper deliberately erased "MZ" and "PE\0\0", so neither signature can
// be used here - e_lfanew, the file header and the section table are what is
// left, and that is exactly what identifies the image. Returns "" when the
// header checks out, otherwise the name of the check that failed.
const char* WhyNot(const BYTE* base) {
    if (!Readable(base)) return "unreadable";
    const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_lfanew < 0x40 || dos->e_lfanew > 0x1000) return "e_lfanew";
    if (!Readable(base + dos->e_lfanew + sizeof(IMAGE_NT_HEADERS))) {
        return "nt_unreadable";
    }
    const IMAGE_NT_HEADERS* nt =
        reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature == IMAGE_NT_SIGNATURE) return "";  // LoadLibrary image
    if (nt->FileHeader.NumberOfSections == 0 ||
        nt->FileHeader.NumberOfSections > 96) {
        return "nsec";
    }
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return "magic";
    if (nt->OptionalHeader.SizeOfImage < 0x1000 ||
        nt->OptionalHeader.SizeOfImage > 0x40000000) {
        return "sizeimage";
    }
    return "";
}

bool Plausible(const BYTE* base) { return WhyNot(base)[0] == '\0'; }

void DiagnoseHeader(const BYTE* base) {
    MEMORY_BASIC_INFORMATION mbi{};
    VirtualQuery(base, &mbi, sizeof mbi);
    Appendf("hdr_protect=%lx hdr_state=%lx hdr_why=%s\n",
            static_cast<unsigned long>(mbi.Protect),
            static_cast<unsigned long>(mbi.State), WhyNot(base));
    if (!Readable(base)) return;
    const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    Appendf("hdr_e_lfanew=%lx\n", static_cast<unsigned long>(dos->e_lfanew));
    if (dos->e_lfanew < 0x40 || dos->e_lfanew > 0x1000) return;
    const IMAGE_NT_HEADERS* nt =
        reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    Appendf("hdr_sig=%08lx nsec=%u magic=%x image=%lx\n",
            static_cast<unsigned long>(nt->Signature),
            static_cast<unsigned>(nt->FileHeader.NumberOfSections),
            static_cast<unsigned>(nt->OptionalHeader.Magic),
            static_cast<unsigned long>(nt->OptionalHeader.SizeOfImage));
}

BYTE* FindBase(const void* probe) {
    Appendf("g_self=%p probe=%p\n", reinterpret_cast<void*>(g_self), probe);
    if (g_self) DiagnoseHeader(reinterpret_cast<BYTE*>(g_self));
    if (g_self && Plausible(reinterpret_cast<BYTE*>(g_self))) {
        return reinterpret_cast<BYTE*>(g_self);
    }
    BYTE* p = reinterpret_cast<BYTE*>(
        reinterpret_cast<uintptr_t>(probe) & ~uintptr_t{0xFFFF});
    Appendf("scan_from=%p\n", static_cast<void*>(p));
    int tried = 0;
    for (int i = 0; i < 64 && p != nullptr; ++i, p -= 0x10000) {
        ++tried;
        if (Plausible(p)) {
            Appendf("scan_hit=%p after %d\n", static_cast<void*>(p), tried);
            return p;
        }
    }
    Appendf("scan_failed=%d tried=%d\n", g_self ? 1 : 0, tried);
    return nullptr;
}

// Raw debug registers of the calling thread, straight from the OS.
std::string DrString() {
    CONTEXT c;
    ZeroMemory(&c, sizeof c);
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(GetCurrentThread(), &c)) {
        char err[32];
        snprintf(err, sizeof err, "err%lu", GetLastError());
        return err;
    }
    char buf[80];
    snprintf(buf, sizeof buf, "%016llx,%016llx,%016llx",
             static_cast<unsigned long long>(c.Dr0),
             static_cast<unsigned long long>(c.Dr1),
             static_cast<unsigned long long>(c.Dr7));
    return buf;
}

struct Region {
    bool ok = false;
    DWORD rva = 0;
    size_t size = 0;
    std::string hex;
};

// Dumps `want` bytes of live memory at `p`, capped at the rest of the section
// it falls in so the dump never runs past the image.
Region DumpRegion(const BYTE* base, const void* p, size_t want) {
    Region out;
    if (!base || !p) return out;
    const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const IMAGE_NT_HEADERS* nt =
        reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const DWORD rva = static_cast<DWORD>(reinterpret_cast<const BYTE*>(p) - base);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);

    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const DWORD va = sec[i].VirtualAddress;
        const DWORD vsz = sec[i].Misc.VirtualSize;
        if (rva < va || rva >= va + vsz) continue;
        const DWORD raw = sec[i].PointerToRawData;
        const DWORD rawsz = sec[i].SizeOfRawData;
        const DWORD delta = rva - va;
        if (delta >= rawsz) return out;  // in the zero padding: no file bytes
        size_t n = want;
        if (delta + n > rawsz) n = rawsz - delta;
        const BYTE* mem = base + rva;
        if (!Readable(mem)) return out;

        out.ok = true;
        out.rva = rva;
        out.size = n;
        char hex[8 + 2];
        for (size_t k = 0; k < n; ++k) {
            snprintf(hex, sizeof hex, "%02x", mem[k]);
            out.hex += hex;
        }
        return out;
    }
    return out;
}

void WriteLog() {
    char dir[MAX_PATH * 2]{};
    DWORD n = GetEnvironmentVariableA("TEMP", dir, sizeof dir);
    if (!n || n >= sizeof dir) return;
    std::string path = std::string(dir) + "\\zaka_test";
    CreateDirectoryA(path.c_str(), nullptr);
    path += "\\hookprobe.log";
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return;
    fwrite(g_log.data(), 1, g_log.size(), f);
    fclose(f);
}

// ----------------------------------------------------------------- run ----

std::string g_workerArmed;
std::string g_workerAfter;

DWORD WINAPI Worker(LPVOID arg) {
    const int id = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    const ULONGLONG t0 = GetTickCount64();
    while (!drhook::ThreadArmed()) {
        if (GetTickCount64() - t0 > 5000) {
            InterlockedIncrement(&g_armTimeout);
            break;
        }
        Sleep(5);
    }
    if (id == 1) g_workerArmed = DrString();
    for (int i = 0; i < kWorkerCalls; ++i) {
        TargetA(i);
        TargetB(i);
    }
    if (id == 1) g_workerAfter = DrString();
    return 0;
}

DWORD WINAPI Run(LPVOID) {
    InitializeCriticalSectionAndSpinCount(&g_logLock, 0x1000);
    g_logLockReady = true;
    Sleep(100);  // let the target process get on with its own business

    const BYTE* base = FindBase(reinterpret_cast<const void*>(&TargetA));
    Appendf("base_ok=%d\n", base ? 1 : 0);

    // 1. baseline, before anything is hooked
    for (int i = 0; i < kBaselineA; ++i) TargetA(i);
    for (int i = 0; i < kBaselineB; ++i) TargetB(i);
    const LONG native0A = g_nativeA;
    const LONG native0B = g_nativeB;
    Appendf("baseline_a=%ld\nbaseline_b=%ld\n", native0A, native0B);

    // 2. install
    Appendf("install=%d\n", drhook::Install() ? 1 : 0);
    const bool okA = drhook::Add(reinterpret_cast<void*>(&TargetA),
                                 reinterpret_cast<void*>(&DetourA));
    const bool okB = drhook::Add(reinterpret_cast<void*>(&TargetB),
                                 reinterpret_cast<void*>(&DetourB));
    Appendf("add_a=%d\nadd_b=%d\nslots=%d\n", okA ? 1 : 0, okB ? 1 : 0,
            drhook::Count());
    Appendf("run_dr_installed=%s\n", DrString().c_str());

    // 3. this thread: armed by Add()'s own sweep
    ULONGLONG t0 = GetTickCount64();
    while (!drhook::ThreadArmed()) {
        if (GetTickCount64() - t0 > 5000) {
            InterlockedIncrement(&g_armTimeout);
            break;
        }
        Sleep(5);
    }
    Appendf("armed_wait_ms=%llu\n", static_cast<unsigned long long>(GetTickCount64() - t0));
    for (int i = 0; i < kSelfCalls; ++i) {
        TargetA(i);
        TargetB(i);
    }
    Appendf("self_calls=%d\n", kSelfCalls);
    Appendf("self_native_a=%ld\nself_detour_a=%ld\nself_forward_a=%ld\n", g_nativeA,
            g_detourA, g_forwardA);
    Appendf("self_native_b=%ld\nself_detour_b=%ld\nself_forward_b=%ld\n", g_nativeB,
            g_detourB, g_forwardB);
    Appendf("run_dr_after_self=%s\n", DrString().c_str());
    Appendf("hits_after_self=%lld\n", drhook::Hits());

    // 4. threads that did not exist when the hooks went in
    HANDLE workers[kWorkerThreads];
    int started = 0;
    for (int i = 0; i < kWorkerThreads; ++i) {
        workers[started] = CreateThread(nullptr, 0, &Worker,
                                        reinterpret_cast<void*>(
                                            static_cast<intptr_t>(i + 1)),
                                        0, nullptr);
        if (workers[started]) ++started;
    }
    if (started) {
        WaitForMultipleObjects(static_cast<DWORD>(started), workers, TRUE, 30000);
        for (int i = 0; i < started; ++i) CloseHandle(workers[i]);
    }
    Appendf("worker_threads=%d\nworker_calls=%d\n", started,
            started * kWorkerCalls);
    Appendf("arm_timeouts=%ld\n", g_armTimeout);
    Appendf("worker1_dr_armed=%s\n", g_workerArmed.c_str());
    Appendf("worker1_dr_after=%s\n", g_workerAfter.c_str());
    Appendf("hits=%lld\npass=%lld\n", drhook::Hits(), drhook::PassThroughs());
    Appendf("rearms=%lld\nrearm_zero=%lld\nrearm_err=%lld\n", drhook::Rearms(),
            drhook::RearmWantedNothing(), drhook::RearmFailures());

    // 5. bookkeeping
    Appendf("native_a=%ld\ndetour_a=%ld\nforward_a=%ld\n", g_nativeA, g_detourA,
            g_forwardA);
    Appendf("native_b=%ld\ndetour_b=%ld\nforward_b=%ld\n", g_nativeB, g_detourB,
            g_forwardB);

    // 6. the point of the whole thing: the live bytes vs. the file
    const Region ra = DumpRegion(base, reinterpret_cast<const void*>(&TargetA), 64);
    const Region rb = DumpRegion(base, reinterpret_cast<const void*>(&TargetB), 64);
    Appendf("rva_a=%08lx\nsize_a=%zu\nhex_a=%s\n", ra.ok ? ra.rva : 0, ra.size,
            ra.ok ? ra.hex.c_str() : "");
    Appendf("rva_b=%08lx\nsize_b=%zu\nhex_b=%s\n", rb.ok ? rb.rva : 0, rb.size,
            rb.ok ? rb.hex.c_str() : "");

    Appendf("done=1\n");
    WriteLog();
    return 0;
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = module;
        DisableThreadLibraryCalls(module);
        HANDLE th = CreateThread(nullptr, 0, &Run, nullptr, 0, nullptr);
        if (th) CloseHandle(th);
    }
    return TRUE;
}
