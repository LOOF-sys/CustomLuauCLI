-- Setup for tests/symbolic_toyvm_runtime.cmake: nothing is registered up front,
-- so the engine is idle until a handler stopped inside `vm` binds its context
-- by local name -- the stopped frame has to come from the stack, because an
-- idle engine records no instruction of its own.
symbolic.accelerate(1, true)
symbolic.options(1, { autojcc = 500 })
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

xdebug.connect("monitor", function(context)
	if context.protected == false then
		print("[sym] listing begin")
		print(symbolic.decompile(1)[1]) -- thread 1's source; the assemblies are the second result
	end
	context.resume()
end, "error")
