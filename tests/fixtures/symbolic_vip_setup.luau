-- Setup for tests/symbolic_vip_runtime.cmake. VIP_MODE, VIP_NEST and
-- VIP_JCCVIP are replaced by the test:
--   "ignore"   the callback returns "ignore_jcc"; the first JLT write's
--              context, symbolic_data and register_history are checked
--   "explore6" the first JLT write (VIP = 4) is explored with VIP = 6
--   "explore4" the control: explored with VIP = 4, what the run wrote
--   "nest"     every JLT write is explored with VIP = 5 while level < 3
--   "jccvip"   symbolic.jcc(1, 80, -1, -1, VIP_JCCVIP): writes on a jump's
--              explored side are asked as its vip_nested_max allows
local MODE = VIP_MODE
local NEST = VIP_NEST
local JCCVIP = VIP_JCCVIP
symbolic.accelerate(1, true)
symbolic.options(1, { tracepaths = 64 })
-- "off": a limit of 0 is off -- the jcc callback is never asked, and the VIP
-- stops where symbolic.vip is given 0
local jccAsked = 0
if MODE == "off" then
	print("[jcc0]", symbolic.jcc(1, 0, -1, -1, -1, function()
		jccAsked += 1
		return true
	end))
	xdebug.connect("watch", function(context)
		print("[vip0]", symbolic.vip(1, {}, 0), symbolic.vip(1, {}, 0))
		context.resume()
	end, "SECOND", "write")
end
if MODE == "jccvip" then
	print("[jcc]", symbolic.jcc(1, 80, -1, -1, JCCVIP))
	local o = symbolic.options(1)
	print("[options]", o.jccnest, o.jcccbnest, o.jccvipnest)
end

local levels = {}
local asked, onPath = 0, 0
local firstJlt, explored = false, false
-- the run's writes: entries handed over twice, and increments -- one entry,
-- the ADDK, from the previous value an earlier callback used up
local handed, again, increments = {}, 0, 0

-- an operand's link: its T-sym's entry, or the history it came from
local function linkOf(operand)
	return operand.seq or operand.history
end

-- a JLT's write: computed from the local `below`
local function isJlt(symbolic_data)
	for _, entry in symbolic_data.entries do
		if entry.name == "below" then
			return true
		end
		for _, operand in entry.operands do
			if operand.name == "below" then
				return true
			end
		end
	end
	return false
end

local function names(symbolic_data)
	local set, list = {}, {}
	local function add(name)
		if name and not set[name] then
			set[name] = true
			table.insert(list, name)
		end
	end
	for _, entry in symbolic_data.entries do
		add(entry.name)
		for _, operand in entry.operands do
			add(operand.name)
		end
	end
	table.sort(list)
	return table.concat(list, " ")
end

