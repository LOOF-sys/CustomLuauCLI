-- Setup for tests/symbolic_jccnest_runtime.cmake. NESTED_MAX and SHARED are
-- substituted by the test.
symbolic.accelerate(1, true)
-- jcc(count, cb_nested_max, nested_max): every symbolic jump is explored, 300
-- instructions a path; a jump met on an explored path is explored in turn,
-- NESTED_MAX levels deep (-1 none, 0 no limit). Past that, the path takes its
-- jumps as they fall.
symbolic.jcc(1, 300, -1, NESTED_MAX)

local bound = false
local registration
registration = xdebug.connect("operation", function(context)
	if not bound and debug.info(context.fn, "n") == "vm" then
		bound = true
		-- shared = true: the register file is one table every activation
		-- shares, so its slots stay indexed (R[3]) instead of being locals
		symbolic.vcontext(1, { ["local"] = "R", shared = SHARED })
		symbolic.vpc(1, { ["local"] = "ip" })
		xdebug.disconnect(registration)
	end
	context.resume()
end, "index")

xdebug.fend(function()
	for _, x in symbolic.explored(1) do
		print(string.format("[explored] id=%d kind=%s level=%d parent=%d ended=%s", x.id, x.kind, x.level, x.parent or 0, x.ended))
	end
	local listing = symbolic.decompile(1)[1] -- thread 1's program
	writefile("decompiled.lua", listing)
	print("[sym] listing begin")
	print(listing)
	print("[sym] listing end")
end)
