-- Setup for tests/debugger_hostlimits_runtime.cmake. MODE:
--   none    nothing registered (the debugger's stealth wrappers only)
--   hook    the guest's Lua function g, math.floor and newproxy hooked by the
--           debugger, each hook calling the original; prints whether all three
--           hooks ran (math.floor's is reached only by making its FASTCALL bail)
--   watch   a calls monitor naming math.floor (the setup's own copy of it),
--           which makes its FASTCALL bail into a call it can report; prints
--           whether it saw any
--   errmon  an error monitor whose handler itself goes 500 Lua frames and 50 C
--           calls deep, at the bottom of every overflow the guest provokes
local mode = "HOSTLIMITS_MODE"
if mode == "hook" then
	local done, ranG, ranF, ranP = false, 0, 0, 0
	xdebug.connect("monitor", function(c)
		if not done and type(c.args[1]) == "table" and c.args[1].g then
			done = true
			local t = c.args[1]
			local og
			og = xdebug.hookfunc(t.g, function(...) ranG += 1 return og(...) end)
			local of
			of = xdebug.hookfunc(t.f, function(...) ranF += 1 return of(...) end)
			local op
			op = xdebug.hookfunc(t.p, function(...) ranP += 1 return op(...) end)
		end
		c.resume()
	end, "calls", xdebug.getfenv().rawlen)
	xdebug.fend(function() print("[hook]", done and ranG > 0 and ranF > 0 and ranP > 0) end)
elseif mode == "watch" then
	local seen = 0
	xdebug.connect("monitor", function(c)
		seen += 1
		c.resume()
		-- the setup's own math.floor: the debugger environment's copy, which
		-- registration resolves to the guest's (it used to register the copy,
		-- which the guest never calls -- and the hook mode passed with no hook
		-- installed because of it)
	end, "calls", math.floor)
	xdebug.fend(function() print("[watch]", seen > 0) end)
elseif mode == "errmon" then
	local seen, deepOk = 0, 0
	xdebug.connect("monitor", function(c)
		seen += 1
		local function rec(d) if d > 0 then return rec(d - 1) + 1 end return 0 end
		local m = 0
		local t
		t = setmetatable({}, { __index = function(_, k) m += 1 if m < 50 then return t[k] end return 1 end })
		if rec(500) == 500 and t.x == 1 then
			deepOk += 1
		end
		c.resume()
	end, "error")
	xdebug.fend(function() print("[errmon]", seen > 0 and seen == deepOk) end)
end
