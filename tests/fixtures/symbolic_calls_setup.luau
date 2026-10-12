-- Setup for tests/symbolic_calls_runtime.cmake.
symbolic.vcontext(1, { ["local"] = "V", proto = { name = "run" }, name = "V" })
-- Returns are concrete events of their own; switched off so the listing shows
-- only what the call rule and the debug library produce.
symbolic.options(1, { returns = false })
symbolic.accelerate(1, true)

xdebug.connect("monitor", function(context)
	if context.protected == false then
		print("[sym] listing begin")
		print(symbolic.decompile(1)[1]) -- thread 1's source; the assemblies are the second result
		print("[sym] listing end")
	end
	context.resume()
end, "error")
