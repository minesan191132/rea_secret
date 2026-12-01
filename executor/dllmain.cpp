// dllmain.cpp - Zaka Executor core.
//
// Flow:
//   1. attach -> AllocConsole, one worker thread does everything else
//   2. find the Roblox module, load sigs.ini, resolve the Luau API
//   3. inline-hook luau_load -> first call gives us a live lua_State*
//   4. inline-hook TaskScheduler::step -> every frame we drain the script queue
//      on the real game thread (never touch Luau from the console thread)
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <io.h>
#include <iostream>
#include <mutex>
#include <share.h>
#include <sstream>
#include <string>
#include <vector>

#include "MinHook.h"
#include "drhook.h"
#include "env.h"
#include "luau.h"
#include "obf.h"
#include "overlay.h"
#include "rbx.h"
#include "sigs.h"

// --- shared state (visible to overlay.cpp via extern declarations) --------
struct Job {
    std::string chunkname;
    std::string source;
};

static std::mutex              g_queueMutex;
static std::deque<Job>         g_queue;
static std::mutex              g_attachMutex;
static std::atomic<lua_State*> g_state{nullptr};
static std::atomic<bool>       g_envInstalled{false};
static std::atomic<bool>       g_autoRan{false};
static std::atomic<bool>       g_draining{false};
static std::atomic<bool>       g_resolved{false};

// Bridge functions for overlay.cpp.
void QueueFromOverlay(const std::string& src) {
    std::lock_guard<std::mutex> lock(g_queueMutex);
    g_queue.push_back({"=overlay", src});
}

bool IsGameAttached() { return g_state.load() != nullptr; }

int PendingQueueSize() {
    std::lock_guard<std::mutex> lock(g_queueMutex);
    return static_cast<int>(g_queue.size());
}

namespace {

bool g_hookLoad = false;
bool g_hookStep = false;
bool g_mhInit = false;
// Set when the debug-register engine was unavailable and an inline hook had
// to be used instead (reported by `state`).
bool g_inlineFallback = false;
bool g_retryRunning = false;

using LuauLoadFn = int (*)(lua_State*, const char*, const char*, size_t, int);
using StepFn     = void (*)(void*, const void*, double, double);

LuauLoadFn g_origLoad = nullptr;
StepFn     g_origStep = nullptr;

void Log(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    printf("%s\n", buf);
    fflush(stdout);
    overlay::PushLine(buf);
}

// ------------------------------------------------------------- filesystem ---

std::string DllDir() { return sigs::SelfDir(); }

std::string LocalDir() {
    char buf[MAX_PATH * 2]{};
    DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", buf, sizeof(buf));
    if (!n || n >= sizeof(buf)) return {};
    return std::string(buf) + OB("\\Zaka");
}

std::string ScriptsDir() {
    const std::string dll = DllDir();
    return dll.empty() ? std::string("scripts") : dll + "\\scripts";
}

bool ReadWholeFile(const std::string& path, std::string& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz > 0) {
        out.resize(static_cast<size_t>(sz));
        size_t got = fread(&out[0], 1, static_cast<size_t>(sz), f);
        out.resize(got);
    }
    fclose(f);
    return true;
}

std::string BaseName(const std::string& p) {
    const size_t s = p.find_last_of("\\/");
    return s == std::string::npos ? p : p.substr(s + 1);
}

// Resolves a user supplied path: as given, then relative to scripts\, then
// relative to the DLL folder.
std::string ResolvePath(const std::string& in) {
    if (in.empty()) return {};
    if (GetFileAttributesA(in.c_str()) != INVALID_FILE_ATTRIBUTES) return in;

    const std::string candidates[] = {
        ScriptsDir() + "\\" + in,
        ScriptsDir() + "\\" + BaseName(in),
        DllDir() + "\\" + in,
        DllDir() + "\\" + BaseName(in),
    };
    for (const std::string& c : candidates) {
        if (!c.empty() && GetFileAttributesA(c.c_str()) != INVALID_FILE_ATTRIBUTES) return c;
    }
    return in;
}

