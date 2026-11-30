// drhook.h - inline hooks that leave the target's bytes untouched.
//
// An inline hook rewrites the first instructions of the target with a jump, so
// the bytes in memory stop matching the bytes in the file on disk - the
// cheapest scan there is for "is this process hooked". Debug registers give
// the same redirect without writing anything: the CPU traps on instruction
// execution of DR0-DR3 and a vectored handler moves RIP onto the detour.
//
// Contract for a detour written against this module:
//
//   int MyDetour(args...) {
//       drhook::Scope scope;              // FIRST statement, no exceptions
//       ... do the work ...
//       return Original(args...);         // call the *target* address itself
//   }
//
// There is no trampoline: the original bytes are still there, so the detour
// just calls the function it replaced. That call does not re-enter the hook -
// the slot is switched off on the calling thread while the detour runs.
//
// One requirement on the *target*, not on the detour: its callers must not
// have been compiled assuming what the body does to registers. GCC/MSVC keep
// a caller's loop counter in a volatile register across `call Target` when
// they can see the body never touches it, and a redirect runs the detour
// instead, which clobbers volatiles per the ABI. When caller and target share
// a translation unit, mark the target `__attribute__((noipa))`; cross-module
// targets (the real use: functions inside Roblox) already satisfy this.
#pragma once

namespace drhook {

// Brings up the handler and the thread sweeper. Idempotent, cheap to call
// before every Add(). Returns false when the mechanism is unavailable, in
// which case the caller should fall back to an inline-hook library.
bool Install();

// Disarms every thread, drops the handler. Only for orderly shutdown - never
// unhook a live target.
void Uninstall();

bool Active();

// How many of the four debug slots are in use.
int Count();

// Hooks `target` by redirecting execution to `detour` and arms every thread of
// the process. Returns false when the engine is not running or all four slots
// are taken. Hooking the same target twice is a no-op that succeeds.
bool Add(void* target, void* detour);

void Remove(void* target);

// Diagnostic: true when the calling thread currently carries our debug
// registers. New threads never inherit them, so they start out false and turn
// true once the sweeper has seen them.
bool ThreadArmed();

// How many execute-breakpoint hits the handler redirected to a detour, and how
// many it let through as plain code because the calling thread was already
// inside that same detour. Both are 0 while nothing is hooked.
long long Hits();
long long PassThroughs();

// Re-arm diagnostics: how often a detour re-armed its own thread, how many of
// those wanted no breakpoints at all (an impossible state while a hook is
// live), and how many Get/SetThreadContext calls failed.
long long Rearms();
long long RearmWantedNothing();
long long RearmFailures();

// Failure-mode counters:
//   RearmBadReadback()  SetThreadContext returned success but a Get right
//                       after it showed something else - the write did not stick
//   CtxZero()           an exception context arrived with Dr0 already zero
//   ScopeNoSlot()       a detour's Scope found no slot the handler had marked
long long RearmBadReadback();

// Per-detour guard. Reads which slot the handler entered through and, on
// destruction, clears that thread's in-detour mask and re-arms its registers.
class Scope {
  public:
    Scope() noexcept;
    ~Scope() noexcept;
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

  private:
    unsigned m_slot;  // slot + 1 entered through, 0 when not entered by us
};

}  // namespace drhook
