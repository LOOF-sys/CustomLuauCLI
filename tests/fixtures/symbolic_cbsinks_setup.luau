-- Setup for tests/symbolic_cbsinks_runtime.cmake: callback probes on, and how
-- many functions handed to C were probed.
symbolic.accelerate(1, true)
symbolic.callbacks(1, 2000, -1, -1)
local bound = false
local registration
registration = xdebug.connect("operation", function(context)
	if not bound and debug.info(context.fn, "n") == "vm" then
		bound = true
		symbolic.vcontext(1, { ["local"] = "R" })
		symbolic.vpc(1, { ["local"] = "ip" })
		xdebug.disconnect(registration)
	end
	context.resume()
end, "index")
xdebug.fend(function()
	local probed = 0
	for _, x in symbolic.explored(1) do
		if x.kind == "callback" then
			probed += 1
			print("[probe]", x.argument, x.ended)
		end
	end
	print("[callbacks] probed", probed)
end)
