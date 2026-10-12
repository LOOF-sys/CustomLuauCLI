-- Setup for tests/symbolic_tsymreset_runtime.cmake. DO_RESET is substituted
-- by the test: false is the control, with the T-symbols left alone.
local reset = DO_RESET
symbolic.vcontext(1, { ["local"] = "R", proto = { name = "run" }, name = "R" })
symbolic.accelerate(1, true)

xdebug.connect("watch", function(context)
	-- every T-symbol of level 1 goes; the context stays declared
	if reset then
		print("[reset]", symbolic.tsym_reset(1) > 0)
	end
	context.resume()
end, "RESET_HERE", "write")

xdebug.fend(function()
	local listing = symbolic.decompile(1)[1]
	print("[sym] listing begin")
	print(listing)
	print("[sym] listing end")
end)
