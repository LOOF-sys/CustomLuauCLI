-- Guest for tests/roblox_property_signals_runtime.cmake (E1, measured in
-- Studio 2026-10-12): a write of the value a property holds fires nothing; a
-- handler that sets its own property to a new value each time is cut off after
-- 80 fires with Roblox's re-entrancy error; Infinite Yield's enableshiftlock
-- (a DevEnableMouseLock handler writing true back) ends.
local p = Instance.new("Part")
local changed, named = 0, 0
p.Changed:Connect(function() changed += 1 end)
p:GetPropertyChangedSignal("Name"):Connect(function() named += 1 end)
p.Name = "A"
p.Name = "A"
p.Name = "A"
print("same value", changed, named)
local n = 0
p:GetPropertyChangedSignal("Transparency"):Connect(function()
	n += 1
	p.Transparency = (n % 2 == 0) and 0.25 or 0.75
end)
p.Transparency = 0.5
print("re-entrant", n)
local player = game:GetService("Players").LocalPlayer
local m = 0
player:GetPropertyChangedSignal("DevEnableMouseLock"):Connect(function()
	m += 1
	player.DevEnableMouseLock = true
end)
player.DevEnableMouseLock = false
player.DevEnableMouseLock = true
print("shiftlock", m)
