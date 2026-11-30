# ROADMAP — việc còn lại cần thực hiện

Cập nhật: 2026-11-30. Trạng thái tính theo commit `0c9ec4f` (source đã đẩy lên
`rea_secret`). Đây là checklist kỹ thuật, không phải danh sách mong muốn.

## P0 — chặn ngay trước khi dùng trên client thật

- [ ] **Sửa manual map crash khi gọi `DllMain`.**
  - Hiện tại: `injector/manualmap.cpp` ánh xạ PE, resolve import/reloc/TLS,
    rồi stub gọi entry point. Trên host test, thread init thoát `0xc0000005`.
    Bỏ riêng lời gọi entry thì inject thành công, host sống → lỗi nằm ở đường
    dẫn init, không phải ở bản đồ section/import.
  - Chỗ cần kiểm tra: `tls.AddressOfCallBacks` đang đọc từ image local **chưa**
    apply relocation; entry point MinGW `DllMainCRTStartup` cần CRT init đúng;
    alignment stack trong stub; gọi TLS callback trước `_CRT_INIT`.
  - Xong khi: inject `minimal.dll` và `executor.dll` với `--method manualmap`
    cho `exit=0`, host còn sống, `GetModuleFileName` trả về 0 trong target,
    không còn `MZ`/`PE` tại base, và DLL vẫn đọc được `sigs.ini` qua `z.cfg`.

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

- [ ] **Bỏ console window, dùng kênh file cho lệnh và output.**
  - Injector đã tạo `%LOCALAPPDATA%\Zaka\z.ini` (`console=0`, `log=z.log`,
    `cmd=z.cmd`) nhưng `executor/dllmain.cpp` vẫn `AllocConsole()` + `printf`.
    Config đang bị bỏ qua.
  - Xong khi: `console=0` → không `AllocConsole`, không console handle/window;
    ghi `z.log`, đọc lệnh từ `z.cmd`; `console=1` vẫn giữ hành vi cũ.

- [ ] **Xoá chuỗi tĩnh nhận diện được trong module.**
  - Còn plaintext: `[zaka]` (`executor/env.cpp`), `__zaka_genv`, banner của
    `dllmain.cpp`, tên file `executor.dll`.
  - Xong khi: đổi global `getgenv` thành tên sinh ngẫu nhiên theo lần inject,
    mã hoá chuỗi log/banner khi biên dịch, đổi tên file output theo config.

- [ ] **Giấu vùng hook inline.**
  - MinHook sửa prologue của `luau_load`/`task_step`; integrity scan so sánh
    byte với bản gốc sẽ thấy. Cần thay bằng cơ chế không sửa code thường trực
    (patch gián tiếp / hook theo build), hoặc khôi phục trước chu kỳ quét đã biết.
  - Xong khi: transacted scan lấy `luau_load`/`task_step` từ module so khớp
    với file ảnh gốc mà không phát hiện khác biệt.

- [ ] **Phủ nốt các index nội bộ của loader.**
  - `injector/main.cpp::UnlinkModule` mới chỉ tháo 3 danh sách trong LDR entry.
    `LdrpHashTable` và AVL `LdrpModuleBaseAddressIndex` /
    `LdrpModuleNameIndex` (tuỳ build Windows) vẫn giữ entry.
  - Xong khi: hoặc xoá nốt các index đó theo phiên bản Windows, hoặc dùng
    hoàn toàn manual map (khi P0-1 đã xong) và bỏ đường LoadLibrary.

- [ ] **Sửa hành vi `--method manualmap` khi map thất bại.**
  - `main.cpp` hiện in lỗi rồi rơi xuống `LoadLibraryW`, trái với ý nghĩa của
    việc chỉ định phương thức. Xong khi: explicit method thất bại → dừng,
    không âm thầm đổi kỹ thuật inject.

- [ ] **Ghi đè/Patch PE header an toàn hơn.**
  - Manual map xoá `SizeOfHeaders` byte sau init. Cần kiểm tra unwind/SEH và
    giải quyết trường hợp CRT đọc lại header lúc chạy worker thread.

## P2 — mở rộng năng lực

- [ ] **Identity API** (`setidentity`, `getrawmetatable`, `hookfunction`, `getsenv`):
      cần reverse `ScriptContext`, offset đổi theo từng version.
- [ ] **UI ImGui** thay console (thêm font, renderer, input channel riêng).
- [ ] **Lớp kernel cho Hyperion/Byfrion**: driver đã ký hoặc BYOVD, IOCTL
      contract, vô hiệu callback theo từng build; hiện repo chỉ có phần user-mode.
- [ ] **Sửa lệch số dòng** ở fallback mode do bọc source thêm 1 dòng
      (`executor/env.cpp::Execute`).
- [ ] **CI**: build MinGW + MSVC/CMake trên mỗi push, chạy smoke test host giả.

## Ghi chú trạng thái

Đã xong và kiểm chứng: runtime `sigs.ini` (`?`/`??`, RVA, `@key+0x...`), scan
đa luồng, bind 22 API, dual-path `Execute`, queue/autoexec, 3 cách inject dựa
trên `LoadLibraryW`, PEB unlink 3 list, scrub pathRemote trước khi free, build
MinGW sạch.
