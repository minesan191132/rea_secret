// drstandalone.cpp - the hookprobe experiment run as a plain EXE.
//
// The acceptance test maps hookprobe.dll into another process, so a failure
// there could be the manual mapper OR the debug-register engine. This file
// runs exactly the same workload (baseline, install, self calls, four worker
// threads) inside its own process to separate the two:
//
//   standalone passes  -> the engine is fine, the problem is the mapped image
//   standalone fails   -> the engine is broken, the mapper is innocent
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <string>

#include "drhook.h"

namespace {

volatile LONG g_nativeA = 0, g_nativeB = 0;
volatile LONG g_detourA = 0, g_detourB = 0;
volatile LONG g_forwardA = 0, g_forwardB = 0;
volatile LONG g_armTimeout = 0;

constexpr int kBaselineA = 10;
constexpr int kBaselineB = 5;
constexpr int kSelfCalls = 20;
constexpr int kWorkerThreads = 4;
constexpr int kWorkerCalls = 100;

void Logf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

extern "C" __attribute__((noinline, noclone, used, noipa)) int TargetA(int x) {
    InterlockedIncrement(&g_nativeA);
    return x + 1;
}

extern "C" __attribute__((noinline, noclone, used, noipa)) int TargetB(int x) {
    InterlockedIncrement(&g_nativeB);
    return x * 3 + 7;
}

extern "C" __attribute__((noinline, noclone)) int DetourA(int x) {
    drhook::Scope scope;
    InterlockedIncrement(&g_detourA);
    const int r = TargetA(x);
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
    Logf("worker%d_dr_armed=%s\n", id, DrString().c_str());
    for (int i = 0; i < kWorkerCalls; ++i) {
        TargetA(i);
        TargetB(i);
    }
    Logf("worker%d_dr_after=%s\n", id, DrString().c_str());
    return 0;
}

}  // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);

    for (int i = 0; i < kBaselineA; ++i) TargetA(i);
    for (int i = 0; i < kBaselineB; ++i) TargetB(i);
    Logf("baseline_a=%ld\nbaseline_b=%ld\n", g_nativeA, g_nativeB);
    const ULONGLONG start = GetTickCount64();

    Logf("install=%d\n", drhook::Install() ? 1 : 0);
    const bool okA = drhook::Add(reinterpret_cast<void*>(&TargetA),
                                 reinterpret_cast<void*>(&DetourA));
    const bool okB = drhook::Add(reinterpret_cast<void*>(&TargetB),
                                 reinterpret_cast<void*>(&DetourB));
    Logf("add_a=%d\nadd_b=%d\nslots=%d\n", okA ? 1 : 0, okB ? 1 : 0,
          drhook::Count());
    Logf("run_dr_installed=%s\n", DrString().c_str());

    ULONGLONG t0 = GetTickCount64();
    while (!drhook::ThreadArmed()) {
        if (GetTickCount64() - t0 > 5000) {
            InterlockedIncrement(&g_armTimeout);
            break;
        }
        Sleep(5);
    }
    Logf("armed_wait_ms=%llu\n",
         static_cast<unsigned long long>(GetTickCount64() - t0));

    for (int i = 0; i < kSelfCalls; ++i) {
        TargetA(i);
        TargetB(i);
    }
    Logf("self_native_a=%ld\nself_detour_a=%ld\nself_forward_a=%ld\n", g_nativeA,
         g_detourA, g_forwardA);
    Logf("run_dr_after_self=%s\n", DrString().c_str());
    Logf("hits_after_self=%lld t=%llu\n", drhook::Hits(),
         static_cast<unsigned long long>(GetTickCount64() - start));

    HANDLE workers[kWorkerThreads];
    int started = 0;
    for (int i = 0; i < kWorkerThreads; ++i) {
        workers[started] = CreateThread(nullptr, 0, &Worker,
                                        reinterpret_cast<void*>(static_cast<intptr_t>(i + 1)),
                                        0, nullptr);
        if (workers[started]) ++started;
    }
    if (started) {
        WaitForMultipleObjects(static_cast<DWORD>(started), workers, TRUE, 30000);
        for (int i = 0; i < started; ++i) CloseHandle(workers[i]);
    }

    const int expected = kSelfCalls + started * kWorkerCalls;
    Logf("after_workers t=%llu\n",
         static_cast<unsigned long long>(GetTickCount64() - start));
    Logf("worker_threads=%d\nworker_calls=%d\nexpected=%d\n", started,
         started * kWorkerCalls, expected);
    Logf("arm_timeouts=%ld\n", g_armTimeout);
    Logf("hits=%lld\npass=%lld\n", drhook::Hits(), drhook::PassThroughs());
    Logf("rearms=%lld\nrearm_zero=%lld\nrearm_err=%lld\nrearm_bad=%lld\n",
         drhook::Rearms(), drhook::RearmWantedNothing(), drhook::RearmFailures(),
         drhook::RearmBadReadback());
    Logf("native_a=%ld\ndetour_a=%ld\nforward_a=%ld\n", g_nativeA, g_detourA, g_forwardA);
    Logf("native_b=%ld\ndetour_b=%ld\nforward_b=%ld\n", g_nativeB, g_detourB, g_forwardB);

    const bool pass = g_detourA == expected && g_forwardA == expected &&
                      g_nativeA == kBaselineA + expected &&
                      g_detourB == expected && g_forwardB == expected &&
                      g_nativeB == kBaselineB + expected && g_armTimeout == 0;
    Logf("%s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