static void GlobInto(const std::string& dir, const std::string& pat,
                     std::vector<std::string>& out) {
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA((dir + "\\" + pat).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            out.push_back(dir + "\\" + fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

std::vector<std::string> ListLua(const std::string& dir) {
    std::vector<std::string> out;
    GlobInto(dir, "*.lua", out);
    GlobInto(dir, "*.txt", out);
    std::sort(out.begin(), out.end());
    return out;
}

// ------------------------------------------------------- I/O channel -------

std::string Trim(const std::string& s);  // defined with the command loop

// Which console the injector's config asks for (see WriteBootstrap in
// injector/main.cpp):
//
//   %LOCALAPPDATA%\Zaka\z.ini
//     console=0   no window at all: output is appended to `log`, commands are
//                 read from `cmd` (the default, and the only sane choice for
//                 a GUI target such as Roblox)
//     console=1   old behaviour: a console in the target process, typed
//                 commands on stdin
//     log=z.log   log file, relative names resolve to the Zaka directory
//     cmd=z.cmd   command file, only read when console=0
//     hook=dr     hook engine: `dr` = hardware debug registers (target bytes
//                 stay byte for byte what the file says), `minhook` = the
//                 classic inline hook, kept as the fallback
//
// Without a z.ini the DLL never *creates* a window on its own: it uses the
// console the host process already has, and when there is none it falls back
// to the file channel.
struct Channel {
    bool fileMode = false;
    std::string logPath;
    std::string cmdPath;
    std::string hookEngine = "dr";
};

Channel g_channel;

std::string ZakaValue(const std::string& raw) {
    size_t p = raw.find_first_of(";#");
    std::string v = Trim(p == std::string::npos ? raw : raw.substr(0, p));
    return v;
}

bool IsAbsolute(const std::string& p) {
    return (p.size() > 1 && p[1] == ':') || (!p.empty() && (p[0] == '\\' || p[0] == '/'));
}

std::string ResolveChannelPath(const std::string& dir, const std::string& value) {
    if (value.empty()) return {};
    if (IsAbsolute(value)) return value;
    return dir.empty() ? value : dir + "\\" + value;
}

bool HasConsole() {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) return false;
    const DWORD type = GetFileType(out);
    if (type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK) return false;
    DWORD mode = 0;
    return type == FILE_TYPE_CHAR && GetConsoleMode(out, &mode);
}

Channel LoadChannel() {
    const std::string dir = LocalDir();
    Channel ch;
    ch.logPath = dir.empty() ? std::string("z.log") : dir + "\\z.log";
    ch.cmdPath = dir.empty() ? std::string("z.cmd") : dir + "\\z.cmd";
    if (!HasConsole()) ch.fileMode = true;

    std::string text;
    const std::string ini = dir.empty() ? std::string() : dir + "\\z.ini";
    if (ini.empty() || !ReadWholeFile(ini, text)) return ch;

    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = Trim(line.substr(0, eq));
        const std::string value = ZakaValue(line.substr(eq + 1));
        if (value.empty()) continue;

        if (key == "console") {
            ch.fileMode = (value == "0" || value == "off" || value == "false");
        } else if (key == "log") {
            ch.logPath = ResolveChannelPath(dir, value);
        } else if (key == "cmd") {
            ch.cmdPath = ResolveChannelPath(dir, value);
        } else if (key == "hook") {
            ch.hookEngine =
                (value == "minhook" || value == "inline" || value == "mh")
                    ? "minhook"
                    : "dr";
        }
    }
    if (ch.fileMode && (ch.logPath.empty() || ch.cmdPath.empty())) ch.fileMode = false;
    return ch;
}

// Leaves stdout/stderr alone when the host already has a usable console in
// console mode, points them at the log file otherwise, and only allocates a
// window when neither is possible (console=1 with a windowed target).
// Opens `path` in append mode with sharing turned on (FILE_SHARE_READ|WRITE).
//
// `freopen_s` / `fopen` on UCRT take an *exclusive* lock: any other process -
// the injector, a log tail, the test harness - then gets ERROR_SHARING_VIOLATION
// on its first read and can never watch the log while the executor is running.
// _fsopen(..., _SH_DENYNO) keeps one shared handle, and the dup2 onto fd 1/2
// makes stdout and stderr both point at it, so the streams are not two
// competing handles on the file either. Returns false when the file cannot be
// opened at all, leaving stdio untouched.
bool AttachLog(const std::string& path) {
    FILE* f = _fsopen(path.c_str(), "a", _SH_DENYNO);
    if (!f) return false;
    fflush(stdout);
    fflush(stderr);
    const bool ok = _dup2(_fileno(f), 1) == 0 && _dup2(_fileno(f), 2) == 0;
    _close(_fileno(f));  // fd 1/2 keep the handle alive
    return ok;
}

void SetupOutput(const Channel& ch) {
    if (ch.fileMode) {
        if (AttachLog(ch.logPath)) return;
    }

    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    bool usable = false;
    if (out && out != INVALID_HANDLE_VALUE) {
        const DWORD type = GetFileType(out);
        DWORD mode = 0;
        usable = type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK ||
                 (type == FILE_TYPE_CHAR && GetConsoleMode(out, &mode));
    }
    if (usable) {
        if (ch.fileMode) return;  // log could not be opened; keep what we have
        SetConsoleTitleA(OB("Zaka Executor  |  type help").c_str());
        return;
    }

    AllocConsole();
    SetConsoleTitleA(OB("Zaka Executor  |  type help").c_str());
    FILE* dummy = nullptr;
    freopen_s(&dummy, "CONOUT$", "w", stdout);
    freopen_s(&dummy, "CONOUT$", "w", stderr);
    freopen_s(&dummy, "CONIN$", "r", stdin);
}

void TruncateFile(const std::string& path) {
    HANDLE h = CreateFileA(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SetFilePointer(h, 0, nullptr, FILE_BEGIN);
    SetEndOfFile(h);
    CloseHandle(h);
}

// ------------------------------------------------------------------ queue ---

void PushJob(const std::string& chunk, const std::string& src) {
    std::lock_guard<std::mutex> lock(g_queueMutex);
    g_queue.push_back({chunk, src});
}

size_t QueueSize() {
    std::lock_guard<std::mutex> lock(g_queueMutex);
    return g_queue.size();
}

void ClearQueue() {
    std::lock_guard<std::mutex> lock(g_queueMutex);
    g_queue.clear();
}

void DrainQueue(lua_State* L) {
    std::deque<Job> jobs;
    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        jobs.swap(g_queue);
    }
    for (const Job& job : jobs) {
        if (env::Execute(L, job.source, job.chunkname)) {
            Log(OB("[zaka] ran %s").c_str(), job.chunkname.c_str());
        } else {
            Log("%s", env::LastError().c_str());
        }
    }
}

// scripts\autoexec\*.lua plus %LOCALAPPDATA%\Zaka\autoexec\*.lua, once per
// attach.
void QueueAutoExec() {
    if (g_autoRan.exchange(true)) return;

    std::vector<std::string> files = ListLua(ScriptsDir() + "\\autoexec");
    for (const std::string& extra : ListLua(LocalDir() + "\\autoexec")) {
        files.push_back(extra);
    }
    if (files.empty()) return;

    for (const std::string& file : files) {
        std::string src;
        if (!ReadWholeFile(file, src)) continue;
        PushJob("@" + file, src);
        Log(OB("[zaka] autoexec queued %s").c_str(), BaseName(file).c_str());
    }
}

// ----------------------------------------------------------------- hooks ----

int HookLuauLoad(lua_State* L, const char* chunkname, const char* data,
                 size_t size, int envIndex) {
    if (L && !g_state.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(g_attachMutex);
        if (!g_state.load(std::memory_order_relaxed)) {
            const bool installed = env::Install(L);
            g_envInstalled.store(installed);
            g_state.store(L, std::memory_order_release);
            Log(OB("[zaka] attached to game state (chunk: %s)").c_str(),
                chunkname ? chunkname : "?");
            if (installed) {
                Log("%s", OB("[zaka] print / warn / getgenv installed").c_str());
                if (luau.MetatableReady())
                    Log("%s", OB("[zaka] getrawmetatable / setrawmetatable installed").c_str());
                if (luau.ReadonlyReady())
                    Log("%s", OB("[zaka] setreadonly / getreadonly installed").c_str());
                if (luau.IdentityReady())
                    Log("%s", OB("[zaka] setidentity / getidentity installed").c_str());
            } else {
                Log("%s",
                    OB("[zaka] running in fallback mode: script output stays in the "
                       "Roblox log").c_str());
            }
            QueueAutoExec();
        }
    }
    return g_origLoad(L, chunkname, data, size, envIndex);
}

void HookStep(void* scheduler, const void* tag, double dt, double now) {
    g_origStep(scheduler, tag, dt, now);
    lua_State* L = g_state.load(std::memory_order_acquire);
    if (!L) return;
    if (g_draining.exchange(true, std::memory_order_acq_rel)) return;
    if (QueueSize() != 0) DrainQueue(L);
    g_draining.store(false, std::memory_order_release);
}

// ---------------------------------------------------------------- attach ----

// ---------------------------------------------------------------- engine ----

// Which hook engine the config picked (z.ini: hook=dr|minhook).
bool UseDrHook() { return g_channel.hookEngine != "minhook"; }

bool InitMinHook() {
    if (g_mhInit) return true;
    const MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
        Log("  hook engine init failed (%d)", static_cast<int>(st));
        return false;
    }
    g_mhInit = true;
    return true;
}

