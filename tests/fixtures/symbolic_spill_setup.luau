-- Setup for tests/symbolic_spill_runtime.cmake. SPILL_OPTIONS is substituted
-- by the test: a 2 MB budget with 64 KB segments, or everything in memory.
symbolic.vcontext(1, { ["local"] = "V", proto = { name = "run" }, name = "V" })
symbolic.options(1, { returns = false, SPILL_OPTIONS })
-- A second level with the same context: it takes L1's options when it is made,
-- keeps its own history (and its own segments), and -- history being native at
-- every level -- has to C-symbolize exactly what L1 does.
symbolic.vcontext(2, { ["local"] = "V", proto = { name = "run" }, name = "V" })
symbolic.accelerate(1, true)

xdebug.connect("monitor", function(context)
	if context.protected == false then
		for level, tag in { "E", "F" } do
			for _, entry in symbolic.symbolized(level) do
				local info = entry[1]
				local ops = {}
				for _, o in info.operands do
					table.insert(ops, (o.register and (o.register .. "[" .. tostring(o.version) .. "]")) or o.value or ("#" .. tostring(o.seq)))
				end
				print(string.format("%s %d %s %s %s(%s)", tag, info.seq, info.virtual and info.kind or "history",
					info.dest and (info.dest .. "[" .. info.version .. "]") or "-", info.vreg or info.label or "", table.concat(ops, ",")))
			end
			-- after symbolized() read every entry back
			local s = symbolic.stats(level)
			print(string.format("[stats %d] symbolized=%d spilled=%d segments=%d loads=%d livebytes=%d readin=%d outputstored=%d outputloads=%d",
				level, s.symbolized, s.spilled, s.segments, s.segmentloads, s.livebytes, s.loadedbytes, s.outputstored, s.outputloads))
		end
	end
	context.resume()
end, "error")
