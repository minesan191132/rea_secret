# ROADMAP — việc còn lại cần thực hiện

Cập nhật: 2026-12-01. Trạng thái tính theo commit `0c9ec4f` (source đã đẩy lên
`rea_secret`). Đây là checklist kỹ thuật, không phải danh sách mong muốn.

## P0 — chặn ngay trước khi dùng trên client thật

- [x] **Sửa manual map crash khi gọi `DllMain`.** — xong, có test.
  - Nguyên nhân thật (không phải TLS/CRT như suy đoán ở trên): stub init chạy
    khi **toàn bộ image còn `PAGE_READWRITE`** → `call rax` vào `.text` không
    execute → `STATUS_ACCESS_VIOLATION` ngay instruction đầu.
    `SectionProtection()` giờ được áp **trước** khi tạo thread init.
  - Kèm theo: `RtlAddFunctionTable` cho `.pdata` (không có LDR entry thì
    loader không đăng ký unwind → exception C++ đầu tiên làm chết process);
    import/stub export resolve qua **module sở hữu** địa chỉ (xử lý forwarder
    và `api-ms-win-crt-*`); đọc bảng TLS callback từ image local rồi cộng
    delta đúng 1 lần; xoá đúng chữ ký `MZ`/`PE` giữ `e_lfanew` + section table,
    header page để read-only, đọc lại để xác nhận; `--method manualmap` thất
    bại thì dừng hẳn (không rơi xuống `LoadLibrary`).
  - Xong khi: `python tests/test_manualmap.py` và
    `python tests/test_manualmap.py --dll build/executor.dll` PASS — inject
    `minimal.dll` và `executor.dll` với `--method manualmap` cho `exit=0`,
    host còn sống, `GetModuleFileName` trả về 0 trong target, không còn
    `MZ`/`PE` tại base, DLL trả lời lệnh `state` trên console của host.
  - Lưu ý còn lại: image vẫn có section `.tls` (MinGW luôn tạo); mapper
    **không** cấp TLS index cho thread mới — code dùng static TLS thật sự
    (`__thread` đọc được giá trị khác giá trị khởi tạo) sẽ chưa an toàn.

- [ ] **Có pattern thật của Roblox đang chạy.**
  - `executor/patterns.h` chỉ là fallback để trống; `docs/sigs.example.ini` là
    mẫu, không phải signature thật. Không có binary đích trong repo.
  - Tối thiểu: `luau_load`, `lua_pcall`, `task_step` (xem
    `docs/FINDING_SIGS.md`). Đủ 22 slot thì bật thêm `print`/`warn`/`getgenv`.
  - Xong khi: `state` báo `attached`, `api` không có missing bắt buộc,
    `lua print("hello", 1+1)` in ra được.

- [ ] **Smoke test trên Roblox Studio rồi acc phụ.**
  - Hiện tại mới test trên host giả danh `RobloxPlayerBeta.exe`; chưa có binary
    Roblox thật trong workspace.
  - Xong khi: `exec` chạy script, `task.wait(1)` không văng *yield across
    C-call boundary*, không crash sau 10 phút, log output đúng kênh.

## P1 — giảm diện bị quét / ban

- [x] **Bỏ console window, dùng kênh file cho lệnh và output.** — xong, có test.
  - `executor/dllmain.cpp` giờ đọc `%LOCALAPPDATA%\Zaka\z.ini` (khớp với
    `WriteBootstrap` của injector): `console=0` → **không** `AllocConsole`,
    stdout/stderr ghép vào `log` (mở sẵn kiểu share-read), lệnh lấy từ `cmd`
    và trả lời cũng vào `log`; `console=1` giữ nguyên hành vi cũ (console +
    stdin). Không có `z.ini` thì tự suy ra: đã có console/host dùng chung →
    dùng như cũ, không có gì → rơi về kênh file.
  - Chi tiết dễ sai: `freopen_s`/`fopen` trên UCRT khoá file **exclusive** →
    mọi tiến trình khác đọc `z.log` bị `ERROR_SHARING_VIOLATION`. Phải mở bằng
    `_fsopen(path, "a", _SH_DENYNO)` rồi `_dup2` vào fd 1/2. Dữ liệu trong file
    mode là fully-buffered nên phải `fflush()` sau banner và sau mỗi lệnh.
  - Xong khi: `python tests/test_file_channel.py` PASS — log ra đúng file cấu
    hình, **không** rò rỉ ra stdout của target, lệnh `state|help|sigs path|queue`
    trong `cmd` đều được trả lời trong `log`, file `cmd` được đọc hết,
    tiến trình host còn sống.

