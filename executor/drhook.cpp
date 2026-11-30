// drhook.cpp - see drhook.h for the contract; this is the implementation.
//
// The mechanism end to end:
//
//   Add(target, detour)
//     claims one of the four process-wide debug slots and arms Dr0-Dr3/Dr7 on
//     every thread of the process. This has to be repeated: a thread created
//     afterwards does NOT inherit the debug registers of the thread that
//     created it (measured - a child starts with none), which is what the
//     sweeper thread is for.
//
//   a thread executes `target`
//     the CPU raises EXCEPTION_SINGLE_STEP before the first instruction ever
//     runs. Our handler - registered first, so it sees the event before any
//     other - masks the slot off in that thread's context and moves Rip onto
//     the detour. Masking is not optional: an execute breakpoint re-fires on
//     the very same instruction forever if it is left enabled (the engine
//     hangs the process within microseconds otherwise - also measured). RIP,
//     the argument registers and the return address are still exactly where
//     the caller left them, so the detour runs as if it had been called.
//
//   the detour runs and calls the original
//     calling `target` from inside the detour cannot re-enter: the slot is
//     switched off for this thread, and even if the sweeper put it back the
//     handler sees the thread's in-detour mask and lets the call run natively.
//
//   the detour returns
//     Scope's destructor clears the mask bit and re-arms this thread's debug
//     registers, so the next call traps again. Re-arming is a
//     Get/SetThreadContext pair on the current thread, which works without
//     suspending anything (measured).
//
//   sweeper thread
//     every 150ms arms threads it has never seen (new threads only - known
//     threads are skipped without touching them), every 2s it re-verifies
//     every thread, which is the self-healing path. While a thread is
//     suspended this code only ever calls Get/SetThreadContext - it
//     allocates, opens handles and takes locks before and after the
//     suspension window, never during, so it cannot deadlock against a
//     suspended thread holding the heap or loader lock.
#include "drhook.h"

#include <windows.h>
#include <tlhelp32.h>

#include <cstdint>

