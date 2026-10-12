-- Setup for tests/symbolic_api_runtime.cmake. Prints "[api] <check> <value>"
-- lines the test compares, so a regression names the call that changed.
local function check(name, value)
	print("[api] " .. name .. " " .. tostring(value))
end

-- Options round trip.
local options = symbolic.options(1, { moves = false, maxexplorations = 50, tracepaths = 16 })
check("options.moves", options.moves)
check("options.maxexplorations", options.maxexplorations)
symbolic.options(1, { moves = true })

-- bufferVm: a whole buffer, and a range of another.
symbolic.vcontext(1, { ["local"] = "mem", proto = { name = "bufferVm" }, name = "Mem" })
-- slotVm / registerVm / branchVm are bound from handlers below, where the
-- frame is stopped and register numbers mean something.
symbolic.vcontext(1, { ["local"] = "R", proto = { name = "branchVm" }, name = "R" })
symbolic.vregs(1, { ["local"] = "acc", proto = { name = "registerVm" }, name = "Acc" })
symbolic.accelerate(1, true)

local scratchBound, slotBound = false, false
-- bufferVm's first operation is the add (x + 1); its scratch range is bound
-- there, before the writes to it.
xdebug.connect("operation", function(context)
	if debug.info(context.fn, "n") == "bufferVm" and not scratchBound then
		scratchBound = true
		local scratch = context.getlocals(0)[2].__value
		check("vregs.buffer", symbolic.vregs(1, { scratch, 2, 4, name = "Scratch" }))
	end
	context.resume()
end, "add")
xdebug.connect("operation", function(context)
	local name = debug.info(context.fn, "n")
	if name == "slotVm" and not slotBound then
		slotBound = true
		local t = context.getlocals(0)[1].__value
		local id = symbolic.vregs(1, { t, "a", name = "Slot" })
		check("vregs.slot", id)
	end
	context.resume()
end, "newindex")

-- When slotVm stores t.b, move the vreg from t.a to t.b.
local moved = false
xdebug.connect("operation", function(context)
	if debug.info(context.fn, "n") == "slotVm" and context.key == nil and not moved then
		local t = context.getlocals(0)[1].__value
		if rawget(t, "a") ~= nil and rawget(t, "b") ~= nil then
			moved = true
			check("vregs_update", symbolic.vregs_update(1, { t, "a" }, { t, "b" }))
		end
	end
	context.resume()
end, "index")

-- jcc: every conditional jump in branchVm; explore the symbolic one.
local jccSeen, symjccSeen, explored = 0, 0, false
xdebug.connect("operation", function(context, reason)
	if debug.info(context.fn, "n") == "branchVm" then
		jccSeen += 1
	end
	context.resume()
end, "jcc")
xdebug.connect("operation", function(context, reason)
	if debug.info(context.fn, "n") == "branchVm" then
		symjccSeen += 1
		check("symjcc.symbolic", context.jcc.symbolic)
		check("symjcc.taken", context.jcc.taken)
		if not explored then
			explored = true
			check("jcc.request", symbolic.jcc(1, 200))
		end
	end
	context.resume()
end, "symjcc")

-- symbolize(): the MUL in branchVm, concretely with its operands as origins.
xdebug.connect("operation", function(context)
	if debug.info(context.fn, "n") == "branchVm" then
		local seq = symbolic.symbolize(1, 3)
		check("symbolize.seq", seq > 0)
		local origin = symbolic.origin(1, context.a)
		check("origin.before", origin == nil or origin.kind)
	end
	context.resume()
end, "mul")

xdebug.connect("monitor", function(context)
	if context.protected ~= false then
		context.resume()
		return
	end
	check("jcc.events", jccSeen > 0)
	check("symjcc.events", symjccSeen > 0)
	local stats = symbolic.stats(1)
	check("stats.enabled", stats.enabled)
	check("stats.symbolized", stats.symbolized > 0)

	local kinds, labels = {}, {}
	for _, entry in symbolic.symbolized(1, 1) do
		local info = entry[1]
		kinds[info.kind] = (kinds[info.kind] or 0) + 1
		if info.vreg then
			labels[info.vreg] = true
		end
	end
	for _, label in { "Mem[0]:u32", "Mem[4]:u32", "Scratch", "Slot", "Acc", "R[1]" } do
		check("label." .. label, labels[label] == true)
	end
	check("kind.vwrite", (kinds.vwrite or 0) > 0)
	check("kind.vread", (kinds.vread or 0) > 0)
	check("kind.origin", (kinds.origin or 0) > 0)
	check("kind.jcc", (kinds.jcc or 0) > 0)

	-- bytes form: four bytes per word, eight for a two-word instruction
	local bytes = symbolic.symbolized(1, 0)[1][2]
	check("bytes.length", #bytes == 4 or #bytes == 8)

	-- the speculative side of branchVm's if
	local speculative = false
	for _, entry in symbolic.symbolized(1, 1) do
		if entry[1].speculative then
			speculative = true
		end
	end
	check("speculative.entries", speculative)
	local x = symbolic.explored(1)[1]
	check("explored.ended", x and x.ended)
	check("explored.trace", x and x.trace and #x.trace > 0)

	-- symbolic.decompile(1): the events as Luau, one program per thread (this
	-- guest has one). compile is its earlier name; assemble (the raw
	-- per-function grouping) is gone.
	local sources, assemblies = symbolic.decompile(1)
	check("decompile.tables", type(sources) == "table" and type(assemblies) == "table" and #sources == #assemblies)
	local listing = sources[1]
	check("decompile.mem", string.find(listing, "local Mem_4_u32 = Mem_0_u32 + 1", 1, true) ~= nil)
	check("decompile.speculative", string.find(listing, "R1 + 100", 1, true) ~= nil)
	check("decompile.parses", loadstring(listing) ~= nil)
	check("decompile.compile", symbolic.compile(1)[1] == listing)
	check("assemble.removed", symbolic.assemble == nil)

	check("forget", symbolic.forget(1, { ["local"] = "acc", proto = { name = "registerVm" } }))
	symbolic.clear(1)
	check("clear", symbolic.stats(1).symbolized)
	context.resume()
end, "error")
