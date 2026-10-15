-- Guest for tests/debugger_readonlyprop_runtime.cmake: the members the setup
-- sets with xdebug.set_readonly_property, read back.
local part = Instance.new("Part")
part.Changed:Connect(function(p)
	print("part changed", p)
end)
part:GetPropertyChangedSignal("Name"):Connect(function()
	print("name signal")
end)
PART = part
SET_HERE = true -- the setup sets them here
print("after set")
print("placeid", game.PlaceId, typeof(game.PlaceId))
print("classname", part.ClassName)
print("name", part.Name)
print("member", part.NotAMember)
part.Name = "Mine" -- the script's own write: it reads what it wrote from now on
print("name", part.Name)
print("write classname", pcall(function()
	part.ClassName = "X"
end))
print("classname", part.ClassName) -- a refused write leaves the value set