namespace drhook {
namespace {

constexpr int kSlots = 4;

// Publish order matters: the handler reads `detour` only after it has seen a
// non-null `target` for that slot.
void* volatile g_target[kSlots] = {};
void* volatile g_detour[kSlots] = {};

volatile LONG g_installed = 0;  // Install() got as far as the handler
volatile LONG g_ready = 0;       // handler + sweeper are up
volatile LONG g_stop = 0;
volatile LONG g_live = 0;        // slots in use
volatile LONG g_hits = 0;         // handler -> detour redirects
volatile LONG g_pass = 0;         // handler -> natively executed originals
volatile LONG g_rearms = 0;       // Scope dtor re-armed its thread
volatile LONG g_rearmZero = 0;    // ... but the desired state was empty
volatile LONG g_rearmErr = 0;     // ... Get/SetThreadContext failed
volatile LONG g_rearmBad = 0;      // ... readback right after Set != wanted
HANDLE g_veh = nullptr;
HANDLE g_sweeper = nullptr;
DWORD g_tls = TLS_OUT_OF_INDEXES;
CRITICAL_SECTION g_armedLock;
bool g_lockReady = false;

// Threads whose debug registers already match Desired(). Fixed size: the
// sweeper must not allocate while it may hold a thread suspended.
constexpr DWORD kMaxArmed = 512;
DWORD g_armed[kMaxArmed];
volatile LONG g_armedCount = 0;
volatile LONG g_armOverflow = 0;

// Per-thread state packed into one TLS slot:
//   bits 0-3   slots whose detour is running on this thread (in-detour mask)
//   bits 8-11  slot + 1 the handler last redirected through
constexpr unsigned kMaskBits = 0x00F;
constexpr unsigned kLastShift = 8;

// Bits of Dr7 we own: the eight enable bits (0-7) and the four R/W+LEN pairs
// (16-31). Bits 8-15 (exact/trace flags and the CPU's reserved bits) are left
// whatever the OS handed us.
constexpr DWORD64 kOwnDr7 = 0xFFFF00FFull;

unsigned TlsRead() {
    if (g_tls == TLS_OUT_OF_INDEXES) return 0;
    const DWORD err = GetLastError();  // TlsGetValue clears it otherwise
    const unsigned v = static_cast<unsigned>(
        reinterpret_cast<uintptr_t>(TlsGetValue(g_tls)));
    SetLastError(err);
    return v;
}

void TlsWrite(unsigned v) {
    if (g_tls == TLS_OUT_OF_INDEXES) return;
    const DWORD err = GetLastError();
    TlsSetValue(g_tls, reinterpret_cast<void*>(uintptr_t{v & 0xFFFu}));
    SetLastError(err);
}

DWORD64 GetDr(const CONTEXT* c, int i) {
    switch (i) {
        case 0: return c->Dr0;
        case 1: return c->Dr1;
        case 2: return c->Dr2;
        default: return c->Dr3;
    }
}

void SetDr(CONTEXT* c, int i, DWORD64 v) {
    switch (i) {
        case 0: c->Dr0 = v; break;
        case 1: c->Dr1 = v; break;
        case 2: c->Dr2 = v; break;
        default: c->Dr3 = v; break;
    }
}

// What every thread should be carrying right now. The table is written with
// interlocked stores, so this may run concurrently with Add()/Remove().
struct Drs {
    DWORD64 dr[kSlots];
    DWORD64 dr7;  // enable bits only
};

void Desired(Drs* out) {
    for (int i = 0; i < kSlots; ++i) out->dr[i] = 0;
    out->dr7 = 0;
    for (int i = 0; i < kSlots; ++i) {
        void* t = g_target[i];
        if (!t) continue;
        out->dr[i] = reinterpret_cast<DWORD64>(t);
        out->dr7 |= DWORD64{1} << (2 * i);  // local enable, condition = execute
    }
}

// Rewrites `c` in place so it matches `want`. Returns true when it changed.
bool Apply(const Drs& want, CONTEXT* c) {
    bool diff = false;
    for (int i = 0; i < kSlots; ++i) {
        if (GetDr(c, i) != want.dr[i]) {
            SetDr(c, i, want.dr[i]);
            diff = true;
        }
    }
    if ((c->Dr7 & kOwnDr7) != want.dr7) {
        c->Dr7 = (c->Dr7 & ~kOwnDr7) | want.dr7;
        diff = true;
    }
    return diff;
}

// ------------------------------------------------------------------ armed ---

bool IsArmed(DWORD tid) {
    if (!g_lockReady) return false;
    EnterCriticalSection(&g_armedLock);
    bool found = false;
    for (LONG i = 0; i < g_armedCount; ++i) {
        if (g_armed[i] == tid) { found = true; break; }
    }
    LeaveCriticalSection(&g_armedLock);
    return found;
}

void MarkArmed(DWORD tid) {
    if (!g_lockReady) return;
    EnterCriticalSection(&g_armedLock);
    bool have = false;
    for (LONG i = 0; i < g_armedCount; ++i) {
        if (g_armed[i] == tid) { have = true; break; }
    }
    if (!have) {
        const LONG used = g_armedCount;
        if (used < static_cast<LONG>(kMaxArmed)) {
            g_armed[used] = tid;
            g_armedCount = used + 1;
        } else {
            // Table full: forget everything so the next pass re-checks all
            // threads instead of silently skipping new ones.
            g_armedCount = 0;
            InterlockedExchange(&g_armOverflow, 1);
        }
    }
    LeaveCriticalSection(&g_armedLock);
}

void UnmarkArmed(DWORD tid) {
    if (!g_lockReady) return;
    EnterCriticalSection(&g_armedLock);
    for (LONG i = 0; i < g_armedCount; ++i) {
        if (g_armed[i] == tid) {
            const LONG used = g_armedCount;
            g_armed[i] = g_armed[used - 1];
            g_armedCount = used - 1;
            break;
        }
    }
    LeaveCriticalSection(&g_armedLock);
}

// ------------------------------------------------------------------- arm ----

void ArmSelf(const Drs& want) {
    InterlockedIncrement(&g_rearms);
    if (want.dr7 == 0) InterlockedIncrement(&g_rearmZero);
    CONTEXT c;
    ZeroMemory(&c, sizeof c);
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(GetCurrentThread(), &c)) {
        InterlockedIncrement(&g_rearmErr);
        return;
    }
    Apply(want, &c);
    if (!SetThreadContext(GetCurrentThread(), &c)) {
        InterlockedIncrement(&g_rearmErr);
        return;
    }
    // Read straight back: a successful SetThreadContext whose result does not
    // stick would otherwise look exactly like a working re-arm.
    CONTEXT back;
    ZeroMemory(&back, sizeof back);
    back.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(GetCurrentThread(), &back) ||
        (back.Dr7 & kOwnDr7) != want.dr7 || back.Dr0 != want.dr[0] ||
        back.Dr1 != want.dr[1]) {
        InterlockedIncrement(&g_rearmBad);
    }
}

