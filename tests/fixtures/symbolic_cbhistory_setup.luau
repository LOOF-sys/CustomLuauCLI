-- Setup for tests/symbolic_cbhistory_runtime.cmake: the jcc callback and the
-- callbacks callback, each handed the walk of the event it decides about.
symbolic.vcontext(1, { "container", ["local"] = "R", proto = { name = "run" }, name = "R" })
symbolic.accelerate(1, true)

-- every index names what it says; the pathway is the entries, the same tables
local function consistent(data, history)
	if data.count ~= #data.entries or #data.events ~= 1 or data.events[1].pathway ~= history then
		return false
	end
	for i, entry in data.entries do
		if history[i] ~= entry or entry.history ~= i or data.strings[i] ~= entry.text or #data.bytes[i] ~= entry.codesize then
			return false
		end
	end
	return true
end

local handed = {}
local again = 0
local function remember(history)
	for _, step in history do
		if handed[step.seq] then
			again += 1
		end
		handed[step.seq] = true
	end
end

-- jumps: explored only when the jump's walk reads R[1] and compares it with
-- "secret" -- decided from what the callback is handed
symbolic.jcc(1, 200, -1, -1, -1, function(context, instructions, history)
	local jump = instructions.entries[1]
	local reads, constant = false, nil
	for _, entry in instructions.entries do
		if entry.kind == "vread" and entry.key == 1 then
			reads = true
		end
	end
	for _, operand in jump.operands do
		if operand.value then
			constant = operand.value
		end
	end
	print("[jcc]", jump.opcode, jump.seq == context.jcc.seq, reads, constant, consistent(instructions, history))
	remember(history)
	return constant == '"secret"'
end)

-- registrations: the first runs with an argument, the second is declined
local registrations = 0
symbolic.callbacks(1, 2000, -1, -1, -1, function(context, instructions, history, func)
	registrations += 1
	local call = instructions.entries[1]
	print("[callback]", registrations, type(func), call and call.kind, call and call.seq == context.callback.seq,
		consistent(instructions, history), #history > 0)
	remember(history)
	if registrations == 1 then
		return true, 7
	end
	return false
end)

xdebug.fend(function()
	local kinds = {}
	for _, x in symbolic.explored(1) do
		kinds[x.kind] = (kinds[x.kind] or 0) + 1
	end
	print("[explored]", kinds.jcc or 0, kinds.callback or 0)
	print("[handed twice]", again)
end)
