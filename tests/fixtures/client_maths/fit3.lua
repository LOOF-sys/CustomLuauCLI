local out = {}
local function g(x) return string.format('%.17g', x) end
local function rec(label, f, ...)
	local r = table.pack(pcall(f, ...))
	if not r[1] then out[#out + 1] = 'FIT|' .. label .. '|ERR ' .. tostring(r[2]) return end
	local parts = {}
	for i = 2, r.n do
		local v = r[i]
		if typeof(v) == 'CFrame' then local c = { v:GetComponents() } for j = 1, #c do c[j] = g(c[j]) end parts[#parts + 1] = table.concat(c, ',')
		elseif type(v) == 'number' then parts[#parts + 1] = g(v)
		else parts[#parts + 1] = tostring(v) end
	end
	out[#out + 1] = 'FIT|' .. label .. '|' .. table.concat(parts, ';')
end
local A = {-2.4077038764953613, 2.5354039669036865, 5.612042427062988, -5.425198078155518, 0.7577095031738281, 0.7694492936134338, 0.8712962865829468, 5.520615577697754, 2.462695598602295, -2.307037591934204, 4.050561904907227, -5.4440789222717285, 0.8335551619529724, -4.031725883483887, 2.478468894958496, -0.8874108195304871, -5.525577545166016, -2.3405609130859375, 2.4340567588806152, 2.3765623569488525, -0.88749098777771, 2.5088284015655518, 5.575839042663574, -5.4405131340026855}
for i, a in A do
	rec('cs' .. i, CFrame.Angles, a, 0, 0)
	rec('aa' .. i, CFrame.fromAxisAngle, Vector3.new(0, 0, 1), a)
end
local function nxt(x, k)
	local b = buffer.create(4)
	buffer.writef32(b, 0, x)
	buffer.writeu32(b, 0, buffer.readu32(b, 0) + k)
	return buffer.readf32(b, 0)
end
for _, x in { 0, 1, 1000 } do
	for _, k in { 1, 2, 4, 8, 16, 64, 256, 1024, 8192 } do
		local y = (x == 0) and (k * 1e-9) or nxt(x, k)
		rec('d3_' .. x .. '_' .. k, function() return Vector3.new(x, 0, 0):FuzzyEq(Vector3.new(y, 0, 0)), y end)
		rec('d2_' .. x .. '_' .. k, function() return Vector2.new(x, 0):FuzzyEq(Vector2.new(y, 0)), y end)
		rec('dc_' .. x .. '_' .. k, function() return CFrame.new(x, 0, 0):FuzzyEq(CFrame.new(y, 0, 0)), y end)
	end
end
for _, d in { 1e-7, 1e-6, 3e-6, 5e-6, 1e-5, 2e-5, 5e-5, 1e-4 } do
	rec('dcr_' .. d, function() return CFrame.new():FuzzyEq(CFrame.Angles(0, 0, d)) end)
	rec('d3s_' .. d, function() return Vector3.new(d, 0, 0):FuzzyEq(Vector3.zero) end)
	rec('d2s_' .. d, function() return Vector2.new(d, 0):FuzzyEq(Vector2.zero) end)
	rec('dcp_' .. d, function() return CFrame.new(d, 0, 0):FuzzyEq(CFrame.new()) end)
end
-- non-orthonormal, scaled rotation
local S2 = CFrame.new(0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0, 2)
rec('ns_self', S2.FuzzyEq, S2, S2)
rec('ns_self01', S2.FuzzyEq, S2, S2, 0.1)
local S3 = CFrame.new(0, 0, 0, 1.01, 0, 0, 0, 1, 0, 0, 0, 1)
for _, e in { 1e-3, 0.005, 0.01, 0.02, 0.05, 0.1 } do
	rec('ns3_' .. e, S3.FuzzyEq, S3, S3, e)
	rec('ns3i_' .. e, S3.FuzzyEq, S3, CFrame.new(), e)
	rec('ns3r_' .. e, CFrame.new().FuzzyEq, CFrame.new(), S3, e)
end
-- relative-rotation vs absolute comparison: a big common rotation with a small difference
local R = CFrame.Angles(1.1, -0.7, 2.3)
for _, d in { 1e-4, 1e-3, 0.01, 0.05 } do
	for _, e in { 1e-3, 0.01, 0.05, 0.1 } do
		rec('rr_' .. d .. '_' .. e, R.FuzzyEq, R, R * CFrame.Angles(0, 0, d), e)
		rec('rp_' .. d .. '_' .. e, R.FuzzyEq, R, R + Vector3.new(d, 0, 0), e)
		rec('rpf_' .. d .. '_' .. e, function() local P = CFrame.new(100, 0, 0) * R return P:FuzzyEq(P + Vector3.new(d * 50, 0, 0), e) end)
	end
end
-- signed Vector3 angle with a degenerate axis
rec('sang1', function() return Vector3.new(1, 0, 0):Angle(Vector3.new(0, 1, 0), Vector3.new(1, 0, 0)) end)
rec('sang2', function() return Vector3.new(1, 0, 0):Angle(Vector3.new(0, 1, 0), Vector3.new(0, 0, -1)) end)
rec('sang3', function() return Vector3.new(1, 0, 0):Angle(Vector3.new(0, 1, 0), Vector3.new(0, 0, 0)) end)
rec('sang4', function() return Vector3.new(1, 2, 3):Angle(Vector3.new(-2, 1, 0.5), Vector3.new(0.3, -1, 2)) end)
print(table.concat(out, string.char(10)))
