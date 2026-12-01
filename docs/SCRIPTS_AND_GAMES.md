# Script và game được hỗ trợ

Trạng thái tính theo commit hiện tại. Đây là phạm vi thật của executor, không
phải danh sách quảng cáo.

## Nguyên tắc

Executor **không có danh sách game**. Nó inject vào tiến trình Roblox, lấy
`lua_State` đang sống của game, biên dịch chunk bằng `luau_load` rồi đưa cho
`task.spawn` chạy trên thread game (`executor/env.cpp::Execute`). Vì vậy cùng
một script chạy được ở mọi `PlaceId` nếu:

1. signature của đúng version client đã có trong `sigs.ini` (`state` báo attached);
2. module Roblox đã load và hook `luau_load` đã cài;
3. script chỉ dùng API có trong bảng dưới đây.

Script theo game (farm, autofarm, ESP...) không phải là tính năng của executor:
chúng cần tên RemoteEvent/RemoteFunction và cấu trúc DataModel của riêng place
đó, phải tự reverse hoặc lấy từ nguồn ngoài.

## API Luau / Roblox dùng được

| Nhóm | Hỗ trợ | Ghi chú |
|---|---|---|
| Cú pháp Luau | có | do chính `luau_load` của game biên dịch |
| `game`, `workspace`, `Players`, `ReplicatedStorage`, `Instance` | có | chạy trong global env của game |
| `task.spawn/wait/delay/defer` | có | chunk được bọc qua `task.spawn`, yield đúng |
| `math`, `string`, `table`, `os`, `utf8`, `bit32` | có | thư viện chuẩn của game |
| `RemoteEvent:FireServer`, `BindableEvent`, v.v. | có | tuân quyền identity hiện tại của chunk |
| `print`, `warn` | có điều kiện | bị thay bởi zaka khi `lua_pushcclosurek`/`lua_setglobal` resolve được; nếu không, output đi ra log gốc của game |
| `loadstring()` | có điều kiện | do zaka cài khi `EnvReady`; Roblox thường disable bản gốc |
| `getgenv()` | có điều kiện | cùng điều kiện `EnvReady`; bảng dùng chung giữa các script |
| `getrawmetatable(val)` | có điều kiện | cần `lua_getmetatable` + `lua_setmetatable` trong `sigs.ini`; bypass `__metatable` ở mức C nhưng **không** vượt qua Instance được |
| `setrawmetatable(obj, mt)` | có điều kiện | cùng điều kiện; Instance bị chặn ở C level |
| `setreadonly(t, bool)` / `getreadonly(t)` | có điều kiện | cần `lua_setreadonly` + `lua_getreadonly` trong `sigs.ini` |
| `setidentity(level)` / `getidentity()` | có điều kiện | cần `rbx_setidentity` + `rbx_getidentity` + `lua_tointeger` trong `sigs.ini` |
| `script`, `require`, asset | theo game | không phải executor cấp, phụ thuộc place |

## Chưa hỗ trợ

Các hàm thường thấy trong script exploit công khai **chưa tồn tại** trong env
này. Gọi chúng sẽ `attempt to call a nil value`:

- `hookfunction`, `hookmetamethod`, `getsenv`, `getfenv`,
  `getrenv`, `getgc`, `getloadedmodules`, `getnamecallmethod`,
  `checkcallstack`, `syn`, `consoleclear`.
- Bypass CoreGui, identity cao, alter game state bị khoá: cần reverse
  `ScriptContext`, ghi trong `docs/ROADMAP.md` mục P2.
- Không có UI ImGui; lệnh nhập qua console hoặc (sau khi làm P1) kênh file.

Script dùng các hàm trên sẽ **không chạy**, kể cả khi game và signature đúng.
Đây là lý do phổ biến nhất khi script "không work".

## Game / client

| Môi trường | Tình trạng |
|---|---|
| Roblox Studio | tốt nhất để dev/test hook và script |
| Client trước Hyperion | inject được bằng manual map (phương thức duy nhất của injector) |
| Client hiện tại (Hyperion/Byfron) | `OpenProcess`/`CreateRemoteThread`/`LoadLibrary` bị chặn; cần lớp kernel riêng. Xem `README.md` và ROADMAP P2 |
| Mọi place/PlaceId | không bị giới hạn bởi executor; chỉ cần script đúng remote của place đó |

Không có bypass riêng cho từng game và không có danh sách game "được hỗ trợ".

## Thêm và chạy script

```bat
:: console trong process game
zaka> exec C:\scripts\farm.lua
zaka> exec probe.lua
zaka> scripts
```

- Đặt script chạy sẵn vào `build\scripts\autoexec\*.lua` hoặc
  `%LOCALAPPDATA%\Zaka\autoexec\*.lua` (chạy theo thứ tự alphabet lúc attach).
- `scripts/example.lua`: ví dụ cơ bản, `getgenv`, `task.wait`.
- `scripts/probe.lua`: in `PlaceId`, `JobId`, player, và bảng hàm có mặt trên
  bản đang chạy. Chạy file này trước khi thử script lạ.
- `scripts/test_luarmor.lua`: test wrapper dạng
  `loadstring(game:HttpGet(url))()`, in rõ bước nào dừng (HTTP / loadstring /
  compile / loader chạy) thay vì chạy payload mù. URL mẫu là loader Luarmor
  từ ScriptBlox; file chỉ tải source và gọi trong `pcall` để quan sát lỗi.
- Lỗi biên dịch/chạy hiện ở console của process game (`env::LastError`).
  Ở fallback mode (thiếu stack API) source vẫn bị bọc thêm
  `task.spawn(function() ... end)`, nhưng dòng báo lỗi đã được hiệu về đúng
  dòng gốc của script (`executor/errline.h`).

## Tiêu chí để nói một script "được hỗ trợ"

1. `scripts/probe.lua` chạy, in `yield tick 1..3` và `probe done`.
2. Script chỉ dùng API có trong bảng "Hỗ trợ" ở trên.
3. `state` báo attached và không có missing ở các slot bắt buộc.
4. Script được thử trên acc phụ; script sai có thể crash game vì chạy trên
   thread game thật.
