-- How close to Luau's 20,000-frame limit host operations still work, against
-- a Studio server Script (probe LPHEDGE1, 2026-10-18). For each operation:
-- the deepest recursion depth, in a fresh coroutine, at which it completes.
-- A host operation that spends a call frame a client does not fails one level
-- early. Luraph v15.1 runs its environment battery two frames from the limit
-- and keys its payload on the result: EnumItem.EnumType went through the
-- `Enum` global's __index (a second frame), the battery overflowed there, and
-- every v15.1 sample decrypted garbage.
--
-- Not pinned: CFrame.Position. A client reads it at 19998, where even a
-- C call no longer fits, so it costs no frame at all there; this host spends
-- one (19997). Unexplained, and no sample is known to depend on it.
--
-- ORDER MATTERS, as it did in the probe: calling getfenv() deoptimizes the
-- environment (stock Luau, a client too), after which math.abs is a real call
-- and costs a frame. So math.abs is measured first, and Vector3.X reads an
-- upvalue rather than going through a global.
local E = Enum.NormalId.Top
local V3 = Vector3.new(1, 2, 3)
local P = Instance.new("Part")
local R = Random.new(1)
local expected = {
	{ "inline builtin math.abs", 19998, function() return math.abs(-1) end },
	{ "c call getfenv", 19997, function() return getfenv() end },
	{ "EnumItem.EnumType", 19997, function() return E.EnumType end },
	{ "EnumItem.Name", 19997, function() return E.Name end },
	{ "Enum.NormalId", 19997, function() return Enum.NormalId end },
	{ "Vector3.X", 19998, function() return V3.X end },
	{ "Part.Name", 19997, function() return P.Name end },
	{ "Random:NextNumber", 19997, function() return R:NextNumber() end },
	{ "tostring(EnumItem)", 19996, function() return tostring(E) end },
}
local function deepestOk(f)
	local best = -1
	for D = 19994, 19999 do
		local ok = false
		local function r(k)
			if k >= D then
				f()
				ok = true
				return 0
			end
			return r(k + 1) + 1
		end
		coroutine.resume(coroutine.create(function()
			r(2)
		end))
		if ok then
			best = D
		end
	end
	return best
end
local failures = {}
for _, t in ipairs(expected) do
	local got = deepestOk(t[3])
	if got ~= t[2] then
		failures[#failures + 1] = string.format("%s: deepest %d, a client %d", t[1], got, t[2])
	end
end
-- the direct path must hand back the same cached enum type
if E.EnumType ~= Enum.NormalId or not rawequal(E.EnumType, Enum.NormalId) then
	failures[#failures + 1] = "EnumItem.EnumType is not the Enum.NormalId object"
end
P:Destroy()
if #failures == 0 then
	print("frame-edge-ok")
else
	print(table.concat(failures, "\n"))
end