-- symbolic_data is what a csymcb callback gets for one event, and
-- register_history its pathway: every index names what it says
local function consistent(context, symbolic_data, register_history)
	local ok = true
	local d = symbolic_data
	if d.count ~= #d.entries or #d.strings ~= d.count or #d.bytes ~= d.count or #d.events ~= 1 then
		ok = false
	end
	if d.events[1].pathway ~= register_history or d.events[1].entry ~= register_history[1] or d.events[1].seq ~= context.vip.seq then
		ok = false
	end
	-- the event first, as the output would have it
	if d.entries[1].seq ~= context.vip.seq then
		ok = false
	end
	for i, entry in d.entries do
		-- an event with no poison: its pathway is its entries, the same tables
		if register_history[i] ~= entry or entry.history ~= i or entry.status ~= "surfaced" then
			ok = false
		end
		if d.strings[i] ~= entry.text then
			ok = false
		end
		local bytes = d.bytes[i]
		if (#bytes ~= 4 and #bytes ~= 8) or entry.codesize ~= #bytes then
			ok = false
		end
		for b = 1, #bytes do
			if buffer.readu8(d.code, entry.codeoffset + b - 1) ~= bytes[b] then
				ok = false
			end
		end
		for _, operand in entry.operands do
			if operand.index and register_history[operand.index].seq ~= linkOf(operand) then
				ok = false
			end
		end
	end
	return ok
end

local function callback(context, symbolic_data, register_history)
	local v = context.vip
	asked += 1
	if v.path then
		onPath += 1
	end
	levels[v.level] = true
	if not v.path then
		for _, step in register_history do
			if handed[step.seq] then
				again += 1
			end
			handed[step.seq] = true
		end
		local w = register_history[1]
		if #register_history == 1 and w.opcode == "ADDK" then
			for _, operand in w.operands do
				if operand.name == "vip" and linkOf(operand) == v.previousseq and not operand.index then
					increments += 1
				end
			end
		end
	end
	local jlt = isJlt(symbolic_data)
	if MODE == "ignore" and jlt and not firstJlt then
		firstJlt = true
		print("[ctx]", context.event, v.value, v.previous, v.where, v.limit, v.jcc_nested_max, v.cb_nested_max, v.vip_nested_max,
			v.level, v.path)
		local w = register_history[1]
		print("[write]", w.opcode, w.name, w.kind, w.status, #register_history == v.history)
		print("[names]", names(symbolic_data))
		-- inputs whose history a C-symbolic event (the rshift call, a vread's
		-- key) already used: linked by seq, not walked again
		local used = {}
		for _, entry in register_history do
			for _, operand in entry.operands do
				if linkOf(operand) and not operand.index then
					table.insert(used, tostring(operand.name or operand.register))
				end
			end
		end
		table.sort(used)
		print("[used]", table.concat(used, " "))
		print("[consistent]", consistent(context, symbolic_data, register_history))
	end
	if (MODE == "explore6" or MODE == "explore4") and jlt and not explored and v.value == 4 then
		explored = true
		return { MODE == "explore6" and 6 or 4, "R[1] >= R[3]" }
	end
	if MODE == "nest" and jlt and v.level < 3 and (v.level > 0 or not explored) then
		explored = true
		return { 5, "level " .. v.level }
	end
	return "ignore_jcc"
end

local declared = false
local registration
registration = xdebug.connect("operation", function(context)
	if not declared and debug.info(context.fn, "n") == "vm" then
		declared = true
		symbolic.vcontext(1, { ["local"] = "R", shared = true })
		local where = { ["local"] = "vip", proto = context.fn }
		if MODE == "ignore" then
			print("[limit-1]", pcall(symbolic.vip, 1, where, -1, -1, -1, -1, callback))
			print("[nest-2]", pcall(symbolic.vip, 1, where, 10, -2, -1, -1, callback))
			print("[nocb]", pcall(symbolic.vip, 1, where, 10, -1, -1, -1))
			print("[jcc-2]", pcall(symbolic.jcc, 1, 10, -2, -1))
		end
		print("[vip]", symbolic.vip(1, where, 60, -1, -1, NEST, callback))
		xdebug.disconnect(registration)
	end
	context.resume()
end, "index")

xdebug.fend(function()
	if MODE == "off" then
		print("[off]", asked, jccAsked, symbolic.stats(1).vip == nil)
		return
	end
	local s = symbolic.stats(1).vip
	print("[stats]", s.writes, s.asked, s.explored, asked, onPath)
	print("[handed]", again, increments)
	local seen = {}
	for level in levels do
		table.insert(seen, level)
	end
	table.sort(seen)
	print("[levels]", table.concat(seen, " "))
	for _, x in symbolic.explored(1) do
		if x.kind == "vip" then
			local returned = false
			for _, line in x.trace or {} do
				if string.find(line, "RETURN", 1, true) then
					returned = true
				end
			end
			print("[explored]", x.kind, x.level, x.ended, returned)
		end
	end
	local listing = symbolic.decompile(1)[1]
	for line in string.gmatch(listing, "[^\n]+") do
		line = string.gsub(line, "^%s+", "")
		if string.find(line, "virtual jump", 1, true) or string.find(line, "if not (", 1, true) then
			print("[listing]", line)
		end
	end
	-- the statement R1 = 99, which only JEQ's other side runs
	print("[99]", string.find(listing, "R[1] = 99", 1, true) ~= nil)
	print("[remove]", symbolic.vip(1, nil), symbolic.vip(1, nil), symbolic.stats(1).vip == nil)
end)
