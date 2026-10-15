-- Setup for tests/symbolic_onlyjcc_runtime.cmake. ONLY_MODE is replaced with
-- true (options only = { main's code }) or false.
local env = xdebug.getfenv()
local only = ONLY_MODE
symbolic.accelerate(1, true)
local asks = 0
symbolic.jcc(1, 300, -1, -1, function(context)
	asks += 1
	return true
end)
local bound = false
local registration
registration = xdebug.connect("operation", function(context)
	if not bound and debug.info(context.fn, "n") == "vm" then
		bound = true
		symbolic.vcontext(1, { ["local"] = "R" })
		symbolic.vpc(1, { ["local"] = "ip" }, { ["local"] = "code" })
		if only then
			symbolic.options(1, { only = { env.MAIN } })
		end
		xdebug.disconnect(registration)
	end
	context.resume()
end, "index")
xdebug.fend(function()
	local explored = 0
	for _, x in symbolic.explored(1) do
		if x.kind == "jcc" then
			explored += 1
		end
	end
	print("[jcc]", only, "asked", asks, "explored", explored)
end)