// Installs one hook through whichever engine the config asks for:
//
//   hook=dr        hardware debug registers + a vectored handler: the target's
//                  bytes are never rewritten, so the mapped image keeps
//                  matching the file on disk byte for byte (the P1 "giấu vùng
//                  hook inline" item in docs/ROADMAP.md)
//   hook=minhook   the classic 5-byte jump into a trampoline
//
// `*original` ends up being the address that runs the real function: MinHook's
// trampoline, or - with debug registers - the target itself, since nothing in
// it was overwritten. If the register engine cannot start, this falls back to
// the inline hook rather than leaving the function unhooked.
bool InstallHook(void* target, void* detour, void** original) {
    if (!target || !detour || !original) return false;
    if (UseDrHook()) {
        if (drhook::Install() && drhook::Add(target, detour)) {
            *original = target;
            return true;
        }
        g_inlineFallback = true;
        Log("  [!] debug-register hooks unavailable, using inline hooks");
    }
    if (!InitMinHook()) return false;
    return MH_CreateHook(target, detour, original) == MH_OK &&
           MH_EnableHook(target) == MH_OK;
}

// Idempotent: resolves signatures (once) and installs the two hooks (once).
bool TryAttach(bool quiet) {
    std::lock_guard<std::mutex> lock(g_attachMutex);

    rbx::ModuleInfo mod;
    if (!rbx::FindModule(mod)) {
        if (!quiet) Log("  Roblox module not found in this process (yet)");
        return false;
    }

    if (!g_resolved.load()) {
        if (rbx::Resolve(mod, !quiet)) {
            g_resolved.store(true);
        } else {
            if (!quiet) {
                Log("%s", OB("  signatures for this build are incomplete "
                             "(see docs/FINDING_SIGS.md)").c_str());
                Log("%s", OB("  drop a sigs.ini next to the DLL or run: sigs reload").c_str());
            }
            return false;
        }
    }

    bool ok = g_hookLoad;
    if (!g_hookLoad && rbx::g_luauLoad) {
        if (InstallHook(reinterpret_cast<void*>(rbx::g_luauLoad),
                        reinterpret_cast<void*>(&HookLuauLoad),
                        reinterpret_cast<void**>(&g_origLoad))) {
            g_hookLoad = true;
            ok = true;
            if (!quiet) Log("  luau_load hook installed @ %p (%s)",
                            reinterpret_cast<void*>(rbx::g_luauLoad),
                            g_inlineFallback ? "inline" : "dr");
        } else if (!quiet) {
            Log("  [!] luau_load hook failed - state will never be captured");
        }
    }
    if (!g_hookStep && rbx::g_taskStep) {
        if (InstallHook(reinterpret_cast<void*>(rbx::g_taskStep),
                        reinterpret_cast<void*>(&HookStep),
                        reinterpret_cast<void**>(&g_origStep))) {
            g_hookStep = true;
            if (!quiet) Log("  task-step hook installed @ %p",
                            reinterpret_cast<void*>(rbx::g_taskStep));
        } else if (!quiet) {
            Log("  [!] task-step hook failed: queued scripts will not run");
        }
    } else if (!g_hookStep && !quiet) {
        Log("  [!] task-step signature missing: queued scripts will not run");
    }
    return ok;
}

