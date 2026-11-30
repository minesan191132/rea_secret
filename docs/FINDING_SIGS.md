# Lấy signature cho từng version Roblox

Executor **không còn hardcode** pattern trong code. Pattern nằm trong
`sigs.ini` cạnh `executor.dll` (hoặc `%LOCALAPPDATA%\Zaka\sigs.ini`), sửa file
rồi gõ `sigs reload` trong console là xong — không cần build lại.

```
build\
├─ executor.dll
├─ sigs.ini            <- bạn điền vào đây
└─ scripts\...
```

Thứ tự nạp: `build\sigs\*.ini` (theo alphabet) → `build\sigs.ini` →
`%LOCALAPPDATA%\Zaka\sigs\*.ini` → `%LOCALAPPDATA%\Zaka\sigs.ini`.
File nạp sau **ghi đè** file nạp trước. Pattern còn trống trong `patterns.h`
(gốc code) chỉ là fallback cuối cùng.

## 0. Ba mức hoạt động

| Có gì | Chạy được gì |
|---|---|
| `luau_load` + `lua_pcall` | chạy script được, nhưng source bị bọc `task.spawn(function() ... end)` (fallback) và `print` vẫn ra log của Roblox |
| + `lua_gettop lua_settop lua_type lua_pushvalue lua_getglobal lua_getfield lua_tolstring` | đường chuẩn: `luau_load` → `task.spawn(chunk)`, script có `task.wait` đúng |
| + `lua_pushcclosurek lua_setglobal lua_createtable` | `print` / `warn` / `getgenv` được bơm vào state, output hiện trong console zaka |
| `task_step` | **bắt buộc** để queue chạy: script chỉ được thực thi trên thread game |

`state` trong console in ra chính xác cái nào đã resolve, cái nào thiếu.

## 1. Chuẩn bị

Copy `RobloxPlayerBeta.exe` của version đang chạy ra chỗ khác rồi mở bằng
IDA Free / Ghidra / x64dbg — **đừng** attach debugger vào process đang chạy
game, Hyperion sẽ thấy. Nên tắt auto-update để giữ đúng binary khi đang dò.

Pattern là chuỗi byte kiểu `48 89 5C 24 ? 57 48 83 EC ?`, `?` (hoặc `??`) là
byte động. Quy tắc:

- lấy từ đầu hàm, 8–24 byte là đủ;
- byte thay đổi theo relocation (`call`/`jmp` tương đối, displacement của
  `mov [rip+...]`) thì thay bằng `?`;
- pattern dưới 4 byte sẽ bị resolver bỏ qua vì quá dễ trúng nhầm.

Ngoài pattern byte, `sigs.ini` nhận **RVA** (`0x3A1F40`) và **số tương đối**
(`@luau_load+0x1A2C`). RVA tiện khi bạn chỉ có offset từ IDA.

## 2. `luau_load`

Chữ ký C:

```c
int luau_load(lua_State* L, const char* chunkname, const char* data, size_t size, int env);
```

Cách nhanh — tìm theo thông báo lỗi compile:

1. Strings → tìm `%s:%d: ` / `Compile error` (định dạng lỗi của Luau).
2. Xref tới chuỗi đó → rơi vào `Luau::compile` hoặc `luau_load`.
3. `luau_load` nhận `size` ở `r8`, `data` ở `rdx`, `chunkname` ở `rcx`; đầu hàm
   thường kiểm tra kiểu của `chunkname` (`lua_type(L, -1)` / đọc `ttype`), gọi
   `Luau::compile`, rồi `luaD_pcall` và push closure.
4. Lấy ~16–24 byte đầu làm pattern.

Kiểm tra: breakpoint ở hàm đó, vào game — `rcx` là `lua_State*`, `rdx` là tên
chunk (`=PlayerScripts...`, `@...`) là đúng.

## 3. `lua_pcall`

Có hai cách:

- **Pattern riêng**: `int lua_pcall(lua_State* L, int nargs, int nresults, int errfunc)`.
  Nó nằm gần `lua_call` / `lua_pcallk` và bị `task.spawn` của game gọi.
  Breakpoint ở `task.spawn` (script `task.spawn(function() end)`) rồi bước vào.