- [x] **Xoá chuỗi tĩnh nhận diện được trong module.** — xong, có test.
  - `executor/obf.h`: `OB("...")` mã hoá chuỗi **tại thời điểm biên dịch**
    (XOR theo index, key nằm trong code chứ không có bảng key trong `.rdata`);
    plaintext chỉ tồn tại trên stack/SSO lúc chạy, không ghi ngược vào trang
    của module → quét bộ nhớ cũng không ra.
  - Chi tiết khó: nếu chỉ giải mã trong một vòng lặp constexpr, `-O2` **fold
    toàn bộ** và đổ plaintext ngược lại `.rodata` (mình bắt được đúng 16 byte
    `[zaka] autoexec ` / `Zaka Executor  |` trong ảnh nhị phân). Đọc
    ciphertext qua `volatile` để bắt buộc phải load thật lúc chạy → hết fold.
  - Các chuỗi đã mã hoá: banner, tiêu đề console, prompt, mọi `Log("[zaka] ...")`,
    `@loadstring` chunk name, `\\Zaka` (thư mục config), thông báo `sigs.ini`,
    `docs/FINDING_SIGS.md`.
  - Global storage của `getgenv` giờ là tên sinh ngẫu nhiên theo lần inject
    (`_%016llx` từ pid + tick), không còn `__zaka_genv` để quét. **Lưu ý lệch
    so với chữ trong mục này**: tên API `getgenv` **giữ nguyên** — đổi nó thì
    mọi script dùng `getgenv()` hỏng; chỉ phần *dạng nội bộ* mới random.
  - Link `-s` (bỏ symbol table: hết `_ZN3env...zaka_*`) và
    `-Wl,--exclude-all-symbols`: MinGW mặc định export **toàn bộ** symbol nên
    bảng export còn chứa cả tên file `executor.dll` — giờ `.edata` không còn.
  - Xong khi: `python tests/test_strings.py` PASS — ảnh nhị phân không còn
    `zaka/Zaka/__zaka_genv/@zaka_loadstring/executor.dll/FINDING_SIGS`,
    không có export directory, và DLL vẫn tự dựng lại được banner + help lúc
    chạy (inject vào host rồi đọc stdout).

- [x] **Giấu vùng hook inline.** — xong (commit P1-3).
  - Thay MinHook bằng hook **thanh ghi gỡ lỗi (DR0–DR3) + vectored handler**
    (`executor/drhook.{h,cpp}`, engine mặc định `hook=dr` trong `z.ini`,
    `hook=minhook` giữ làm fallback khi engine này không khởi động được):
    prologue của `luau_load`/`task_step` **không bị ghi đè** — byte trong RAM
    khớp byte trên đĩa từng chữ một, không có 5-byte jump, không trampoline
    (detour gọi thẳng target vì chữ lệnh gốc còn nguyên).
  - Ba đo thực nghiệm ghi trong comment của `drhook.cpp`: breakpoint thực thi
    phải gạt bit mask trong `Dr7` nếu không sẽ bắn lại vô hạn; thread **không**
    kế thừa DR khi tạo mới → cần sweeper treo từng thread, `Get/SetThreadContext`
    (kể cả trên chính thread hiện tại) hoạt động.
  - Hai lỗi được acceptance test bắt và đã sửa: handler trước đây **OR** nibble
    "slot cuối" vào giá trị cũ (0x100|0x200 = 0x302 → đọc nhầm slot 3 → detour
    không re-arm → thread chết sau vài lần gọi), và test probe trước đây để
    GCC tối ưu biến đếm vòng sang thanh volatile vì thấy thân hàm target
    (phá huỷ bởi redirect) → mọi target giờ là `noipa`.
  - `manualmap.cpp` chỉ xoa 2 byte `MZ` (trước đó ghi 64 byte = xoá luôn
    `e_lfanew` tại 0x3C, mâu thuẫn với chính comment của nó).
  - Xong khi: `python tests/test_hook_stealth.py` PASS — map hookprobe vào host,
    hook 2 hàm rồi đối chiếu 64 byte RAM với file (khớp tuyệt đối), 420/420
    lượt gọi đi qua detour, thread sinh sau khi hook vẫn bị hook, process kết
    thúc sạch không treo; `drstandalone.cpp` chạy cùng ca trong tiến trình
    bình thường cũng PASS.

