-- Setup for tests/symbolic_rollback_runtime.cmake: V (machine's parameter) is
-- the virtual context, so every branch on its values is symbolic and every one
-- is explored.
symbolic.vcontext(1, { ["local"] = "V", proto = { name = "machine" }, name = "V" })
symbolic.options(1, { autojcc = 4000, dedupe = false })
symbolic.accelerate(1, true)

xdebug.connect("monitor", function(context)
	if context.protected == false then
		local endings = {}
		local total = 0
		for _, x in symbolic.explored(1) do
			endings[x.ended] = (endings[x.ended] or 0) + 1
			total += 1
		end
		local names = {}
		for ended, count in endings do
			table.insert(names, ended .. "=" .. count)
		end
		table.sort(names)
		print("[sym] explorations " .. total .. " " .. table.concat(names, " "))
		local speculative = 0
		for _, entry in symbolic.symbolized(1, 1) do
			if entry[1].speculative then
				speculative += 1
			end
		end
		print("[sym] speculative entries " .. speculative)
	end
	context.resume()
end, "error")
