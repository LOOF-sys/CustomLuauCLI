local out = {}
local function g(x) return string.format("%.17g", x) end
local ser
ser = function(v, depth)
	depth = depth or 0
	local t = typeof(v)
	if t == "number" then return g(v) end
	if t == "string" then return string.format("%q", v) end
	if t == "boolean" or t == "nil" then return tostring(v) end
	if t == "Vector3" then return "V3(" .. g(v.X) .. "," .. g(v.Y) .. "," .. g(v.Z) .. ")" end
	if t == "Vector2" then return "V2(" .. g(v.X) .. "," .. g(v.Y) .. ")" end
	if t == "CFrame" then
		local c = { v:GetComponents() }
		for i = 1, #c do c[i] = g(c[i]) end
		return "CF(" .. table.concat(c, ",") .. ")"
	end
	if t == "UDim" then return "U(" .. g(v.Scale) .. "," .. g(v.Offset) .. ")" end
	if t == "UDim2" then return "U2(" .. ser(v.X) .. "," .. ser(v.Y) .. ")" end
	if t == "EnumItem" then return tostring(v) end
	if t == "Enum" then return "Enum(" .. tostring(v) .. ")" end
	if t == "Rect" then return "Rect(" .. ser(v.Min) .. "," .. ser(v.Max) .. "," .. g(v.Width) .. "," .. g(v.Height) .. ")" end
	if t == "Path2DControlPoint" then return "P2CP(" .. ser(v.Position) .. "," .. ser(v.LeftTangent) .. "," .. ser(v.RightTangent) .. ")" end
	if t == "table" and depth < 2 then
		local parts = {}
		for i = 1, #v do parts[i] = ser(v[i], depth + 1) end
		return "{" .. table.concat(parts, ",") .. "}"
	end
	return t