DWORD WINAPI RetryThread(LPVOID) {
    for (;;) {
        Sleep(3000);
        if (g_state.load()) return 0;
        TryAttach(true);
    }
}

// --------------------------------------------------------------- console ----

void PrintHelp() {
    printf(
        "\n  commands:\n"
        "    exec <file.lua>    run a script file (also: just type the path)\n"
        "    lua <code>         run one line of Luau\n"
        "    state              hook / state / queue status\n"
        "    sigs               resolved signature table\n"
        "    sigs reload        re-read sigs.ini and re-scan\n"
        "    sigs path          files that were loaded\n"
        "    scripts            list scripts\\*.lua\n"
        "    autoexec           queue scripts\\autoexec\\*.lua now\n"
        "    queue / cancel     show or drop the pending queue\n"
        "    clear              clear the screen\n"
        "    help               this list\n\n");
}

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

void CmdState() {
    printf("  state      : %s\n", g_state.load() ? "attached" : "waiting for luau_load");
    printf("  output     : %s\n",
           env::CapturesOutput() ? "console (print/warn replaced)"
                                 : "game log (fallback mode)");
    printf("  hooks      : luau_load %s, task_step %s\n", g_hookLoad ? "on" : "off",
           g_hookStep ? "on" : "off");
    const char* engine = "minhook (5-byte jump, target bytes patched)";
    if (UseDrHook() && !g_inlineFallback) {
        engine = "debug registers (target bytes untouched)";
    }
    printf("  engine     : %s%s\n", engine,
           (g_hookLoad || g_hookStep) ? "" : " (no hook yet)");
    printf("  api        : %d resolved, %d missing\n", luau.ResolvedCount(),
           luau.MissingCount());
    printf("  extensions : metatable=%s  readonly=%s  identity=%s\n",
           luau.MetatableReady() ? "on" : "off",
           luau.ReadonlyReady()  ? "on" : "off",
           luau.IdentityReady()  ? "on" : "off");
    printf("  queued     : %d\n", static_cast<int>(QueueSize()));
    printf("  sigs       : %d entries", static_cast<int>(sigs::Count()));
    if (!sigs::Build().empty()) printf("  build %s", sigs::Build().c_str());
    printf("\n");
}

