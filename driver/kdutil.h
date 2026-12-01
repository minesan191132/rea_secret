// kdutil.h - kernel-mode utility layer (BYOVD).
//
// Loads a vulnerable signed driver to obtain physical memory R/W, translates
// virtual addresses via page-table walks, and exposes primitives the injector
// uses to neutralise Hyperion's kernel callbacks before injection.
//
// The vulnerable driver binary is NOT included in this repository.  Place
// iqvw64e.sys (Intel Network Adapter Diagnostic Driver, SHA-256
// 0a2d57a01fdb4de520c3c41cde28ceed65eb0533fac tried at 15.4 KiB) next to
// the injector or pass its path with --driver.
//
// All routines in this header are user-mode code that talks to the driver
// through DeviceIoControl.  Nothing here runs in ring 0.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace kd {

// Bring up the BYOVD channel: load the driver as a service, open a handle.
// `driverPath` is the full path to the vulnerable .sys file.
// Returns false and fills `err` on failure (service create/start, device open).
bool Init(const std::string& driverPath, std::string& err);

// Tear down: stop the service and unload the driver.
void Shutdown();

// True after a successful Init().
bool Ready();

// --- physical memory primitives ------------------------------------------

// Map `size` bytes of physical memory at `physAddr` into this process.
// Returns nullptr on failure.  Caller must Unmap when done.
void* MapPhysical(uint64_t physAddr, uint64_t size);
void  UnmapPhysical(void* mapped, uint64_t size);

// Copy `size` bytes between a physical address and a user buffer.
bool ReadPhysical(uint64_t physAddr, void* buf, uint64_t size);
bool WritePhysical(uint64_t physAddr, const void* buf, uint64_t size);

// --- virtual address translation -----------------------------------------

// Translate a virtual address in a process whose DirBase (CR3) is known.
// Returns 0 on failure (page not present / large page / etc.).
uint64_t VirtToPhys(uint64_t dirBase, uint64_t va);

// Read/write virtual memory in a process given its DirBase.
bool ReadVirtual(uint64_t dirBase, uint64_t va, void* buf, uint64_t size);
bool WriteVirtual(uint64_t dirBase, uint64_t va, const void* buf, uint64_t size);

// --- ntoskrnl / EPROCESS helpers -----------------------------------------

// Base address and size of ntoskrnl.exe as reported by SystemModuleInformation.
struct ModuleInfo {
    uint64_t    base = 0;
    uint32_t    size = 0;
    std::string name;
};
bool FindKernelModule(const std::string& name, ModuleInfo& out);

// DirBase (CR3) of a process by PID.  Walks the EPROCESS list via the
// System process's DirBase (which is in the KPROCESS at offset 0x28).
uint64_t GetProcessDirBase(uint32_t pid);

// EPROCESS address of a process by PID.
uint64_t GetEPROCESS(uint32_t pid);

// --- callback neutralisation ---------------------------------------------

struct CallbackEntry {
    uint64_t    address;    // address of the callback routine
    uint64_t    blockAddr;  // address of the EX_CALLBACK_ROUTINE_BLOCK
    std::string module;     // module that owns the callback (empty if unknown)
};

// Enumerate registered callbacks of each type.  Hyperion registers its own
// under its driver module; the caller decides which to remove.
std::vector<CallbackEntry> EnumProcessCallbacks(uint64_t ntBase, uint64_t sysDirBase);
std::vector<CallbackEntry> EnumThreadCallbacks(uint64_t ntBase, uint64_t sysDirBase);
std::vector<CallbackEntry> EnumImageCallbacks(uint64_t ntBase, uint64_t sysDirBase);

// Remove ObRegisterCallbacks entries that belong to a given module range.
// Returns the number of entries removed.
int RemoveObCallbacks(uint64_t ntBase, uint64_t sysDirBase,
                      uint64_t targetModBase, uint64_t targetModSize);

// Convenience: remove ALL callbacks (process/thread/image notify + ob) that
// belong to modules whose name contains `substr` (case-insensitive).  This
// is the one the injector calls with "hyperion" / "byfron".
struct NeutraliseResult {
    int processNotify = 0;
    int threadNotify  = 0;
    int imageNotify   = 0;
    int obCallbacks   = 0;
};
NeutraliseResult NeutraliseByName(const std::string& substr);

}  // namespace kd