end
local function rec(label, f, ...)
	local r = table.pack(pcall(f, ...))
	if not r[1] then
		out[#out + 1] = "BAT| " .. label .. " ERR " .. tostring(r[2])
		return
	end
	local parts = {}
	for i = 2, r.n do parts[#parts + 1] = ser(r[i]) end
	out[#out + 1] = "BAT| " .. label .. " = " .. table.concat(parts, " ; ")
end

rec("Vector2.new3", Vector2.new, 0.26100519919176224, 0.00080693859448188743, 0.4491001330483031)
rec("vector.create", function() local v = vector.create(0.58708517814383876, 0.41108213464920718, 0.023378782413836285) return typeof(v), v end)
rec("assert", assert, 0.65318877834172007)
rec("tonumber", tonumber, 0.45371761615992245)
rec("rawequal", rawequal, nil, nil)
rec("rawget", function() local t = {} return rawget(t, 0.14581602155067686) end)
rec("rawset", function() local t = {} local r = rawset(t, 0.79793240012073374, 0.81463324601282205) return r == t, t[0.79793240012073374] end)
rec("buffer.fromstring", function() local b = buffer.fromstring("") return typeof(b), buffer.len(b) end)

local v1 = Vector3.new(0.3566315770149231, 0.68247205018997192, 0.27446869015693665)
local v2 = Vector3.new(0.025912530720233917, 0.081163719296455383, 0.83007967472076416)
local ex, ey, ez = Vector3.new(1, 0, 0), Vector3.new(0, 1, 0), Vector3.new(0, 0, 1)
local a, b, c = 0.8666619542676659, 0.91974723698765992, 0.63936352928799223
local I = CFrame.new()
local C1 = CFrame.new(v1)
rec("v1", function() return v1, v2 end)
rec("CFrame.new()", function() return I end)
rec("CFrame.new(v1)", function() return C1 end)
rec("CFrame.Angles", CFrame.Angles, a, b, c)
rec("CFrame.new(v1, v1+v2)", CFrame.new, v1, Vector3.new(0.38254410028457642, 0.76363575458526611, 1.1045483350753784))
rec("v1+v2", function() return v1 + v2 end)
rec("CFrame.new(xyz)", CFrame.new, v1.X, v1.Y, v1.Z)
rec("CFrame.new(xyz quat)", CFrame.new, v1.X, v1.Y, v1.Z, 0, 0, 0, 1)
rec("CFrame.new(xyz 9)", CFrame.new, v1.X, v1.Y, v1.Z, 1, 0, 0, 0, 1, 0, 0, 0, 1)
rec("CFrame.lookAt", CFrame.lookAt, v1, v1 + v2, ey)
rec("CFrame.lookAlong", CFrame.lookAlong, v1, v2, ey)
rec("fromEulerAnglesXYZ", CFrame.fromEulerAnglesXYZ, a, b, c)
rec("fromEulerAnglesYXZ", CFrame.fromEulerAnglesYXZ, a, b, c)
rec("fromOrientation", CFrame.fromOrientation, a, b, c)
rec("v2.Unit", function() return v2.Unit end)
rec("fromAxisAngle", CFrame.fromAxisAngle, v2.Unit, a)
rec("fromRotationBetweenVectors", CFrame.fromRotationBetweenVectors, ex, ey)
rec("fromMatrix", CFrame.fromMatrix, v1, ex, ey, ez)
rec("fromEulerAngles XYZ", CFrame.fromEulerAngles, a, b, c, Enum.RotationOrder.XYZ)
for _, ord in { "XZY", "YXZ", "YZX", "ZXY", "ZYX" } do
	rec("fromEulerAngles " .. ord, CFrame.fromEulerAngles, a, b, c, Enum.RotationOrder[ord])
end
-- methods on the identity, as the sample calls them, and on non-trivial frames
local R = CFrame.Angles(a, b, c)
local frames = { I = I, C1 = C1, R = R, RC = C1 * R }
for _, name in { "I", "C1", "R", "RC" } do
	local F = frames[name]
	rec(name .. ":Inverse", F.Inverse, F)
	rec(name .. ":Orthonormalize", F.Orthonormalize, F)
	rec(name .. ":Lerp(C1)", F.Lerp, F, C1, 0.95731175615358521)
	rec(name .. ":Lerp(R)", F.Lerp, F, R, 0.95731175615358521)
	rec(name .. ":ToWorldSpace", F.ToWorldSpace, F, C1)
	rec(name .. ":ToObjectSpace", F.ToObjectSpace, F, C1)
	rec(name .. ":ToWorldSpaceR", F.ToWorldSpace, F, R)
	rec(name .. ":ToObjectSpaceR", F.ToObjectSpace, F, R)
	rec(name .. ":ToEulerAnglesXYZ", F.ToEulerAnglesXYZ, F)
	rec(name .. ":ToEulerAnglesYXZ", F.ToEulerAnglesYXZ, F)
	rec(name .. ":PointToWorldSpace", F.PointToWorldSpace, F, v1)
	rec(name .. ":PointToObjectSpace", F.PointToObjectSpace, F, v1)
	rec(name .. ":VectorToWorldSpace", F.VectorToWorldSpace, F, v2)
	rec(name .. ":VectorToObjectSpace", F.VectorToObjectSpace, F, v2)
	rec(name .. ":ToEulerAngles", F.ToEulerAngles, F, Enum.RotationOrder.XYZ)
	rec(name .. ":ToEulerAngles ZYX", F.ToEulerAngles, F, Enum.RotationOrder.ZYX)
	rec(name .. ":GetComponents", F.GetComponents, F)
	rec(name .. ":ToOrientation", F.ToOrientation, F)
	rec(name .. ":ToAxisAngle", F.ToAxisAngle, F)
	rec(name .. ":FuzzyEq(C1)", F.FuzzyEq, F, C1)
	rec(name .. ":FuzzyEq(self)", F.FuzzyEq, F, F)
	rec(name .. ":AngleBetween(C1)", F.AngleBetween, F, C1)
	rec(name .. ":AngleBetween(R)", F.AngleBetween, F, R)
	rec(name .. " props", function() return F.Position, F.Rotation, F.X, F.Y, F.Z, F.LookVector, F.RightVector, F.UpVector, F.XVector, F.YVector, F.ZVector end)
	rec(name .. " *C1", function() return F * C1 end)
	rec(name .. " *R", function() return F * R end)
	rec(name .. " *v1", function() return F * v1 end)
	rec(name .. " +v1", function() return F + v1 end)
	rec(name .. " -v1", function() return F - v1 end)
	rec(name .. " ==", function() return F == C1, F == F, F == CFrame.new(F:GetComponents()) end)
	rec(name .. " tostring", function() return tostring(F) end)
end
rec("Vector3.FromAxis X", Vector3.FromAxis, Enum.Axis.X)
rec("Vector3.FromAxis Y", Vector3.FromAxis, Enum.Axis.Y)
rec("Vector3.FromAxis Z", Vector3.FromAxis, Enum.Axis.Z)
for _, n in { "Top", "Bottom", "Left", "Right", "Front", "Back" } do
	rec("Vector3.FromNormalId " .. n, Vector3.FromNormalId, Enum.NormalId[n])
end
local p = Vector3.new(0.45248571038246155, 0.84501147270202637, 0.19767944514751434)
local q = Vector3.new(0.2030852735042572, 0.37352296710014343, 0.23956151306629181)
for _, pair in { { "p", p, q }, { "q", q, p }, { "v1", v1, v2 } } do
	local P, Q = pair[2], pair[3]
	local n = pair[1]
	rec(n .. ":Abs", P.Abs, P)
	rec(n .. ":Ceil", P.Ceil, P)
	rec(n .. ":Floor", P.Floor, P)
	rec(n .. ":Sign", P.Sign, P)
	rec(n .. ":Dot", P.Dot, P, Q)
	rec(n .. ":Cross", P.Cross, P, Q)
	rec(n .. ":Angle", P.Angle, P, Q)
	rec(n .. ":Angle axis", P.Angle, P, Q, ez)
	rec(n .. ":FuzzyEq", P.FuzzyEq, P, Q)
	rec(n .. ":FuzzyEq self", P.FuzzyEq, P, P)
	rec(n .. ":FuzzyEq eps", P.FuzzyEq, P, Q, 0.5)
	rec(n .. ":Lerp", P.Lerp, P, Q, 0.64094492133357017)
	rec(n .. ":Max", P.Max, P, Q)
	rec(n .. ":Min", P.Min, P, Q)
	rec(n .. " props", function() return P.X, P.Y, P.Z, P.Unit, P.Magnitude end)
	rec(n .. " ops", function() return P + Q, P - Q, P * Q, P / Q, P * 0.64094492133357017, P / 0.64094492133357017, -P, P // Q, 2 * P end)
	rec(n .. " ==", function() return P == Q, P == P, P == Vector3.new(P.X, P.Y, P.Z) end)
	rec(n .. " tostring", function() return tostring(P) end)
end
local w1 = Vector2.new(0.63028711080551147, 0.26288026571273804)
local w2 = Vector2.new(0.22336788475513458, 0.69407600164413452)
for _, pair in { { "w1", w1, w2 }, { "w2", w2, w1 } } do
	local P, Q = pair[2], pair[3]
	local n = pair[1]
	rec(n .. ":Abs", P.Abs, P)
	rec(n .. ":Ceil", P.Ceil, P)
	rec(n .. ":Floor", P.Floor, P)
	rec(n .. ":Sign", P.Sign, P)
	rec(n .. ":Dot", P.Dot, P, Q)
	rec(n .. ":Cross", P.Cross, P, Q)
	rec(n .. ":Angle", P.Angle, P, Q)
	rec(n .. ":Angle signed", P.Angle, P, Q, true)
	rec(n .. ":FuzzyEq", P.FuzzyEq, P, Q)
	rec(n .. ":FuzzyEq self", P.FuzzyEq, P, P)
	rec(n .. ":Lerp", P.Lerp, P, Q, 0.73699306370265494)
	rec(n .. ":Max", P.Max, P, Q)
	rec(n .. ":Min", P.Min, P, Q)
	rec(n .. " props", function() return P.X, P.Y, P.Unit, P.Magnitude end)
	rec(n .. " ops", function() return P + Q, P - Q, P * Q, P / Q, P * 0.73699306370265494, P / 0.73699306370265494, -P, P // Q end)
	rec(n .. " tostring", function() return tostring(P) end)
end
local u1 = UDim.new(-0.73579296839690334, -22)
local u2 = UDim.new(-0.17193553161360309, 126)
rec("UDim", function() return u1, u2, u1 + u2, u1 - u2, -u1, tostring(u1), u1 == u2 end)
local U1 = UDim2.new(-0.20561444081901992, -105, 0.70842562243554918, -123)
local U2 = UDim2.new(-0.40782533662593523, 95, -0.65103526134226342, -90)
rec("UDim2", function() return U1, U2, U1:Lerp(U2, 0.47342011832160114), U1.X, U1.Y, U1.Width, U1.Height, U1 + U2, U1 - U2, -U1, tostring(U1), U1 == U2 end)
rec("UDim2 lerp2", function()
	return UDim2.new(0.16029137310481598, 22, 0.22421280391205542, 23):Lerp(UDim2.new(0.076351655797640638, 20, 0.041486785871649418, 16), 0.45540088249460697)
end)
rec("Enum.Axis", function()
	local z = Enum.Axis.Z
	return z.EnumType == Enum.Axis, Enum.Axis:FromValue(0), #Enum.Axis:GetEnumItems(), Enum.Axis:FromName("X"), Enum.Axis.X.Value, Enum.Axis.X.Name, tostring(Enum.Axis)
end)
-- Path2D, in a sized frame, with the sample's control points
rec("path2d", function()
	local gui = Instance.new("ScreenGui")
	local okp = pcall(function() gui.Parent = game:GetService("CoreGui") end)
	if not okp then gui.Parent = game:GetService("Players").LocalPlayer:WaitForChild("PlayerGui") end
	local fr = Instance.new("Frame")
	fr.Parent = gui
	local path = Instance.new("Path2D")
	path.Parent = fr
	fr.Size = UDim2.new(0, 266, 0, 378)
	for _ = 1, 20 do
		if fr.AbsoluteSize.X > 0 then break end
		task.wait()
	end
	local A = UDim2.new(0.16029137310481598, 22, 0.22421280391205542, 23)
	local B = UDim2.new(0.076351655797640638, 20, 0.041486785871649418, 16)
	local C = UDim2.new(0.70876091755048, 169, 0.76933117277738539, 147)
	C = UDim2.new(0.70876091755047532, 169, 0.76933117277738539, 147)
	local cp1 = Path2DControlPoint.new(A, B, C)
	local cp2 = Path2DControlPoint.new(A:Lerp(C, 0.45540088249460697))
	local cp3 = Path2DControlPoint.new(B)
	local r = {}
	r[#r + 1] = ser(cp1) .. " " .. ser(cp2) .. " " .. ser(cp3)
	r[#r + 1] = ser(path:GetControlPoints())
	path:SetControlPoints({ cp1, cp2, cp3 })
	r[#r + 1] = ser(path:GetControlPoint(1))
	r[#r + 1] = g(path:GetLength())
	r[#r + 1] = ser(path:GetBoundingRect())
	r[#r + 1] = tostring(path:GetMaxControlPoints())
	r[#r + 1] = ser(path:GetPositionOnCurve(0.54415412043716294))
	r[#r + 1] = ser(path:GetPositionOnCurveArcLength(0.16159321864262899))
	r[#r + 1] = ser(path:GetTangentOnCurve(0.30817458953618038))
	r[#r + 1] = ser(path:GetTangentOnCurveArcLength(0.51483742102814167))
	r[#r + 1] = tostring(select("#", path:UpdateControlPoint(1, cp3)))
	r[#r + 1] = tostring(select("#", path:InsertControlPoint(2, cp1)))
	r[#r + 1] = tostring(select("#", path:RemoveControlPoint(2)))
	r[#r + 1] = ser(path:GetControlPoints())
	r[#r + 1] = g(path:GetLength())
	gui:Destroy()
	return table.concat(r, " | ")
end)
print(table.concat(out, string.char(10)))