- [x] **Phủ nốt các index nội bộ của loader.** — xong (commit P1-4), theo phương
  án thứ hai của mục này: bỏ hẳn đường `LoadLibrary`.
  - `injector/main.cpp`: gỡ `createthread` / `ntcreatethread` / `hijack`,
    `UnlinkModule`, `WaitForModule`, `RemoteLoadLibraryW` và cờ `--no-hide`
    (~300 dòng). Manual map **là con đường duy nhất**: nó không tạo LDR entry
    bao giờ nên `LdrpHashTable` và AVL `LdrpModuleBaseAddressIndex` /
    `LdrpModuleNameIndex` không có gì để giữ.
  - `--method` chỉ nhận `auto`/`manualmap` (tên cũ bị từ chối kèm giải
    thích), map thất bại dừng exit 8 — không còn fallback ngầm.
  - Phương án thứ nhất (xoá index theo từng bản Windows) không làm: chúng là
    cấu trúc nội bộ không ghi tài liệu, offset theo build, lỗi sai là crash
    ntdll.

- [x] **Sửa hành vi `--method manualmap` khi map thất bại.** — xong (commit P0-1).
  - `main.cpp`: `--method manualmap` thất bại → in lỗi và **dừng** với exit 8,
    không rơi xuống `LoadLibraryW` nữa; có thêm `ModulePresent()` + đối chiếu
    MZ/PE sau khi map để báo đúng trạng thái.

- [x] **Ghi đè/Patch PE header an toàn hơn.** — xong (commit P0-1; sửa thêm P1-3).
  - Sau init: chỉ xoá chữ ký `MZ` (đầu image, **đúng 2 byte** — bản cũ ghi
    64 byte vô tình xoá luôn `e_lfanew` tại offset 0x3C) và `PE\0\0` sau
    `e_lfanew`, **giữ nguyên** `e_lfanew` + section table (các walker của
    CRT/loader đọc chúng lúc runtime), page header để `PAGE_READONLY`, rồi
    **đọc lại** để xác nhận (`Result::headerErased`, injector in ra). Unwind
    info đăng ký riêng bằng `RtlAddFunctionTable` thay vì phụ thuộc LDR entry.

## P2 — mở rộng năng lực

- [x] **Identity API scaffolding** (`setidentity`, `getidentity`, `getrawmetatable`,
      `setrawmetatable`, `setreadonly`, `getreadonly`) — xong (không cần build lại).
  - `executor/luau.h`: 7 slot mới (`lua_getmetatable`, `lua_setmetatable`,
    `lua_tointeger`, `lua_setreadonly`, `lua_getreadonly`, `rbx_setidentity`,
    `rbx_getidentity`) + 3 capability check (`MetatableReady`, `ReadonlyReady`,
    `IdentityReady`).
  - `executor/env.cpp`: 6 C-closure implementation, cài điều kiện trong
    `InstallImpl` và `InstallExtensions` (gọi sau `sigs reload` khi đã attached).
  - `executor/rbx.cpp`: 7 key mới trong `kKeys[]`, enum, `set()` tương ứng;
    `MissingCount` → 29 (22 cũ + 7 extension, không tính `task_step`).
  - `docs/sigs.example.ini`: thêm 7 key mới có hướng dẫn.
  - Xong khi: `state` báo `extensions: metatable=on readonly=on identity=on`
    sau khi điền đủ 7 key vào `sigs.ini`.
  - **Còn thiếu:** `hookfunction`, `getsenv` (cần struct layout của Luau closure
    và `Script` environment, chưa có trong repo); `setrawmetatable` trên Roblox
    Instance bị chặn bởi `__metatable` ở C level — cần struct-level write với
    offset cụ thể của build.
