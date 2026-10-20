-- Guest for tests/debugger_stackmove_runtime.cmake: monitored calls through
-- pcall and watched table writes, made from coroutines at growing depths, so
-- the stack the stops reallocate is large.
local function deep(n, f)
	if n == 0 then
		return f()
	end
	local a, b, c, d, e, g, h, i, j, k = 1, 2, 3, 4, 5, 6, 7, 8, 9, 10
	return deep(n - 1, f) + a + b + c + d + e + g + h + i + j + k - 55
end
local ok = 0
for depth = 500, 4500, 1000 do
	local co = coroutine.create(function()
		return deep(depth, function()
			for i = 1, 20 do
				if pcall(table.create, 8) then
					ok += 1
				end
				_G.TT = i
			end
			return 0
		end)
	end)
	assert(coroutine.resume(co))
end
print("ok", ok)