- **Delta**: nếu chỉ có `luau_load`, ghi `lua_pcall_from_load = 0x1A2C` (offset
  từ đầu `luau_load` tới `lua_pcall`, ổn định trong cùng một version).

## 4. `task_step` — TaskScheduler::step

Hàm được gọi mỗi frame: `(self, const std::string& jobName, double dt, double now)`.

1. Strings → `Heartbeat` hoặc `RenderStepped`.
2. Xref → vùng so sánh `jobName` với các tag trong `TaskScheduler::step`.
3. Hàm gọi lần lượt các job, rất nhiều `call [rax+...]`; đầu hàm kiểu
   `mov [rsp+...], rbx; push rbp; ...`.
4. Lấy ~20 byte đầu, thay displacement bằng `?`.

Sai pattern này thì game crash ngay khi bật hook — test trên acc phụ, hoặc
trên Roblox Studio trước.

## 5. Các key còn lại (tuỳ chọn)

Đây đều là hàm nhỏ, không có string để bám, nên cách chắc ăn là **đi từ chỗ
gọi**:

- Trong `luau_load` bạn đã thấy `luaD_pcall`; các hàm `lua_*` khác nằm cùng
  cụm (cùng file `lapi.cpp` của Luau), thường xếp gần nhau theo thứ tự khai
  báo.
- `lua_gettop` / `lua_settop`: 2–6 instruction, dạng đọc/ghi `L->top`.
  Tìm hàm nào được gọi ngay trước `lua_pcall` trong `task.spawn` của game.
- `lua_getglobal` / `lua_getfield` / `lua_setglobal`: gọi `lua_getfield` /
  `lua_setfield` bên trong (global là field của bảng `_G`). Xref từ
  `luau_load` hoặc từ `require`.
- `lua_pushcclosurek`: được gọi mỗi khi đăng ký một hàm builtin — breakpoint
  ở nó rồi `bt` sẽ thấy `luaL_register`-style của game.
- `lua_tolstring`: xref tới các string error `"attempt to concatenate"` /
  `"string expected"`.
- `lua_typename`: bảng tên kiểu (`"nil" "boolean" "number" ...`) nằm trong
  `.rdata`; xref từ bảng đó ra hàm trả `const char*`.

Sau khi có 5–10 byte đầu, kiểm tra chéo: `sigs reload`, rồi `state` phải báo
`api: N resolved`, và chạy thử:

```
zaka> lua print("hi", 1+1, true, nil)
```

Nếu console in `hi 2 true nil` là `print`/`lua_pushcclosurek`/`lua_tolstring`
đúng. Nếu chỉ thấy trong log Roblox thì đang ở fallback mode.

## 6. Sau khi có pattern

```ini
[RobloxPlayerBeta 0.612]
luau_load          = 48 89 5C 24 ? 57 48 83 EC ? 41 8B D8
lua_pcall          = 0x39C8E0
task_step          = 40 55 56 57 41 54 41 55 41 56 41 57 48 81 EC
lua_gettop         = 48 8B 41 ? 2B 41 ? C1 F8 04 C3
lua_settop         = ...
```

Build lại (hoặc chỉ cần copy file), inject, console sẽ in:

```
  module : RobloxPlayerBeta.exe  base 0x7FF6...
  luau_load         0x7FF6...  +0x3A1F40
  lua_pcall         0x7FF6...  +0x39C8E0
  task-step hook installed @ 0x7FF6...
  waiting for a game state ...
  [zaka] attached to game state (chunk: =PlayerScripts...)
```

Có dòng `attached` là state sống → `exec` được.

## 7. Về Hyperion

Client PC có Hyperion (Byfron) chặn inject ở tầng kernel: hook
`NtCreateThreadEx` / `NtMapViewOfSection`, quét PEB/PE header, kiểm tra page
guard. Injector trong repo có 3 cách (`createthread`, `ntcreatethread`,
`hijack`) để chạy được trên client không có Hyperion hoặc trên Studio; với
client hiện tại vẫn cần:

- driver đã ký (hoặc vulnerable driver để map) để vô hiệu callback của
  Hyperion, **hoặc**
- patch client trước khi Hyperion init (entry point / TLS callback),

rồi mới `LoadLibrary` / manual map DLL. Phần đó là project riêng (driver +
ioctl), không nằm trong repo này.