- [x] **UI ImGui** thay console — xong.
  - `vendor/imgui/`: Dear ImGui vendored (core + dx11/win32 backends, 14 file).
  - `executor/overlay.{h,cpp}`: tạo dummy D3D11 device để lấy vtable
    IDXGISwapChain, hook `Present` (slot 8) và `ResizeBuffers` (slot 13) qua
    MinHook (không dùng DR — dành DR cho Luau hook vì nhạy hơn với phát hiện).
    Lần `Present` đầu tiên sau hook: init ImGui từ device/swapchain thật của
    game, subclass WndProc cho input.
  - Ba tab: **Editor** (multiline input + Execute [F5] + Clear), **Console**
    (ring buffer 512 dòng, auto-scroll, nhận output từ `Log()` trong dllmain),
    **Status** (attached/waiting, API count, extensions, output mode, queue).
  - Toggle bằng INSERT; khi hiện, mouse/keyboard bị consumed — game không nhận.
  - Theme tối tuỳ chỉnh cho game overlay (alpha 0.95, bo góc, palette tím-đen).
  - Window title obfuscated qua `OB()` — test_strings vẫn pass.
  - `dllmain.cpp`: bridge functions (`QueueFromOverlay`, `IsGameAttached`,
    `PendingQueueSize`) ở file scope; `Log()` đẩy mỗi dòng vào overlay console;
    `Worker()` gọi `InitMinHook()` rồi `overlay::Init()` sau khi attach.
  - Build: `build.bat` thêm 4 step compile ImGui + link `-ld3d11 -ldxgi
    -ld3dcompiler -ldwmapi -lgdi32`; `CMakeLists.txt` thêm target `imgui` static
    lib + link libs tương ứng.
  - Xong khi: build pass, overlay lên được trên process có D3D11 swapchain,
    INSERT toggle, Editor queue script, Console hiện log.
- [x] **Lớp kernel cho Hyperion/Byfrion** — xong.
  - `driver/kdutil.{h,cpp}`: BYOVD module dùng Intel iqvw64e.sys
    (CVE-2015-2291). IOCTL `0x80862007`/`0x80862008` (MmMapIoSpace wrapper)
    cho arbitrary physical R/W. Page-table walk 4 cấp (PML4→PDPT→PD→PT)
    dịch VA→PA, hỗ trợ 2MB large page và 1GB huge page.
  - Brute-force system CR3: quét PA thấp cho tới khi VA ntoskrnl dịch ra
    chữ ký MZ — bootstrap không cần DirBase biết trước.
  - `FindExport()`: đọc export table kernel-mode qua physical R/W, tìm
    `PsInitialSystemProcess` → walk `ActiveProcessLinks` cho EPROCESS/DirBase
    theo PID.
  - Callback neutralisation: scan mã máy `PsSetCreate*NotifyRoutine` /
    `PsSetLoadImageNotifyRoutine` cho `lea reg, [rip+disp32]` → trỏ tới
    mảng `EX_CALLBACK_ROUTINE_BLOCK*` (tối đa 64 slot). Walk từng entry,
    resolve module bằng `SystemModuleInformation`, zero slot nếu module
    chứa substring target ("hyperion", "byfron").
  - `RemoveObCallbacksByName()`: walk `CallbackList` (LIST_ENTRY) trên
    `PsProcessType` / `PsThreadType` → unlink node có callback thuộc
    module target.
  - `NeutraliseByName(substr)`: one-call convenience, trả
    `NeutraliseResult` với số lượng process/thread/image/ob callback đã xoá.
  - `injector/main.cpp`: thêm `--kernel` và `--driver <path>`. Khi
    `--kernel`: load driver → `NeutraliseByName("hyperion")` +
    `NeutraliseByName("byfron")` → in kết quả → inject → `Shutdown()`.
  - Build: `build.bat` thêm step compile `kdutil.o` + link `-lntdll`;
    `CMakeLists.txt` thêm target `kdutil` static lib.
  - EPROCESS offsets hardcode W10 20H1–W11 24H2 (`UniqueProcessId` 0x440,
    `ActiveProcessLinks` 0x448, `DirectoryTableBase` 0x028). Production
    cần derive từ PDB hoặc build number.
  - Xong khi: build pass, `--kernel` load driver + neutralise callback +
    inject trên máy có HVCI tắt.
- [x] **Sửa lệch số dòng** ở fallback mode do bọc source thêm 1 dòng
      (`executor/env.cpp::Execute`). — xong (commit P2-a)
  - `executor/errline.h::UnwrapLines`: tìm location đầu tiên
    `<chunk đã render>:<số dòng>:` trong thông báo lỗi của Luau, trừ 1 (clamp
    ở 1), chạy trước khi gắn tiền tố `[compile]`/`[run]` — chỉ khi code thực
    sự bị bọc (`!SpawnReady()`), không đụng tới message không có location.
  - `dllmain.cpp::CmdExec` đổi chunkname từ tên trần sang `@đường_dẫn` để lỗi
    hiện `C:\...\a.lua:10:` thay vì `[string "C:\...\a.lua"]:10:`.
  - Xong khi: `python tests/test_lineoffset.py` PASS (assert cả render chunk
    id, hiệu dòng, và các case không được phép sửa).