void ArmHandle(HANDLE thread, const Drs& want) {
    CONTEXT c;
    ZeroMemory(&c, sizeof c);
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(thread, &c)) return;
    if (!Apply(want, &c)) return;
    SetThreadContext(thread, &c);
}

// Arms every thread of this process.
//
//  pass 1 opens handles and decides who needs work - nothing is suspended yet;
//  pass 2 suspends, arms, resumes, one thread at a time, with no allocation
//        and no lock held in between.
void Sweep(bool full) {
    Drs want;
    Desired(&want);

    const DWORD self = GetCurrentThreadId();
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;

    DWORD tids[kMaxArmed];
    HANDLE handles[kMaxArmed];
    int n = 0;

    THREADENTRY32 te;
    te.dwSize = sizeof te;
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID != GetCurrentProcessId()) continue;
            if (te.th32ThreadID == self) continue;
            if (!full && IsArmed(te.th32ThreadID)) continue;
            if (n == static_cast<int>(kMaxArmed)) break;
            HANDLE h = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT |
                                      THREAD_SUSPEND_RESUME,
                                  FALSE, te.th32ThreadID);
            if (!h) {
                UnmarkArmed(te.th32ThreadID);  // thread is gone: forget it
                continue;
            }
            tids[n] = te.th32ThreadID;
            handles[n] = h;
            ++n;
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);

    for (int i = 0; i < n; ++i) {
        if (SuspendThread(handles[i]) != static_cast<DWORD>(-1)) {
            ArmHandle(handles[i], want);
            ResumeThread(handles[i]);
        }
        MarkArmed(tids[i]);
        CloseHandle(handles[i]);
    }

    ArmSelf(want);  // this (sweeper) thread never appears in the loop above
}

// ------------------------------------------------------------------- VEH ----

