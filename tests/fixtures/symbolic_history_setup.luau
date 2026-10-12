-- Setup for tests/symbolic_history_runtime.cmake.
symbolic.vcontext(1, { ["local"] = "V", proto = { name = "run" }, name = "V" })
symbolic.options(1, { returns = false })
symbolic.accelerate(1, true)
-- history is the extraction: it cannot be turned off
print("[history off]", pcall(symbolic.options, 1, { history = false }))

xdebug.connect("monitor", function(context)
	if context.calleename == "select" and context.args[1] == "#" then
		print("[object t]\n" .. symbolic.history(1, context.args[2]))
		print("[object buf]\n" .. symbolic.history(1, context.args[3]))
		print("[object list]\n" .. symbolic.history(1, context.args[4]))
		print("[object dest]\n" .. symbolic.history(1, context.args[5], 11))
	elseif context.calleename == "print" and context.args[1] == "objects" then
		for _, name in { "got", "byte", "mid", "bits", "word", "low", "removed", "moved" } do
			print("[history " .. name .. "]\n" .. symbolic.history(1, name))
		end
	elseif context.calleename == "print" and context.args[1] == "probe" then
		print("[history j]\n" .. symbolic.history(1, "j"))
		print("[history b]\n" .. symbolic.history(1, "b"))
		print("[history q]\n" .. symbolic.history(1, "q"))
	end
	context.resume()
end, "calls")

xdebug.connect("monitor", function(context)
	if context.protected == false then
		print("[rc] freed=" .. symbolic.stats(1).rcfreed)
		print("[entries]")
		for _, entry in symbolic.symbolized(1) do
			local info = entry[1]
			local ops = {}
			for _, o in info.operands do
				local text = o.seq and ("#" .. o.seq)
					or (o.register and (o.register .. "[" .. tostring(o.version) .. "]"))
					or (o.slot and (o.slot .. "[" .. tostring(o.version) .. "]"))
					or o.value
				if o.history then
					text ..= "<#" .. o.history .. ">"
				end
				table.insert(ops, text)
			end
			local wrote = info.dest and (info.dest .. "[" .. info.version .. "]")
				or info.slot and (info.slot .. "[" .. info.slotversion .. "]")
				or "-"
			print(string.format("#%d %s %s %s(%s)", info.seq, info.virtual and info.kind or "history", wrote,
				info.vreg or info.label or "", table.concat(ops, ", ")))
		end
		print("[listing]")
		print(symbolic.decompile(1)[1]) -- thread 1's source; the assemblies are the second result
		local s = symbolic.stats(1)
		print(string.format("[enabled] slots=%d buffers=%d runs=%d", s.slots, s.buffers, s.bufferruns))
		-- history lives while the engine is enabled
		symbolic.accelerate(1, false)
		s = symbolic.stats(1)
		print(string.format("[disabled] slots=%d buffers=%d runs=%d", s.slots, s.buffers, s.bufferruns))
	end
	context.resume()
end, "error")
