-- Setup for tests/debugger_stackmove_runtime.cmake. Every stop deepens the
-- stopped thread far enough to reallocate its Lua stack. The step hook used to
-- hold pointers into that stack across a stop -- the callee of a CALL (read
-- again for the pcall unwrap) and a table access's value and table (copied per
-- registration, after the first registration's stop) -- and read the freed
-- stack after it moved: an access violation every time on this guest, and the
-- segfault under a calls monitor deep in a Luraph v15.1 coroutine (2026-10-18).
local stops = 0
local function grow(n)
	if n == 0 then
		return 0
	end
	local a, b, c, d, e, f, g, h = 1, 2, 3, 4, 5, 6, 7, 8
	return grow(n - 1) + a + b + c + d + e + f + g + h - 36
end
local genv = xdebug.getfenv()
xdebug.connect("monitor", function(c)
	stops += 1
	grow(3000)
	c.resume()
end, "calls", genv.pcall, genv.table.create)
-- two registrations on the same table: the second is offered the access after
-- the first one's stop has moved the stack
local writes, bad = 0, 0
for _ = 1, 2 do
	xdebug.connect("watch", function(c)
		writes += 1
		if type(c.__value) ~= "number" then
			bad += 1
		end
		grow(3000)
		c.resume()
	end, "_G", "write")
end
xdebug.fend(function()
	print("[setup] stops", stops, "writes", writes, "bad values", bad)
end)