LONG WINAPI OnException(EXCEPTION_POINTERS* ep) {
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const DWORD64 dr6 = ep->ContextRecord->Dr6;
    if ((dr6 & 0xF) == 0) return EXCEPTION_CONTINUE_SEARCH;  // not a DR0-DR3 hit

    const DWORD64 addr = reinterpret_cast<DWORD64>(
        ep->ExceptionRecord->ExceptionAddress);

    // Apply() writes all four Dr registers, so this module owns every slot:
    // a bit that does not lead to our current target is a leftover from a
    // re-hooked or removed target and has to be silenced before anything
    // else, or the very same instruction faults again forever.
    int slot = -1;
    for (int i = 0; i < kSlots; ++i) {
        if (!(dr6 & (DWORD64{1} << i)) || slot != -1) continue;
        void* t = g_target[i];
        if (t && reinterpret_cast<DWORD64>(t) == addr) slot = i;
    }
    if (slot < 0) {
        DWORD64 keep = dr6;
        for (int i = 0; i < kSlots; ++i) {
            if (!(dr6 & (DWORD64{1} << i))) continue;
            keep &= ~(DWORD64{1} << i);
            ep->ContextRecord->Dr7 &= ~(DWORD64{3} << (2 * i));
        }
        ep->ContextRecord->Dr6 = keep;
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    ep->ContextRecord->Dr6 = dr6 & ~(DWORD64{1} << slot);
    ep->ContextRecord->Dr7 &= ~(DWORD64{3} << (2 * slot));

    const unsigned bit = 1u << slot;
    const unsigned packed = TlsRead();
    if (packed & bit) {
        // This thread is already inside *this* detour, so the call that trapped
        // is the detour calling its own original. Run it as plain code - that
        // is exactly what a trampoline would do. Other slots keep trapping, so
        // a hook nested inside this one still fires.
        InterlockedIncrement(&g_pass);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    void* detour = g_detour[slot];
    if (!detour) return EXCEPTION_CONTINUE_EXECUTION;

    InterlockedIncrement(&g_hits);
    // The last-slot nibble is replaced, not OR-ed: a value left by an earlier
    // detour on this thread would otherwise merge with the new one (0x100 | 0x200
    // decodes as slot 3, which matches no one) and the Scope below would find a
    // mask bit it cannot attribute - no re-arm, and the thread goes dead.
    TlsWrite((packed & kMaskBits & ~bit) | bit | ((slot + 1) << kLastShift));
    ep->ContextRecord->Rip = reinterpret_cast<DWORD64>(detour);
    return EXCEPTION_CONTINUE_EXECUTION;
}

// --------------------------------------------------------------- sweeper ----

DWORD WINAPI SweeperThread(LPVOID) {
    ULONGLONG lastFull = GetTickCount64();
    while (!g_stop) {
        if (g_live) {
            const ULONGLONG now = GetTickCount64();
            const bool full = (now - lastFull) >= 2000 ||
                              InterlockedExchange(&g_armOverflow, 0) != 0;
            if (full) lastFull = now;
            Sweep(full);
        }
        Sleep(150);
    }
    return 0;
}

}  // namespace

// ----------------------------------------------------------------- public ---

bool Install() {
    if (InterlockedCompareExchange(&g_installed, 1, 0) == 0) {
        g_tls = TlsAlloc();
        if (g_tls == TLS_OUT_OF_INDEXES) {
            g_installed = 0;
            return false;
        }
        InitializeCriticalSectionAndSpinCount(&g_armedLock, 0x1000);
        g_lockReady = true;
        g_veh = AddVectoredExceptionHandler(1, &OnException);
        if (!g_veh) {
            TlsFree(g_tls);
            g_tls = TLS_OUT_OF_INDEXES;
            g_installed = 0;
            return false;
        }
        g_sweeper = CreateThread(nullptr, 0, &SweeperThread, nullptr, 0, nullptr);
        if (!g_sweeper) {
            RemoveVectoredExceptionHandler(g_veh);
            g_veh = nullptr;
            TlsFree(g_tls);
            g_tls = TLS_OUT_OF_INDEXES;
            g_installed = 0;
            return false;
        }
        InterlockedExchange(&g_ready, 1);
        return true;
    }
    // Somebody else is mid-install: wait for them instead of returning true
    // for a half-built engine.
    for (int i = 0; i < 2000 && !g_ready; ++i) Sleep(1);
    return g_ready != 0;
}

void Uninstall() {
    if (!g_installed) return;
    InterlockedExchange(&g_stop, 1);
    if (g_sweeper) {
        WaitForSingleObject(g_sweeper, 3000);
        CloseHandle(g_sweeper);
        g_sweeper = nullptr;
    }
    for (int i = 0; i < kSlots; ++i) {
        InterlockedExchangePointer(&g_target[i], nullptr);
        InterlockedExchangePointer(&g_detour[i], nullptr);
    }
    InterlockedExchange(&g_live, 0);
    Sweep(true);  // disarm with an empty table: every thread loses the DRs
    if (g_veh) {
        RemoveVectoredExceptionHandler(g_veh);
        g_veh = nullptr;
    }
    if (g_lockReady) {
        DeleteCriticalSection(&g_armedLock);
        g_lockReady = false;
    }
    if (g_tls != TLS_OUT_OF_INDEXES) {
        TlsFree(g_tls);
        g_tls = TLS_OUT_OF_INDEXES;
    }
    InterlockedExchange(&g_ready, 0);
    InterlockedExchange(&g_installed, 0);
    InterlockedExchange(&g_stop, 0);
}

bool Active() { return g_installed != 0; }

int Count() {
    int n = 0;
    for (int i = 0; i < kSlots; ++i)
        if (g_target[i]) ++n;
    return n;
}

bool Add(void* target, void* detour) {
    if (!target || !detour || !Install()) return false;

    for (int i = 0; i < kSlots; ++i)
        if (g_target[i] == target) return true;

    for (int i = 0; i < kSlots; ++i) {
        if (g_target[i]) continue;
        InterlockedExchangePointer(&g_detour[i], detour);
        InterlockedIncrement(&g_live);
        InterlockedExchangePointer(&g_target[i], target);  // publish last
        Sweep(true);  // arm everything already running
        return true;
    }
    return false;
}

void Remove(void* target) {
    if (!g_installed || !target) return;
    for (int i = 0; i < kSlots; ++i) {
        if (g_target[i] != target) continue;
        InterlockedExchangePointer(&g_target[i], nullptr);  // disarm first
        InterlockedDecrement(&g_live);
        InterlockedExchangePointer(&g_detour[i], nullptr);
        Sweep(true);  // take the breakpoint off every thread
        return;
    }
}

bool ThreadArmed() {
    if (!g_installed || g_live == 0) return false;
    Drs want;
    Desired(&want);
    CONTEXT c;
    ZeroMemory(&c, sizeof c);
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(GetCurrentThread(), &c)) return false;
    for (int i = 0; i < kSlots; ++i)
        if (GetDr(&c, i) != want.dr[i]) return false;
    return (c.Dr7 & kOwnDr7) == want.dr7;
}

