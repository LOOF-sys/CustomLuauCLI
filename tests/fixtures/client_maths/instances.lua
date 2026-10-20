local out = {}
local function say(s) out[#out + 1] = "INS| " .. s end
local function clean(m) return (string.gsub(tostring(m), "^.-:%d+: ", "")) end
local function probe(label, x)
	local okp, parent = pcall(function() return x.Parent end)
	say(label .. " parent=" .. tostring(okp and (parent and parent.Name or "nil") or ("ERR " .. clean(parent))) .. " name=" .. tostring(x.Name)
		.. " typeof=" .. typeof(x) .. " tostring=" .. tostring(x) .. " class=" .. x.ClassName)
	local s1, s2 = x.ChildAdded, x.ChildAdded
	local c1, c2 = s1.Connect, s1.Connect
	say(label .. " signal== " .. tostring(s1 == s2) .. " connect== " .. tostring(c1 == c2))
	local fired = 0
	local conn = x.AncestryChanged:Connect(function() fired += 1 end)
	say(label .. " connected " .. tostring(conn.Connected))
	local okd, errd = pcall(conn.Disconnect, nil)
	say(label .. " Disconnect(nil) " .. tostring(okd) .. " " .. clean(errd))
	conn:Disconnect()
	say(label .. " after " .. tostring(conn.Connected))
	local co = coroutine.create(function() return s1:Wait() end)
	local okr, errr = coroutine.resume(co)
	say(label .. " wait " .. tostring(okr) .. " " .. tostring(errr) .. " " .. coroutine.status(co))
	local okc, errc = pcall(coroutine.close, co)
	say(label .. " close " .. tostring(okc) .. " " .. tostring(errc) .. " " .. coroutine.status(co))
	say(label .. " getmetatable " .. tostring(getmetatable(x)))
	return fired
end
probe("game", game)
probe("workspace", workspace)
local f = Instance.new("Folder")
probe("f", f)
local okga, errga = pcall(f.GetAttribute, Vector3.new(-141.66223144531, 603.54724121094, 641.70104980469), 1488193010)
say("GetAttribute(Vector3) " .. tostring(okga) .. " " .. clean(errga))
local kids = f:GetChildren()
say("GetChildren #" .. #kids)
f:Destroy()
say("f destroyed parent=" .. tostring(f.Parent))
local okn, g = pcall(Instance.new, "Folder", f)
say("Instance.new(Folder, destroyed) " .. tostring(okn) .. " " .. (okn and tostring(g.Parent) or clean(g)))
if okn then
	probe("g", g)
	say("g.Parent x3 " .. tostring(g.Parent) .. " " .. tostring(g.Parent == f))
	local okw, errw = pcall(f.WaitForChild, nil)
	say("WaitForChild(nil) " .. tostring(okw) .. " " .. clean(errw))
	g.Name = "1240615383"
	local found = f:WaitForChild("1240615383", 2)
	say("WaitForChild found " .. tostring(found) .. " same=" .. tostring(found == g))
	f:Destroy()
	g:Destroy()
	say("after destroy g.Parent=" .. tostring(g.Parent) .. " f.Parent=" .. tostring(f.Parent))
	local okp, errp = pcall(function() g.Parent = f end)
	say("reparent " .. tostring(okp) .. " " .. clean(errp))
	local okp2, errp2 = pcall(function() g.Parent = nil end)
	say("reparent nil " .. tostring(okp2) .. " " .. clean(errp2))
	local okp3, errp3 = pcall(function() g.Name = "x" end)
	say("rename destroyed " .. tostring(okp3) .. " " .. clean(errp3) .. " name=" .. g.Name)
end
local hs = game:GetService("HttpService")
probe("HttpService", hs)
local rs = game:GetService("RunService")
probe("RunService", rs)
for _, m in { "IsStudio", "IsClient", "IsServer" } do
	local ok, err = xpcall(rs[m], function(e) return e end)
	say(m .. "() " .. tostring(ok) .. " " .. clean(err))
end
local okgc, errgc = pcall(f.GetChildren)
say("GetChildren() " .. tostring(okgc) .. " " .. clean(errgc))
say("typeof(Enum) " .. typeof(Enum) .. " Wedge " .. tostring(Enum.PartType:FromName("Wedge")) .. " " .. tostring(Enum.PartType:FromValue(3)))
for _, case in { { "IsA()", Enum.KeyCode.A.IsA }, { "FromName()", Enum.PartType.FromName }, { "FromValue()", Enum.PartType.FromValue } } do
	local ok, err = xpcall(case[2], function(e) return e end)
	say(case[1] .. " " .. tostring(ok) .. " " .. clean(err))
end
local okr, errr = xpcall(Random.new, function(e) return e end, {})
say("Random.new({}) " .. tostring(okr) .. " " .. clean(errr))
print(table.concat(out, string.char(10)))
