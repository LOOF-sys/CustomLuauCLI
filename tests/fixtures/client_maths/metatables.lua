local out = {}
local function say(s) out[#out + 1] = "MT| " .. s end
local be = Instance.new("BindableEvent")
local conn = be.Event:Connect(function() end)
local objs = {
	{ "Enum", Enum }, { "Enum.PartType", Enum.PartType }, { "EnumItem", Enum.PartType.Wedge },
	{ "Instance", Instance.new("Folder") }, { "game", game }, { "signal", be.Event }, { "conn", conn },
	{ "Vector3", Vector3.new(1, 2, 3) }, { "Vector2", Vector2.new(1, 2) }, { "CFrame", CFrame.new() },
	{ "UDim", UDim.new(1, 2) }, { "UDim2", UDim2.new(1, 2, 3, 4) }, { "Random", Random.new(1) },
	{ "Path2DControlPoint", Path2DControlPoint.new() }, { "Color3", Color3.new() }, { "Rect", Rect.new() },
	{ "string", "x" }, { "env", getfenv() }, { "string lib", string }, { "buffer", buffer.create(1) },
	{ "vector.create", vector.create(1, 2, 3) }, { "newproxy", newproxy(true) },
}
for _, o in objs do
	local okm, m = pcall(getmetatable, o[2])
	local t = typeof(m)
	local mdesc = okm and ((t == "table") and "table" or tostring(m)) or ("ERR " .. tostring(m))
	say(o[1] .. " typeof=" .. typeof(o[2]) .. " type=" .. type(o[2]) .. " getmetatable=" .. mdesc)
end
conn:Disconnect()
local okr, err = pcall(rawequal)
say("rawequal() " .. tostring(err))
say("rawlen string " .. tostring(select(2, pcall(rawlen, "abc"))))
say("rawlen table " .. tostring(rawlen({ 1, 2, 3 })))
say("rawequal(nil,nil) " .. tostring(rawequal(nil, nil)))
say("tonumber(0.45371761615992245) " .. tostring(tonumber(0.45371761615992245)))
say("assert(0.65) " .. tostring(assert(0.65318877834172007)))
print(table.concat(out, string.char(10)))