long long Hits() { return InterlockedCompareExchange(&g_hits, 0, 0); }
long long PassThroughs() { return InterlockedCompareExchange(&g_pass, 0, 0); }
long long Rearms() { return InterlockedCompareExchange(&g_rearms, 0, 0); }
long long RearmWantedNothing() { return InterlockedCompareExchange(&g_rearmZero, 0, 0); }
long long RearmFailures() { return InterlockedCompareExchange(&g_rearmErr, 0, 0); }
long long RearmBadReadback() { return InterlockedCompareExchange(&g_rearmBad, 0, 0); }

Scope::Scope() noexcept : m_slot(0) {
    if (!g_installed) return;
    const unsigned packed = TlsRead();
    const unsigned last = (packed >> kLastShift) & 0xF;
    // Only trust it when the handler really marked this slot as running here -
    // that rules out a stale value left by an earlier detour on this thread.
    if (last && (packed & (1u << (last - 1)))) m_slot = last;
}

Scope::~Scope() noexcept {
    if (!m_slot) return;
    const unsigned bit = 1u << (m_slot - 1);
    // Clear both the mask bit and the last-slot nibble: a nibble left behind
    // here is what the handler has to overwrite on the next hit.
    TlsWrite((TlsRead() & ~bit) & ~(0xFu << kLastShift));
    Drs want;
    Desired(&want);
    ArmSelf(want);  // next call on this thread has to trap again
}

}  // namespace drhook
