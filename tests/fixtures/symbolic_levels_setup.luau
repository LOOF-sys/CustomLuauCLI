-- Setup for tests/symbolic_levels_runtime.cmake.
--
-- L1 is declared up front: R, vm1's register file, is its context, and
-- symbolic.csymcb(1, ...) is its C-symbolic callback -- how a script follows
-- what L1 devirtualizes one level up. L2's register file S lives in L1's
-- context (L1's R[2]), so the vwrite that stores it there says exactly where it
-- is: L1's callback, handed that event before the store runs, declares L2 with
-- the value about to be stored.
local L1 = { level = 1, calls = 0, count = 0, last = 0, steps = 0, continuous = true, consistent = true }
local L2 = { level = 2, calls = 0, count = 0, last = 0, steps = 0, continuous = true, consistent = true }

-- What a callback is handed: the new entries, as text, as bytes (each its own,
-- and all of them back to back in one buffer) and as entry tables -- all the
-- same entries, with nothing skipped between one call and the next -- and each
-- C-symbolic event with the exact pathway its walk took.
local function audit(record, data)
	record.calls += 1
	record.count += data.count
	if data.first ~= record.last + 1 or data.last ~= data.first + data.count - 1 then
		record.continuous = false
	end
	record.last = data.last
	local offset = 0
	for i = 1, data.count do
		local entry = data.entries[i]
		if data.strings[i] ~= entry.text or #data.bytes[i] ~= entry.codesize or entry.codeoffset ~= offset then
			record.consistent = false
		end
		for b = 1, entry.codesize do
			if buffer.readu8(data.code, entry.codeoffset + b - 1) ~= data.bytes[i][b] then
				record.consistent = false
			end
		end
		offset += entry.codesize
	end
	if buffer.len(data.code) ~= offset or data.level ~= record.level then
		record.consistent = false
	end
	-- every event: its own entry first in its pathway, marked as the event, and
	-- the pathway the very entries of `entries` (no poison here: all surfaced)
	for _, event in data.events do
		local first = event.pathway[1]
		if not rawequal(first, event.entry) or not event.entry.event or event.entry.seq ~= event.seq
			or not rawequal(data.entries[event.index], event.entry) then
			record.consistent = false
		end
		for _, step in event.pathway do
			if step.status ~= "surfaced" then
				record.consistent = false
			end
		end
		record.steps += #event.pathway
	end
end

local function onL2(context, data)
	audit(L2, data)
end

local function onL1(context, data)
	audit(L1, data)
	if context.event ~= "symbolic" or context.kind ~= "symbolic" or context.id ~= 1 then
		L1.consistent = false
	end
	if symbolic.levels() == 1 then
		for _, event in data.events do
			local entry = event.entry
			-- the vwrite storing L2's register file into L1's context, R[2] := {}:
			-- the container, the key, and the value about to be stored
			if entry.kind == "vwrite" and entry.key == 2 and type(entry.object) == "table" and type(entry.rawvalue) == "table" then
				print("[levels] L2's register file, in L1's vwrite", entry.vreg, "stored yet:", entry.object[2] ~= nil)
				symbolic.vcontext(2, { "container", entry.rawvalue, name = "S" })
				print("[levels] L2 callback was", symbolic.csymcb(2, onL2))
			end
		end
	end
end

symbolic.vcontext(1, { ["local"] = "R", proto = { name = "vm1" }, name = "R" })
print("[levels] L1 callback was", symbolic.csymcb(1, onL1))
symbolic.vpc(1, { ["local"] = "ip", proto = { name = "vm1" } })
symbolic.accelerate(1, true)
print("[levels] at the start", symbolic.levels())
-- one past the deepest level makes the next; a level is named first
print("[levels] skip", pcall(symbolic.vcontext, 3, {}))
print("[levels] missing", pcall(symbolic.stats, 2))
print("[levels] unnamed", pcall(symbolic.stats))
print("[levels] bad callback", pcall(symbolic.csymcb, 1, 5))
print("[levels] no level", pcall(symbolic.csymcb, 2, print))

local function summary(level)
	local counts, contexts = {}, {}
	for _, entry in symbolic.symbolized(level) do
		local info = entry[1]
		counts[info.kind] = (counts[info.kind] or 0) + 1
		if info.vreg then
			contexts[string.match(info.vreg, "^[%a_]+") or info.vreg] = true
		end
	end
	local names = {}
	for name in contexts do
		table.insert(names, name)
	end
	table.sort(names)
	print(string.format("[L%d] vread=%d vwrite=%d jcc=%d call=%d contexts=%s", level, counts.vread or 0,
		counts.vwrite or 0, counts.jcc or 0, counts.call or 0, table.concat(names, ",")))
end

xdebug.connect("monitor", function(context)
	if context.protected == false then
		print("[levels] at the end", symbolic.levels())
		for level = 1, symbolic.levels() do
			summary(level)
		end
		for _, record in { L1, L2 } do
			local made = symbolic.stats(record.level).symbolized
			-- paths: every entry the level surfaced is on exactly one event's pathway
			print(string.format("[cb L%d] called=%s all=%s paths=%s continuous=%s consistent=%s", record.level,
				tostring(record.calls > 0), tostring(record.count == made), tostring(record.steps == made),
				tostring(record.continuous), tostring(record.consistent)))
		end
		-- real mode is a level's own
		local was = symbolic.vmexit(2)
		print("[real]", was, symbolic.stats(1).realmode, symbolic.stats(2).realmode, symbolic.vmenter(2))
		writefile("level1.lua", symbolic.decompile(1)[1])
		writefile("level2.lua", symbolic.decompile(2)[1])
	end
	context.resume()
end, "error")
