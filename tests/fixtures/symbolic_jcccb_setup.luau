-- Setup for tests/symbolic_jcccb_runtime.cmake; JCC_MODE is replaced by the
-- test:
--   plain  symbolic.jcc(1, 40, -1, -1): every symbolic jump's other side, 40
--          instructions, no nesting -- the program behind the key check is cut
--   true   the same, with a callback that returns true
--   false  a callback that returns false: nothing is explored
--   table  a callback that finds the key check in what was just C-symbolized
--          (symbolic.csymlist) and returns {5000, -1, 1} for it: that side runs to
--          its end, and its own jump is explored too
--   invert the callback returns "!" for the key check: the run itself takes
--          the other side -- the program -- and neither side is explored
--   meta   (the __lt guest) "!" for every jump: a metamethod decides the
--          comparison, so it is the negated comparison that runs
local mode = "JCC_MODE"
symbolic.vcontext(1, { ["local"] = "V", proto = { name = "run" }, name = "V" })
symbolic.options(1, { returns = false })
symbolic.accelerate(1, true)

local calls = {}
local function decide(context)
	local jcc = context.jcc
	table.insert(calls, string.format("event=%s kind=%s level=%d limit=%d cb_nested_max=%d jcc_nested_max=%d explore=%s",
		context.event, context.kind, jcc.level, jcc.limit, jcc.cb_nested_max, jcc.jcc_nested_max, tostring(jcc.explore)))
	if mode == "true" then
		return true
	elseif mode == "false" then
		return false
	elseif mode == "meta" then
		return "!"
	end
	-- the last instructions C-symbolized, oldest first, from 0: was the jump
	-- on a read of the key?
	local recent = symbolic.csymlist(1, 4)
	for index = 0, #recent do
		local entry = recent[index]
		if entry and entry.extra.vreg == "V.key" then
			table.insert(calls, string.format("key check: [%d] %s", index, string.match(entry.string, "^%S+")))
			if mode == "invert" then
				return "!"
			end
			return { 5000, -1, 1 } -- {limit, cb_nested_max, jcc_nested_max}
		end
	end
	return true
end

if mode == "plain" then
	print("[jcc]", symbolic.jcc(1, 40, -1, -1))
else
	print("[jcc]", symbolic.jcc(1, 40, -1, -1, decide))
end
print("[jcc bad callback]", pcall(symbolic.jcc, 1, 40, -1, -1, -1, 5))

xdebug.connect("monitor", function(context)
	if context.protected == false then
		for _, line in calls do
			print("[callback] " .. line)
		end
		for _, x in symbolic.explored(1) do
			print(string.format("[explored] level=%d ended=%s instructions=%d", x.level, x.ended, x.instructions))
		end
		local listing = symbolic.decompile(1)[1] -- thread 1's program
		for _, word in { "\"big\"", "\"small\"", "\"done\"" } do
			print("[listing] " .. word, string.find(listing, word, 1, true) ~= nil)
		end
		print("[listing] inverted", string.find(listing, "inverted by the jcc callback", 1, true) ~= nil)
		for _, entry in symbolic.symbolized(1) do
			if entry[1].inverted then
				print("[inverted]", entry[1].kind, entry[1].taken)
			end
		end
		-- csymlist by position: the same instructions symbolized() has, from 0
		local all = symbolic.symbolized(1)
		if #all < 4 then
			print("[csymlist] fewer than 4 entries:", #all)
			context.resume()
			return
		end
		local span = symbolic.csymlist(1, { 1, 3 })
		local same = #span == 2 and span[0] ~= nil
		for index = 0, 2 do
			local entry = span[index]
			local info, text = all[index + 2][1], all[index + 2][2]
			same = same and entry ~= nil and entry.string == text and entry[2] == text and entry.extra.seq == info.seq
				and entry.address == info.address and entry[1] == entry.address and #entry.bytearray >= 4
				and entry[3] == entry.bytearray and entry[4] == entry.extra
		end
		print("[csymlist]", same, string.match(span[0].address, "^%x+$") ~= nil)
		print("[csymlist last]", #symbolic.csymlist(1, 1) == 0, symbolic.csymlist(1, 0)[0] == nil)
		print("[csymlist bad]", pcall(symbolic.csymlist, 1, { 3, 1 }))
	end
	context.resume()
end, "error")
