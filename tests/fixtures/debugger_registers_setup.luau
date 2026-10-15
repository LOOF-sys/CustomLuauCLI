-- Setup for tests/debugger_registers_runtime.cmake. Code is written in locals,
-- an instruction names registers: every context (an xdebug stop, a callbacks
-- probe's cb) has to say which register each local is in, and a write through
-- either has to reach that one register.
local results = {}
local function note(kind, ok, detail)
	results[#results + 1] = string.format("%s %s%s", ok and "OK" or "FAIL", kind, detail and (" " .. detail) or "")
end

local function localNamed(context, name)
	for _, l in ipairs(context.locals) do
		if l.name == name then
			return l
		end
	end
	return nil
end

-- the global a SETGLOBAL is about to write
local function storing(context)
	if context.instruction and context.instruction % 256 == 8 and context.aux then
		return context.constants[context.aux + 1]
	end
	return nil
end

-- Every local names its register, that register names it back with the same
-- value, and no register is past the frame's own: a step hook raises the
-- frame's top, and the slots above held the handler's own strings (this
-- sentinel among them) from earlier stops.
local function check(context, where)
	local sentinel = "SENTINEL-" .. where
	for _, l in ipairs(context.locals) do
		local r = l.register and context.registers[l.register + 1]
		if not r or r.name ~= l.name or r.localindex ~= l.index or not rawequal(r.value, l.value) then
			note("pairing", false, string.format("%s: local %s#%d register %s", where, l.name, l.index, tostring(l.register)))
			return false
		end
	end
	local named = 0
	for _, r in ipairs(context.registers) do
		if r.name then
			named += 1
			local l = context.locals[r.localindex]
			if not l or l.name ~= r.name or l.register ~= r.register then
				note("pairing", false, string.format("%s: register %d names %s", where, r.register, r.name))
				return false
			end
		end
		if type(r.value) == "string" and string.find(r.value, "SENTINEL-", 1, true) then
			note("scratch", false, string.format("%s: register %d holds %s", where, r.register, r.value))
			return false
		end
	end
	if named ~= #context.locals then
		note("pairing", false, string.format("%s: %d named registers, %d locals", where, named, #context.locals))
		return false
	end
	-- getlocals(0) is the same frame
	for index, l in ipairs(context.getlocals(0)) do
		if l.register ~= context.locals[index].register then
			note("getlocals", false, string.format("%s: %s register %s", where, l.name, tostring(l.register)))
			return false
		end
	end
	return #sentinel > 0
end

local stops, checked, scoped = 0, 0, false
local savedX
xdebug.connect("execution", function(context)
	if context.func ~= "f" then
		return
	end
	stops += 1
	if check(context, "stop" .. stops) then
		checked += 1
	end
	local name = storing(context)
	if name == "RESULT_Z" then
		-- inside the do block z is local 1 and a is local 2: a local's number is
		-- neither its declaration order nor its register
		local z, a = localNamed(context, "z"), localNamed(context, "a")
		scoped = z ~= nil and a ~= nil and context.registers[z.register + 1].name == "z"
			and context.registers[a.register + 1].name == "a"
		note("scoped", scoped, z and a and string.format("z#%d@R%d a#%d@R%d", z.index, z.register, a.index, a.register))
	elseif name == "MARK_X" then
		local x = localNamed(context, "x")
		x.value = 100
		note("local-to-register", context.registers[x.register + 1].value == 100)
		savedX = x
	elseif name == "MARK_A" then
		local a = localNamed(context, "a")
		context.registers[a.register + 1].value = 50
		note("register-to-local", a.value == 50)
		-- a record kept past its stop: the frame is not its any more
		savedX.value = 999
		note("stale-record-writes-nothing", localNamed(context, "x").value == 100 and savedX.value == 999)
	elseif name == "MARK_B" then
		local b = localNamed(context, "b")
		coroutine.wrap(function()
			b.value = 77
		end)()
		note("write-from-coroutine", context.registers[b.register + 1].value == 77)
	end
end, "instruction")

-- a write stop's value is its source register, here local y's
xdebug.connect("watch", function(context)
	context.value = 42
	local r = context.registers[context.a + 1]
	local y = localNamed(context, "y")
	note("value-is-the-register", r.value == 42 and r.name == "y" and y ~= nil and y.value == 42)
end, "MARK_Y", "write")

-- a callbacks probe's context is the frame that handed the function over
-- (a probe needs level 1, made by its virtual context, and the engine on)
symbolic.vcontext(1, { "global", "CB_N" })
symbolic.accelerate(1, true)
symbolic.callbacks(1, 1000, -1, -1, function(context, instructions, history, func)
	note("callback-context", check(context, "callback") and localNamed(context, "w") ~= nil and type(func) == "function",
		string.format("locals=%d", #context.locals))
	return true -- run it, with no arguments
end)

xdebug.fend(function()
	print(string.format("[registers] stops=%d checked=%d", stops, checked))
	for _, line in ipairs(results) do
		print("[registers] " .. line)
	end
end)
