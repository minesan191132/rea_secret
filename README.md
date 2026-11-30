# Zaka Executor 1.1 — Roblox PC executor (injector + DLL)

Executor cho Roblox PC viết bằng C++17: injector console + DLL thực thi Luau,
hook `luau_load` / `TaskScheduler::step`, console riêng trong process game.
Signature không nằm trong code nữa mà đọc từ `sigs.ini` → đổi version Roblox
không phải build lại.

```
zaka-executor/
├─ injector/main.cpp        # 3 cách inject + PEB unlink
├─ executor/
│  ├─ dllmain.cpp           # console, hook, hàng đợi, autoexec
│  ├─ rbx.cpp/.h            # tìm module, quét signature song song, bind API
│  ├─ sigs.cpp/.h           # đọc sigs.ini (pattern / RVA / relative)
│  ├─ luau.h                # khai báo Luau C API + mức sẵn sàng
│  ├─ env.cpp/.h            # print / warn / getgenv + Execute()
│  └─ patterns.h            # pattern fallback biên dịch sẵn (để trống)
├─ vendor/minhook/          # MinHook (BSD-2) kèm sẵn
├─ build/                   # zaka-injector.exe + executor.dll (build sẵn)
├─ scripts/example.lua
├─ docs/FINDING_SIGS.md     # cách dò signature cho version mới
├─ docs/sigs.example.ini    # mẫu file signature
├─ CMakeLists.txt, build.bat
```

## Có gì mới ở 1.1

| Việc | Trước | Giờ |
|---|---|---|
| Cập nhật theo version | sửa `patterns.h`, build lại | sửa `sigs.ini`, gõ `sigs reload` |
| Chỉ resolve 2 hàm | `env::Install` gọi con trỏ NULL → crash | resolve 22 entry point, thiếu cái nào báo cái đó |
| Không có state API | không chạy được gì | chế độ fallback: chỉ cần `luau_load` + `lua_pcall` |
| Quét signature | quét tuần tự từng byte | `memchr` + chia luồng, module 300MB vẫn < 1s |
| Inject | chỉ `CreateRemoteThread` | manual map (mặc định), rồi `NtCreateThreadEx`, thread hijack |
| Console | 3 lệnh | `sigs`, `sigs reload`, `scripts`, `autoexec`, `queue`, `cancel`, `state`… |
| Autoexec | không có | `scripts\autoexec\*.lua` + `%LOCALAPPDATA%\Zaka\autoexec\*.lua` |

## Kiến trúc — vì sao làm như vậy

| Bước | Việc gì | Lý do |
|---|---|---|
| 1 | manual map → `CreateRemoteThread` → `NtCreateThreadEx` → hijack | manual map không tạo LDR entry, không bắn load-image callback; các cách sau là dự phòng |
| 2 | PEB unlink (LoadLibrary) / xoá PE header (manual map) | module không hiện trong danh sách module, không bị nhận diện bởi quét MZ/PE |
| 3 | hook `luau_load` | nơi **duy nhất** lấy được `lua_State*` còn sống, không cần `getglobalstate` |
| 4 | hook `TaskScheduler::step` | Luau **không** thread-safe: script chỉ được chạy trên thread game |
| 5 | `luau_load` → `task.spawn(chunk)` | scheduler của game quản lý thread ⇒ `task.wait/delay/spawn` chạy đúng |

Điểm 5 là chỗ executor tự viết hay sai: `lua_pcall` trực tiếp rồi script gọi
`task.wait(1)` sẽ văng *"attempt to yield across C-call boundary"*. Đưa chunk
qua `task.spawn` là hết.

## Build

### MinGW (bản trong `build/` build bằng cách này)

```bat
build.bat
```

hoặc tay:

```bat
gcc -O2 -c vendor\minhook\src\buffer.c     -o obj\buffer.o
gcc -O2 -c vendor\minhook\src\hook.c       -o obj\hook.o
gcc -O2 -c vendor\minhook\src\trampoline.c -o obj\trampoline.o
gcc -O2 -c vendor\minhook\src\hde\hde64.c  -o obj\hde64.o

g++ -O2 -shared -static -static-libgcc -static-libstdc++ ^
    -Ivendor\minhook\include -Iexecutor ^
    executor\dllmain.cpp executor\env.cpp executor\rbx.cpp executor\sigs.cpp ^
    obj\*.o -o build\executor.dll -lpsapi

g++ -O2 -municode -static -o build\zaka-injector.exe injector\main.cpp injector\manualmap.cpp
```

### CMake

```bat
cmake -B out -A x64
cmake --build out --config Release
```

### Visual Studio

Mở thư mục bằng "Open Folder", hoặc tạo project DLL + Console và thêm các file
trong `injector/`, `executor/`, `vendor/minhook/src/*.c`. Nhớ **x64** và Runtime
Library = `/MT` (static) để DLL chạy trong process game không cần VC redist.

## Signature — `sigs.ini`

Đặt `sigs.ini` cạnh `executor.dll` (hoặc `%LOCALAPPDATA%\Zaka\sigs.ini`):

```ini
[RobloxPlayerBeta 0.612]
luau_load          = 48 89 5C 24 ? 57 48 83 EC ? 41 8B D8
lua_pcall          = 0x39C8E0          ; RVA từ base module
task_step          = 40 55 56 57 41 54 41 55 41 56 41 57
lua_gettop         = 48 8B 41 ? 2B 41 ? C1 F8 04 C3
lua_settop         = ...
lua_type           = ...
lua_pushvalue      = ...
lua_getglobal      = ...
lua_getfield       = ...
lua_tolstring      = ...
lua_pushcclosurek  = ...
lua_setglobal      = ...
lua_createtable    = ...
```

