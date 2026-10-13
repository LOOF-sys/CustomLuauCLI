-- Setup for tests/symbolic_poison_runtime.cmake; POISON_MODE is replaced by
-- the test:
--   none    nothing removed or poisoned
--   remove  symbolic.tsym_remove(1, {V, "decoy"}) before the loop: the junk
--           slot is not context any more, the rest of V still is; and
--           symbolic.tsym_remove(1, "a") once `a` holds V.a: it is concrete
--   voidN   symbolic.history_void({scratch, "t"}, N, 0) once scratch.t has
--           been stored: its latest write, the store
--   reg1    symbolic.history_void("x", 1, 0): a register, by name, its
--           latest write (x = a + 1)
--   forget  symbolic.history_forget(1, {scratch, "t"}, 0): the store
local mode = "POISON_MODE"
symbolic.vcontext(1, { ["local"] = "V", proto = { name = "run" }, name = "V" })
symbolic.options(1, { returns = false })
symbolic.accelerate(1, true)

-- The level's callback is handed each event with the exact pathway its walk
-- took -- what a poison kept from the output included -- while the history
-- behind it is still there: the first print's, by status, and y's history as
-- symbolic.history writes it then (`~`: walked, kept from the output).
local seenPrint = false
symbolic.csymcb(1, function(context, data)
	for _, event in data.events do
		if not seenPrint and event.entry.kind == "call" and string.find(event.entry.label or "", "print", 1, true) then
			seenPrint = true
			local count = { surfaced = 0, voided = 0, poisoned = 0, dropped = 0, forgotten = 0 }
			for _, step in event.pathway do
				count[step.status] += 1
			end
			print(string.format("[pathway] event=%s surfaced=%d voided=%d poisoned=%d forgotten=%d", event.entry.status,
				count.surfaced, count.voided, count.poisoned, count.forgotten))
			print("[pathway history]", string.find(symbolic.history(1, "y"), "~", 1, true) ~= nil)
		end
	end
end)

local function locals(context)
	local found = {}
	for _, l in context.locals do
		found[l.name] = l.value
	end
	return found
end

-- The first instruction of `run`: `local a = V.a`, before anything has
-- touched V.decoy or x.
local first = false
xdebug.connect("operation", function(context)
	if not first and debug.info(context.fn, "n") == "run" then
		first = true
		local l = locals(context)
		if mode == "remove" then
			print("[remove]", symbolic.tsym_remove(1, { l.V, "decoy" }))
			print("[remove again]", symbolic.tsym_remove(1, { l.V, "decoy" }))
			print("[remove level]", pcall(symbolic.tsym_remove, 2, { l.V, "decoy" }))
		end
		print("[rh_poison gone]", symbolic.rh_poison == nil)
		print("[unwritten]", pcall(symbolic.history_void, { l.scratch, "t" }, 0, 0))
	end
	context.resume()
end, "index")

-- `local y = scratch.t - 3`, reading scratch.t: the store is its latest write,
-- and x = a + 1 x's.
local stored = false
xdebug.connect("operation", function(context)
	if not stored and debug.info(context.fn, "n") == "run" and context.aux and context.constants[context.aux + 1] == "t" then
		stored = true
		local l = locals(context)
		if mode == "reg1" then
			print("[void]", symbolic.history_void("x", 1, 0))
		elseif string.sub(mode, 1, 4) == "void" then
			print("[void]", symbolic.history_void({ l.scratch, "t" }, tonumber(string.sub(mode, 5)), 0))
		elseif mode == "forget" then
			print("[forget]", symbolic.history_forget(1, { l.scratch, "t" }, 0))
		end
		print("[bad mode]", pcall(symbolic.history_void, { l.scratch, "t" }, 3, 0))
		print("[bad offset]", pcall(symbolic.history_void, { l.scratch, "t" }, 0, -1))
		print("[bad forget]", pcall(symbolic.history_forget, 1, { l.scratch, "t" }, -2))
		print("[exact]", symbolic.history_void({ l.scratch, "u" }, 0, 3))
	end
	context.resume()
end, "index")

-- The first add in `run`: `a` has been written by then.
local added = false
xdebug.connect("operation", function(context)
	if not added and debug.info(context.fn, "n") == "run" then
		added = true
		if mode == "remove" then
			print("[remove a]", symbolic.tsym_remove(1, "a"))
		end
	end
	context.resume()
end, "add")

xdebug.connect("monitor", function(context)
	if context.protected == false then
		for _, entry in symbolic.symbolized(1) do
			local info = entry[1]
			local name = string.gsub(info.vreg or info.label or "", "@%x+", "")
			print(string.format("[entry] %s %s %s", info.virtual and info.kind or "history", name, info.opcode))
		end
		print("[voided]", symbolic.stats(1).voided > 0, symbolic.stats(1).poisons, symbolic.stats(1).forgotten)
	end
	context.resume()
end, "error")