void CmdSigsReload() {
    std::lock_guard<std::mutex> lock(g_attachMutex);
    sigs::Clear();
    std::string report;
    sigs::LoadAuto(&report);
    if (!report.empty()) printf("%s\n", report.c_str());

    rbx::ModuleInfo mod;
    if (!rbx::FindModule(mod)) {
        printf("  cannot rescan: Roblox module not found\n");
        return;
    }
    g_resolved.store(rbx::Resolve(mod, true));
    if (g_hookLoad && !g_hookStep && rbx::g_taskStep) {
        // A task_step pattern may have appeared with the new file.
        if (InstallHook(reinterpret_cast<void*>(rbx::g_taskStep),
                        reinterpret_cast<void*>(&HookStep),
                        reinterpret_cast<void**>(&g_origStep))) {
            g_hookStep = true;
            printf("  task-step hook installed\n");
        }
    }
    if (g_state.load()) {
        if (!env::CapturesOutput()) {
            if (env::Install(g_state.load())) printf("  print / warn / getgenv installed\n");
        } else {
            // Already attached: try to pick up any newly resolved extension slots.
            env::InstallExtensions(g_state.load());
        }
    }
}

void CmdExec(const std::string& rawPath) {
    const std::string path = ResolvePath(rawPath);
    std::string src;
    if (!ReadWholeFile(path, src)) {
        printf("  cannot open %s\n", rawPath.c_str());
        return;
    }
    PushJob("@" + path, src);  // "@" = file chunk: errors name the path, not [string "..."]
    printf("  queued %s (%d bytes)\n", path.c_str(), static_cast<int>(src.size()));
    if (!g_state.load()) printf("  waiting for a game state before it can run\n");
}

