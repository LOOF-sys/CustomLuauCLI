-- Setup for tests/symbolic_scope_runtime.cmake: one line per vwrite, with its
-- level and the scope it was reached from.
symbolic.vcontext(1, { ["local"] = "V", proto = { name = "run" }, name = "V" })
symbolic.vcontext(1, { ["local"] = "V", proto = { name = "inner" }, name = "V" })
symbolic.options(1, { returns = false, autojcc = 500 })
symbolic.accelerate(1, true)

xdebug.connect("monitor", function(context)
	if context.protected == false then
		local jumps = {}
		for _, entry in symbolic.symbolized(1) do
			local info = entry[1]
			if info.kind == "jcc" then
				jumps[info.seq] = info
				print(string.format("[jcc] seq=%d pc=%d depth=%d frame=%d", info.seq, info.pc, info.depth, info.frame))
			end
		end
		for _, entry in symbolic.symbolized(1) do
			local info = entry[1]
			if info.kind == "vwrite" then
				print(string.format("[w] %s depth=%d frame=%d jcc=%s branch=%s first=%s jccpc=%s scopepc=%s jccdepth=%s jccframe=%s spec=%s",
					info.vreg, info.depth, info.frame, tostring(info.jcc), tostring(info.branch), tostring(info.first),
					tostring(info.jccpc), tostring(info.scopepc), tostring(info.jccdepth), tostring(info.jccframe),
					tostring(info.speculative == true)))
			end
		end
	end
	context.resume()
end, "error")
