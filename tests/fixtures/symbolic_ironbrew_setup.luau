-- Devirtualizes tests/fixtures/symbolic_ironbrew_obfuscated.lua (IronBrew 2.7.0
-- output of symbolic_ironbrew_source.lua). Every location below came from a
-- symbolic.profile run, not from reading IronBrew: the interpreter is the
-- function with the most table traffic, its vregs the 0-based table it holds
-- in register 10, its vpc the register (4) that keys the 1-based instruction
-- array, which it also holds as upvalue 1; the globals are the only table it
-- reads with string keys (upvalue 6), and upvalue 8 is the virtual upvalues.
local VM = { sizecode = 3099, params = 0, vararg = true, nups = 11 }

symbolic.vcontext(1,
	{ "container", register = 10, proto = VM, name = "Stk" },
	{ "container", upvalue = 6, proto = VM, name = "Env" },
	{ "container", upvalue = 8, proto = VM, name = "Up" }
)
symbolic.vpc(1, { "register", 4, proto = VM }, { "upvalue", 1, proto = VM })
symbolic.options(1, { autojcc = 3000 })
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
		local listing = symbolic.decompile(1)[1] -- thread 1's program
		writefile("devirtualized.lua", listing)
		print("[sym] listing begin")
		print(listing)
		print("[sym] listing end")
	end
	context.resume()
end, "error")