- `?` / `??` = byte động, `0x...` = RVA, `@luau_load+0x1A2C` = tương đối.
- Chỉ **2 key bắt buộc**: `luau_load` + `lua_pcall`.
- Thêm `task_step` thì queue mới chạy.
- Thêm nhóm `lua_get*/lua_pushvalue/lua_settop/lua_gettop/lua_type/lua_tolstring`
  → chạy qua `task.spawn` (đúng ngữ nghĩa yield).
- Thêm `lua_pushcclosurek/lua_setglobal/lua_createtable` → `print`/`warn`/`getgenv`
  được bơm vào state, output ra console zaka.

Sau khi sửa file: `zaka> sigs reload`. Không cần restart game.

Cách dò từng pattern: `docs/FINDING_SIGS.md`.

## Dùng

```bat
:: chạy Roblox trước, vào một game bất kỳ
zaka-injector.exe build\executor.dll
zaka-injector.exe build\executor.dll --pid 1234 --method manualmap
zaka-injector.exe build\executor.dll --pid 1234 --method hijack
zaka-injector.exe build\executor.dll --list
```

Console trong process game:

```
zaka> exec C:\scripts\farm.lua
zaka> lua print("hello", 1+1)
zaka> state
zaka> sigs
zaka> sigs reload
zaka> scripts
zaka> autoexec
zaka> cancel
```

`state` in ra: đã attach chưa, output đi đâu (console hay log game), hook nào
bật, bao nhiêu API đã resolve, queue còn bao nhiêu.

`exec` nhận đường dẫn tuyệt đối, hoặc tương đối so với `build\scripts\`, hoặc
chỉ tên file.

## Autoexec

Đặt script vào `build\scripts\autoexec\` (chạy theo alphabet ngay khi attach)
hoặc `%LOCALAPPDATA%\Zaka\autoexec\`. Gõ `autoexec` để chạy lại bằng tay.

## Injector

```
zaka-injector.exe <dll> [target.exe] [--pid N] [--method auto|manualmap|createthread|ntcreatethread|hijack]
                          [--timeout S] [--delay MS] [--no-hide] [--list]
```

`auto` thử `manualmap` trước (ánh xạ PE tay, resolve import/reloc/TLS, gọi
`DllMain`, rồi xoá header — không có LDR entry, không bắn load-image notify),
rồi mới tới `createthread` → `ntcreatethread` → `hijack`. Injector viết đường
dẫn DLL đã mã hoá vào `%LOCALAPPDATA%\Zaka\z.cfg` để DLL vẫn tìm được `sigs.ini`
khi không có LDR entry, và tạo `%LOCALAPPDATA%\Zaka\z.ini` nếu chưa có.

`--no-hide` giữ lại PEB list khi dùng các phương thức `LoadLibrary`.

`hijack` chọn thread đang chạy code người dùng (RIP nằm ngoài `ntdll` /
`win32u` / `kernel32` / `kernelbase`) rồi chạy một stub nhỏ gọi `LoadLibraryW`
và khôi phục thread bằng `NtContinue`. Nếu mọi thread đều đang nằm trong syscall
chờ, hãy dùng `--method ntcreatethread`.

## Hyperion (Byfron)

Client PC hiện tại bật Hyperion: `OpenProcess` / `CreateRemoteThread` vào
`RobloxPlayerBeta.exe` bị chặn, `LoadLibrary` bị chặn, Hyperion còn quét
integrity của module. Các cách inject ở trên đủ cho client **chưa có Hyperion**
(bản cũ, hoặc Roblox Studio để dev/test hook), nhưng với client hiện tại vẫn
cần một lớp trước:

- driver đã ký (hoặc vulnerable driver để map) vô hiệu callback của Hyperion,
  **hoặc**
- patch client trước khi Hyperion init (entry point / TLS callback).

Đó là project riêng (driver + ioctl + channel nói chuyện với DLL), không nằm
trong repo này.

## Giới hạn

Checklist việc còn lại (kèm tiêu chí xong việc): `docs/ROADMAP.md`.
Phạm vi script và game chạy được: `docs/SCRIPTS_AND_GAMES.md`.

- Không set identity (`setidentity`/`getrawmetatable`/`hookfunction`/`getsenv`):
  cần offset `ScriptContext`, khác mỗi version.
- Script chạy dưới quyền thread game — sai script thì crash game, test acc phụ.
- Chưa có UI ImGui (đang là console).
- `print` bị thay bằng bản của zaka; muốn giữ log gốc của game thì để trống
  `lua_pushcclosurek` trong `sigs.ini` (chạy fallback mode).
- `loadstring` do zaka cài khi `EnvReady`; loader bên ngoài (ScriptBlox,
  Luarmor...) vẫn cần identity/hook API nên thường dừng ở bước sau đó.
  Dùng `scripts/test_luarmor.lua` để thấy bước dừng cụ thể.
- Ở fallback mode, số dòng báo lỗi lệch 1 (source bị bọc thêm 1 dòng).

## Ghi chú

- Đừng inject vào máy người khác khi chưa được phép.
- `vendor/minhook` là BSD-2-Clause, giữ nguyên copyright khi phát hành lại.
