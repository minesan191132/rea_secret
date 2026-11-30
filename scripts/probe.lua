-- scripts/probe.lua
-- Chạy: zaka> exec C:\path\to\probe.lua
-- In ra những gì executor này thực sự có trên bản client đang chạy.

print("=== zaka probe ===")
print("place:", game.PlaceId, "job:", game.JobId)
print("game:", game.GameId)

local plr = game:GetService("Players").LocalPlayer
print("local player:", plr and plr.Name or "nil")

local names = {
    "getgenv", "getidentity", "setidentity", "getrawmetatable",
    "setrawmetatable", "setreadonly", "hookfunction", "hookmetamethod",
    "getsenv", "getfenv", "getrenv", "getgc", "getloadedmodules",
    "getnamecallmethod", "checkcallstack", "syn", "consoleclear",
}
for _, name in ipairs(names) do
    print(string.format("  %-22s %s", name, type(_G[name])))
end

if type(getgenv) == "function" then
    getgenv().zaka_probe = (getgenv().zaka_probe or 0) + 1
    print("genv counter:", getgenv().zaka_probe)
end

task.spawn(function()
    for i = 1, 3 do
        print("yield tick", i)
        task.wait(0.5)
    end
    print("probe done")
end)
