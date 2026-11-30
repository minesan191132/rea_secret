-- scripts/example.lua
-- Chạy: zaka> exec C:\path\to\example.lua
-- (script chạy trong env của game nên game / workspace / Instance đều dùng được)

print("[zaka] hello from the game thread")
print("place id:", game.PlaceId, "job id:", game.JobId)

local plr = game:GetService("Players").LocalPlayer
print("player:", plr.Name)

getgenv().zaka_test = 123          -- chia sẻ giữa các script
print("genv:", getgenv().zaka_test)

-- ví dụ vòng lặp có yield thật (task.wait của game nên timing đúng)
task.spawn(function()
    for i = 1, 3 do
        print("[zaka] tick", i)
        task.wait(1)
    end
    warn("[zaka] loop done")
end)
