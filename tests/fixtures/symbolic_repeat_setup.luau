-- Setup for tests/symbolic_repeat_runtime.cmake. MIN_BLOCK is substituted by
-- the test (the decompile option `minblock`).
symbolic.accelerate(1, true)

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
	-- the source, and the reconstruction it was decompiled from as Luau assembly
	local sources, assemblies = symbolic.decompile(1, { minblock = MIN_BLOCK })
	local listing, assembly = sources[1], assemblies[1] -- thread 1's
	writefile("assembly.txt", assembly)
	writefile("decompiled.lua", listing)
	print("[sym] listing begin")
	print(listing)
	print("[sym] listing end")
end)
