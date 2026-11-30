-- scripts/test_luarmor.lua
-- Chẩn đoán wrapper ScriptBlox / Luarmor mà không chạy payload mù:
-- zaka> exec C:\path\to\test_luarmor.lua

local url = "https://api.luarmor.net/files/v4/loaders/897964ec223bd1b03b5ee7c6e04dc6d8.lua"

print("=== luarmor wrapper test ===")
print("game:HttpGet:", type(game.HttpGet))
print("loadstring:", type(loadstring))

local okGet, src = pcall(function() return game:HttpGet(url) end)
if not okGet then
    print("HTTP GET failed:", src)
    return
end
print("downloaded bytes:", type(src) == "string" and #src or type(src))

if type(loadstring) ~= "function" then
    print("stop: no loadstring in this env")
    return
end

local fn, err = loadstring(src)
if type(fn) ~= "function" then
    print("compile failed:", err)
    return
end
print("loader compiled, running it under pcall")

local okRun, runErr = pcall(fn)
print("loader result:", okRun, runErr)
print("=== done ===")
