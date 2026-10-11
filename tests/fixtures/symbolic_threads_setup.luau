-- Setup for tests/symbolic_threads_runtime.cmake.
symbolic.vcontext(1, { ["local"] = "V", proto = { name = "run" }, name = "V" })
symbolic.options(1, { returns = false })
symbolic.accelerate(1, true)

xdebug.connect("monitor", function(context)
	if context.protected == false then
		local stats = symbolic.stats(1)
		print("[threads] " .. stats.threads)
		local writes = 0
		for _, entry in symbolic.symbolized(1) do
			if entry[1].kind == "vwrite" then
				writes += 1
			end
		end
		print("[vwrites] " .. writes)
	end
	context.resume()
end, "error")