// Runs one command. Both channels (typed console / command file) go through
// here, so the two paths can never drift apart.
void ExecLine(std::string line) {
    line = Trim(line);
    if (line.empty()) return;

    if (line == "help" || line == "?") {
        PrintHelp();
    } else if (line == "clear") {
        if (g_channel.fileMode) {
            printf("  clear only makes sense on a console\n");
        } else {
            system("cls");
        }
    } else if (line == "state" || line == "status") {
        CmdState();
    } else if (line == "sigs") {
        printf("%s", rbx::SignatureReport().c_str());
    } else if (line == "sigs reload") {
        CmdSigsReload();
    } else if (line == "sigs path") {
        if (sigs::Sources().empty()) {
            printf("  no sigs file loaded (compiled-in defaults only)\n");
        }
        for (const std::string& s : sigs::Sources()) printf("  %s\n", s.c_str());
    } else if (line == "scripts") {
        const std::string dir = ScriptsDir();
        const std::vector<std::string> files = ListLua(dir);
        printf("  %s  (%d file%s)\n", dir.c_str(), static_cast<int>(files.size()),
               files.size() == 1 ? "" : "s");
        for (const std::string& f : files) printf("    %s\n", BaseName(f).c_str());
    } else if (line == "autoexec") {
        g_autoRan.store(false);
        QueueAutoExec();
        printf("  autoexec queued (%d)\n", static_cast<int>(QueueSize()));
    } else if (line == "queue") {
        printf("  %d pending\n", static_cast<int>(QueueSize()));
    } else if (line == "cancel") {
        ClearQueue();
        printf("  queue cleared\n");
    } else if (line.rfind("exec ", 0) == 0) {
        CmdExec(Trim(line.substr(5)));
    } else if (line.rfind("lua ", 0) == 0) {
        PushJob("=console", line.substr(4));
        printf("  queued\n");
    } else if (GetFileAttributesA(line.c_str()) != INVALID_FILE_ATTRIBUTES) {
        CmdExec(line);
    } else {
        printf("  unknown command, try 'help'\n");
    }
    fflush(stdout);
}

void ConsoleLoop() {
    std::string line;
    for (;;) {
        printf("%s", OB("zaka> ").c_str());
        fflush(stdout);
        if (!std::getline(std::cin, line)) break;
        ExecLine(line);
    }
}

// console=0: no window, no stdin. Commands arrive in `cmd` (one per line) and
// every reply lands in `log`, so the injector side only needs to write a file.
void FileCommandLoop(const Channel& ch) {
    printf("  channel : file mode, commands from %s\n", ch.cmdPath.c_str());
    printf("  output  : %s\n", ch.logPath.c_str());
    fflush(stdout);

    for (;;) {
        Sleep(200);
        std::string text;
        if (!ReadWholeFile(ch.cmdPath, text) || text.empty()) continue;
        TruncateFile(ch.cmdPath);

        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) ExecLine(line);
        fflush(stdout);
    }
}

// ----------------------------------------------------------------- main ----

// ----------------------------------------------------------------- main ----

void Worker() {
    g_channel = LoadChannel();
    SetupOutput(g_channel);

    printf("%s", OB("\n"
                     "  Zaka Executor 1.2\n"
                     "  ------------------------------------------\n").c_str());
    fflush(stdout);  // file mode is fully buffered: never sit on the banner

    rbx::ModuleInfo mod;
    printf("%s", OB("  looking for the game module ...\n").c_str());
    fflush(stdout);
    for (int i = 0; i < 20 && !rbx::FindModule(mod); ++i) Sleep(500);
    fflush(stdout);

    if (mod.base) {
        printf("  module : %s  base %p  size 0x%zX\n", mod.name.c_str(),
               reinterpret_cast<void*>(mod.base), mod.size);
    }

    const bool attached = TryAttach(false);
    if (!attached && !g_retryRunning) {
        g_retryRunning = true;
        HANDLE th = CreateThread(nullptr, 0, RetryThread, nullptr, 0, nullptr);
        if (th) CloseHandle(th);
        printf("  will keep retrying every 3s until the game state is found\n");
    }

    // MH must be up before the overlay hooks Present/ResizeBuffers.
    // TryAttach may not have called InitMinHook if sigs were incomplete.
    InitMinHook();
    if (overlay::Init()) {
        Log("  ImGui overlay ready (INSERT to toggle)");
    } else {
        Log("  [!] overlay init failed: D3D11 device not available, console only");
    }

    PrintHelp();
    fflush(stdout);

    if (g_channel.fileMode) {
        FileCommandLoop(g_channel);
        return;  // unreachable: the file channel never ends
    }

    ConsoleLoop();
    // No input stream (headless test harness / injected into a process whose
    // stdin is a pipe): the hooks stay enabled and the queue keeps draining,
    // we just stop reading commands. Never unhook while the game is running.
    Log("  input closed - running headless");
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        sigs::SetSelfModule(module);
        HANDLE th = CreateThread(nullptr, 0, [](LPVOID) -> DWORD {
            Worker();
            return 0;
        }, nullptr, 0, nullptr);
        if (th) CloseHandle(th);
    }
    return TRUE;
}
