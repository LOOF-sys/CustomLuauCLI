local out = {}
local function say(s) out[#out + 1] = "NM| " .. s end
local function desc(label, f)
	local ok, s, l, n, a, v = pcall(debug.info, f, "slna")
	say(label .. " = " .. tostring(s) .. "," .. tostring(l) .. "," .. tostring(n) .. "," .. tostring(a) .. "," .. tostring(v))
end
local f = Instance.new("Folder")
local be = Instance.new("BindableEvent")
local conn = be.Event:Connect(function() end)
local r = Random.new(1)
local rs = game:GetService("RunService")
for _, e in {
	{ "WaitForChild", f.WaitForChild }, { "IsA", f.IsA }, { "GetChildren", f.GetChildren }, { "GetAttribute", f.GetAttribute },
	{ "Destroy", f.Destroy }, { "GetService", game.GetService }, { "Connect", be.Event.Connect }, { "Wait", be.Event.Wait },
	{ "Once", be.Event.Once }, { "Disconnect", conn.Disconnect }, { "IsStudio", rs.IsStudio }, { "IsClient", rs.IsClient },
	{ "IsServer", rs.IsServer }, { "Enum.IsA", Enum.KeyCode.A.IsA }, { "FromName", Enum.PartType.FromName },
	{ "FromValue", Enum.PartType.FromValue }, { "GetEnumItems", Enum.PartType.GetEnumItems }, { "FromAxis", Vector3.FromAxis },
	{ "FromNormalId", Vector3.FromNormalId }, { "Random.new", Random.new }, { "Clone", r.Clone }, { "Shuffle", r.Shuffle },
	{ "NextNumber", r.NextNumber }, { "NextInteger", r.NextInteger }, { "NextUnitVector", r.NextUnitVector },
	{ "Instance.new", Instance.new }, { "CFrame.new", CFrame.new }, { "Vector3.new", Vector3.new }, { "UDim2.new", UDim2.new },
	{ "Path2DControlPoint.new", Path2DControlPoint.new }, { "task.wait", task.wait }, { "task.spawn", task.spawn },
	{ "task.defer", task.defer }, { "task.delay", task.delay }, { "task.cancel", task.cancel }, { "debug.info", debug.info },
	{ "debug.traceback", debug.traceback }, { "loadstring", loadstring }, { "typeof", typeof }, { "unpack", unpack },
	{ "table.unpack", table.unpack }, { "string.unpack", string.unpack }, { "coroutine.wrap", coroutine.wrap },
	{ "SetControlPoints", Instance.new("Path2D").SetControlPoints }, { "GetLength", Instance.new("Path2D").GetLength },
	{ "Lerp", CFrame.new().Lerp }, { "V3Lerp", Vector3.zero.Lerp }, { "Angle", Vector3.zero.Angle }, { "V2Angle", Vector2.zero.Angle },
	{ "Inverse", CFrame.new().Inverse }, { "UDim2Lerp", UDim2.new().Lerp },
} do
	desc(e[1], e[2])
end
conn:Disconnect()
print(table.concat(out, string.char(10)))
