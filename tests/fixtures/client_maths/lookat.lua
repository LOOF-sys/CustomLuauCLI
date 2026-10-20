print((function()
local out = {}
local function say(s) out[#out + 1] = "CFLOOK| " .. s end
local function cf(c)
	local t = { c:GetComponents() }
	for i, v in t do
		t[i] = string.format("%.9g", v)
	end
	return table.concat(t, " ")
end
local function try(label, f)
	local ok, r = pcall(f)
	if ok then
		say(label .. " = " .. (typeof(r) == "CFrame" and cf(r) or (typeof(r) .. " " .. tostring(r))))
	else
		say(label .. " ERR " .. tostring(r))
	end
end
local V = Vector3.new
local A = V(0.3566315770149231, 0.6824720501899719, 0.27446869015693665)
local B = V(0.3825441002845764, 0.7636357545852661, 1.1045483350753784)
-- CFrame.new(pos, lookAt)
try("new(0, (0,0,-1))", function() return CFrame.new(V(0, 0, 0), V(0, 0, -1)) end)
try("new(0, (0,0,1))", function() return CFrame.new(V(0, 0, 0), V(0, 0, 1)) end)
try("new((1,2,3), (4,6,3))", function() return CFrame.new(V(1, 2, 3), V(4, 6, 3)) end)
try("new(A, B)", function() return CFrame.new(A, B) end)
try("new(0, (0,5,0))", function() return CFrame.new(V(0, 0, 0), V(0, 5, 0)) end)
try("new(0, (0,-5,0))", function() return CFrame.new(V(0, 0, 0), V(0, -5, 0)) end)
try("new(same)", function() return CFrame.new(V(1, 1, 1), V(1, 1, 1)) end)
-- CFrame.lookAt
try("lookAt(0, (0,0,-1))", function() return CFrame.lookAt(V(0, 0, 0), V(0, 0, -1)) end)
try("lookAt((1,2,3), (4,6,3))", function() return CFrame.lookAt(V(1, 2, 3), V(4, 6, 3)) end)
try("lookAt(A, B, Y)", function() return CFrame.lookAt(A, B, V(0, 1, 0)) end)
try("lookAt(A, B)", function() return CFrame.lookAt(A, B) end)
try("lookAt(A, B, X)", function() return CFrame.lookAt(A, B, V(1, 0, 0)) end)
try("lookAt(A, B, 2Y)", function() return CFrame.lookAt(A, B, V(0, 2, 0)) end)
try("lookAt(0, (0,5,0))", function() return CFrame.lookAt(V(0, 0, 0), V(0, 5, 0)) end)
try("lookAt(0, (0,-5,0))", function() return CFrame.lookAt(V(0, 0, 0), V(0, -5, 0)) end)
try("lookAt(same)", function() return CFrame.lookAt(V(1, 1, 1), V(1, 1, 1)) end)
try("lookAt(0, (3,0,0), zero up)", function() return CFrame.lookAt(V(0, 0, 0), V(3, 0, 0), V(0, 0, 0)) end)
-- CFrame.lookAlong
try("lookAlong(0, (0,0,-1))", function() return CFrame.lookAlong(V(0, 0, 0), V(0, 0, -1)) end)
try("lookAlong(A, B-A, Y)", function() return CFrame.lookAlong(A, B - A, V(0, 1, 0)) end)
try("lookAlong(A, B)", function() return CFrame.lookAlong(A, B) end)
try("lookAlong(0, (0,2,0))", function() return CFrame.lookAlong(V(0, 0, 0), V(0, 2, 0)) end)
try("lookAlong(0, zero)", function() return CFrame.lookAlong(V(0, 0, 0), V(0, 0, 0)) end)
try("lookAlong(0, (5,0,0), X)", function() return CFrame.lookAlong(V(0, 0, 0), V(5, 0, 0), V(1, 0, 0)) end)
-- argument errors
try("lookAt()", function() return CFrame.lookAt() end)
try("lookAt(nil)", function() return CFrame.lookAt(nil) end)
try("lookAt(v)", function() return CFrame.lookAt(V(1, 2, 3)) end)
try("lookAt(v, nil)", function() return CFrame.lookAt(V(1, 2, 3), nil) end)
try("lookAt(1, 2)", function() return CFrame.lookAt(1, 2) end)
try("lookAt(v, 2)", function() return CFrame.lookAt(V(1, 2, 3), 2) end)
try("lookAt(v, v, 1)", function() return CFrame.lookAt(V(1, 2, 3), V(4, 5, 6), 1) end)
try("lookAt(v, v, 'x')", function() return CFrame.lookAt(V(1, 2, 3), V(4, 5, 6), "x") end)
try("lookAt(v, v, nil)", function() return CFrame.lookAt(V(1, 2, 3), V(4, 5, 6), nil) end)
try("lookAt(v, v, v, 1)", function() return CFrame.lookAt(V(1, 2, 3), V(4, 5, 6), V(0, 1, 0), 1) end)
try("lookAt({}, v)", function() return CFrame.lookAt({}, V(1, 2, 3)) end)
try("lookAlong()", function() return CFrame.lookAlong() end)
try("lookAlong(v)", function() return CFrame.lookAlong(V(1, 2, 3)) end)
try("lookAlong(1, 2)", function() return CFrame.lookAlong(1, 2) end)
try("lookAlong(v, v, 1)", function() return CFrame.lookAlong(V(1, 2, 3), V(4, 5, 6), 1) end)
try("new(v, 1)", function() return CFrame.new(V(1, 2, 3), 1) end)
try("new(v, nil)", function() return CFrame.new(V(1, 2, 3), nil) end)
-- the vectors of a frame, in the order a script reads them
local okc, c = pcall(CFrame.lookAt, V(0, 0, 0), V(1, 0, 0)); if not okc then c = CFrame.new() end
try("lookAt(0,(1,0,0)).RightVector", function() return c.RightVector end)
try("lookAt(0,(1,0,0)).UpVector", function() return c.UpVector end)
try("lookAt(0,(1,0,0)).LookVector", function() return c.LookVector end)
return table.concat(out, "\n")
end)())
