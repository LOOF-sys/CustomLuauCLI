-- Setup for tests/symbolic_callbacks_runtime.cmake. CALLBACK_COUNT is
-- substituted by the test (0 switches callback inspection off).
symbolic.accelerate(1, true)
-- jcc(LX, limit, cb_nested_max, jcc_nested_max): explore every symbolic
-- jump, 300 instructions a path, and the jumps met on an explored path one
-- level further.
symbolic.jcc(1, 300, -1, 1)
-- callbacks(LX, limit, cb_nested_max, jcc_nested_max): run every Lua
-- function handed to C, on a thread of its own, 2000 instructions a probe;
-- inside it, the ones it registers one level further, and its jumps.
symbolic.callbacks(1, CALLBACK_COUNT, 1, 1)

-- The VM's context, bound when vm first runs.
local bound = false
local registration
registration = xdebug.connect("operation", function(context)
	if not bound and debug.info(context.fn, "n") == "vm" then
		bound = true
		symbolic.vcontext(1, { ["local"] = "R" }, { ["local"] = "env", name = "Env" })
		symbolic.vpc(1, { ["local"] = "ip" })
		xdebug.disconnect(registration)
	end
	context.resume()
end, "index")

xdebug.fend(function(ok)
	print("[fend]", ok)
	for _, x in symbolic.explored(1) do
		print(string.format("[explored] id=%d kind=%s level=%d parent=%d ended=%s", x.id, x.kind, x.level, x.parent or 0, x.ended))
	end
	local listing = symbolic.decompile(1)[1] -- thread 1's program
	writefile("decompiled.lua", listing)
	print("[sym] listing begin")
	print(listing)
	print("[sym] listing end")
end)