- [x] **CI**: build MinGW + MSVC/CMake trên mỗi push, chạy smoke test host giả.
  — xong (commit P2-a), `.github/workflows/ci.yml`:
  - job `mingw` (chủ lực): MSYS2 UCRT64 → `build.bat`, rồi chạy đủ 5 test
    (`test_manualmap`, `test_file_channel`, `test_strings`, `test_hook_stealth`,
    `test_lineoffset`) — tức là build + smoke test host giả trên mỗi push/PR.
  - job `cmake`: cấu hình `CMakeLists.txt` bằng Ninja/MinGW và build trọn —
    giữ CMakeLists không trôi khỏi `build.bat` (đã bổ sung `drhook.cpp` và
    `-municode` cho MinGW). Đã chạy thử locally: 14/14 target xong.
  - job `msvc` (`continue-on-error: true`): MSVC + CMake theo đúng chữ mục này.
    Đánh dấu *advisory* vì chưa từng build được mã nguồn này bằng MSVC ở đây
    (máy dev không có `cl`) — chạy một lần trên Actions xong thì bỏ cờ đó.

## P3 — Launcher GUI (Tauri 2 + React)

- [x] **Launcher GUI** — `launcher/` (Tauri 2.13 + React + Vite + TypeScript).
  - **Inject tab**: process list có filter, chọn click, DLL/injector/driver path
    fields (file browser), method dropdown (auto/manualmap), kernel toggle,
    inject button disabled khi chưa chọn process, status output.
  - **Script tab**: textarea full-height, F5/Ctrl+Enter gửi script vào `z.cmd`
    (file channel), Tab → 2 spaces.
  - **AutoExec tab**: list/edit/delete `.lua` trong `%LOCALAPPDATA%\Zaka\autoexec\`,
    inline editor Ctrl+S, Open folder, alphabetical load order on attach.
  - **Settings tab**: đọc/ghi `z.ini` — console toggle, hook engine selector
    (DR/MinHook), autoexec path, log/cmd paths.
  - **Log tab**: auto-refresh 1s, tail selector (100/200/500/all), clear view.
  - Rust backend: 10 commands — `list_processes`, `inject`, `read_config`,
    `write_config`, `send_script`, `read_log`, `list_autoexec`, `read_autoexec`,
    `save_autoexec`, `delete_autoexec`, `open_autoexec_dir`.
  - `inject` command: DLL là positional argv[1], `--pid`, `--method`,
    `--kernel`, `--driver` — khớp đúng CLI của `zaka-injector.exe`.
  - Relative path resolution cho `log=z.log` / `cmd=z.cmd` trong `z.ini`.
  - Theme tối purple/black nhất quán với in-game overlay.
  - Build: `cd launcher && npm run tauri build -- --no-bundle`
    → `launcher/src-tauri/target/release/launcher.exe`

- [x] **UAC manifest cho injector** — `injector/zaka-injector.{manifest,rc}`.
  - `requireAdministrator` embedded, Windows 10/11 compatibility declaration.
  - `build.bat` thêm `windres` step trước khi link; `CMakeLists.txt` thêm `.rc`
    vào target sources (MinGW dùng windres tự động, MSVC dùng rc.exe).
  - Verified: `mt.exe` xác nhận `requestedExecutionLevel=requireAdministrator`
    trong binary sau build.

- [x] **Deploy script** — `deploy.bat` copy 3 artifact vào `dist\`:
  `launcher.exe`, `zaka-injector.exe`, `executor.dll` + `sigs.example.ini`,
  in checklist Defender exclusion + sigs.ini + run as admin.

## Ghi chú trạng thái

Đã xong và kiểm chứng: runtime `sigs.ini` (`?`/`??`, RVA, `@key+0x...`), scan
đa luồng, bind 22 API, dual-path `Execute`, queue/autoexec, inject bằng manual
map (con đường duy nhất — P1-4 gỡ 3 cách `LoadLibraryW` + PEB unlink), scrub
pathRemote trước khi free, hook bằng thanh ghi gỡ lỗi (byte không đổi),
hiệu đúng số dòng báo lỗi ở fallback mode, CI chạy đủ test, build MinGW
sạch, **ImGui overlay** (D3D11 Present hook, editor/console/status tabs, INSERT
toggle), **BYOVD kernel layer** (iqvw64e.sys, physical R/W, page-table walk,
callback neutralisation cho Hyperion/Byfron, `--kernel` flag trong injector),
**Launcher GUI** (Tauri 2 + React, 5 tab: Inject/Script/AutoExec/Settings/Log,
UAC manifest trên injector, deploy.bat).
