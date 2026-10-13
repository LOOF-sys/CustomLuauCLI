-- Recurse to exactly k below the overflow point, then call f there.
local function maxdepth()
	local n = 0
	local function rec() n += 1; rec() end
	pcall(rec)
	return n
end
local N = maxdepth()
local function g(x) return x end
local targets = { g = g, f = math.floor, p = newproxy }
rawlen(targets)
local function at(k, call)
	local function rec(d)
		if d >= N - k then return call() end
		local r = rec(d + 1)
		return r
	end
	local ok, err = pcall(rec, 1)
	return ok and "ok" or (string.find(tostring(err), "stack overflow") and "overflow" or tostring(err))
end
local cases = {
	{ "lua g", function() return g(1) end },
	{ "C floor", function() return math.floor(1.5) end },
	{ "getfenv", function() return getfenv() end },
	{ "debug.info", function() return debug.info(1, "l") end },
	{ "error", function() return select(2, pcall(error, "x")) end },
	{ "C newproxy", function() return newproxy() end },
}
print("N", N)
for _, c in cases do
	local row = {}
	for k = -1, 3 do
		table.insert(row, k .. "=" .. at(k, c[2]))
	end
	print(c[1], table.concat(row, " "))
end
