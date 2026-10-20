-- tests/executor_hook_security_runtime.cmake (security, 2026-10-19): what the
-- guest can do to hookfunction's bookkeeping and the debug surface around it.
-- Every check asserts the SAFE behaviour; none of them depends on memory being
-- corrupted to fail on a build without the fixes.
local failures = {}
local function check(name, ok, detail)
	if not ok then
		failures[#failures + 1] = name .. (detail and (": " .. tostring(detail)) or "")
	end
end

-- 1. A hook record is for its closure, not its address. A hooked closure the
--    guest drops is collected while its record lived on; a closure later put
--    at that address must not be "restored" to the dead one's prototype.
--    16 and 15 upvalues share the allocator's 288-byte size class.
do
	local function make16()
		local a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16 = 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16
		return function()
			return a16, a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9 + a10 + a11 + a12 + a13 + a14 + a15
		end
	end
	local function make15()
		local b1, b2, b3, b4, b5, b6, b7, b8, b9, b10, b11, b12, b13, b14, b15 = 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
		return function()
			return b1 + b2 + b3 + b4 + b5 + b6 + b7 + b8 + b9 + b10 + b11 + b12 + b13 + b14 + b15
		end
	end
	local target = make16()
	local addr = tostring(target)
	hookfunction(target, function() return 0 end)
	local probe = setmetatable({}, { __mode = "v" })
	probe[1] = target
	target = nil
	local rounds = 0
	while probe[1] ~= nil and rounds < 400 do
		for _ = 1, 20000 do
			local _ = { rounds }
		end
		rounds += 1
	end
	check("hooked target collected", probe[1] == nil)
	local victim
	local keep = {}
	for _ = 1, 300000 do
		local c = make15()
		if tostring(c) == addr then
			victim = c
			break
		end
		keep[#keep + 1] = c
	end
	-- Without a reused address this check could not tell the builds apart.
	check("address reuse observed", victim ~= nil)
	if victim then
		restorefunction(victim)
		local results = table.pack(victim())
		check("unrelated closure untouched by restorefunction", results.n == 1 and results[1] == 120,
			results.n .. " results, first " .. tostring(results[1]))
	end
end

-- 2. A coroutine suspended inside a C function that gets hooked resumes
--    through that function's continuation (it was cleared to null).
do
	local co = coroutine.create(function()
		return pcall(function()
			local got = coroutine.yield("inside pcall")
			return got * 2
		end)
	end)
	local _, first = coroutine.resume(co)
	check("coroutine parked inside pcall", first == "inside pcall")
	local old
	old = hookfunction(pcall, function(...)
		return old(...)
	end)
	local resumed, ok, value = coroutine.resume(co, 21)
	check("suspended pcall frame resumes after pcall is hooked", resumed and ok and value == 42,
		tostring(resumed) .. " " .. tostring(ok) .. " " .. tostring(value))
	check("hooked pcall still works", select(2, pcall(function() return 7 end)) == 7)
	restorefunction(pcall)
	local co2 = coroutine.create(function()
		return pcall(function()
			return coroutine.yield(1) + 1
		end)
	end)
	coroutine.resume(co2)
	local resumed2, ok2, value2 = coroutine.resume(co2, 4)
	check("restored pcall yields as before", resumed2 and ok2 and value2 == 5,
		tostring(resumed2) .. " " .. tostring(ok2) .. " " .. tostring(value2))
end

-- 3. debug.setconstant keeps a constant's type (the VM trusts it unchecked).
--    Functions are called through a table: a small local function is inlined
--    at -O2, and the caller would answer from its own copy of the constant.
local T = {}
do
	T.greet = function()
		return "hello"
	end
	local greet = T.greet
	local index
	for i, v in pairs(debug.getconstants(greet)) do
		if v == "hello" then
			index = i
		end
	end
	check("string constant found", index ~= nil)
	if index then
		check("string -> string accepted", pcall(debug.setconstant, greet, index, "bye") and T.greet() == "bye")
		check("string -> number refused", not pcall(debug.setconstant, greet, index, 12345))
		check("constant unchanged by the refused write", T.greet() == "bye")
	end
	T.outer = function()
		return function()
			return 1
		end
	end
	local outer = T.outer
	local fnIndex
	for i, v in pairs(debug.getconstants(outer)) do
		if type(v) == "function" then
			fnIndex = i
		end
	end
	if fnIndex then
		check("function constant refused", not pcall(debug.setconstant, outer, fnIndex, outer))
		check("function constant still works", T.outer()() == 1)
	end
end

-- 4. debug.setstack writes only a Lua frame: not table.sort's C frame, whose
--    table it reads back unchecked. (Writing the same table back: on a build
--    without the fix the write is simply accepted.)
do
	local list = { 3, 1, 2 }
	local accepted
	table.sort(list, function(a, b)
		if accepted == nil then
			accepted = pcall(debug.setstack, table.sort, 1, list)
		end
		return a < b
	end)
	check("setstack into a C frame refused", accepted == false, accepted)
	check("sort intact", list[1] == 1 and list[2] == 2 and list[3] == 3)
	-- called through a table: a small local function is inlined at -O2 and
	-- would have no frame of its own
	local holder = {}
	holder.frame = function()
		local x = 1
		debug.setstack(holder.frame, 1, 77)
		return x
	end
	check("setstack into a Lua frame still works", holder.frame() == 77)
end

-- 5. debug.setupvalue refuses a C function (it reads its upvalues unchecked).
do
	local wrapped = coroutine.wrap(function() end)
	local current = debug.getupvalue(wrapped, 1)
	check("setupvalue on a C function refused", not pcall(debug.setupvalue, wrapped, 1, current))
	local n = 1
	n += 0 -- assigned, so captured by reference rather than folded
	T.counter = function()
		return n
	end
	check("setupvalue on a Lua function still works", pcall(debug.setupvalue, T.counter, 1, 9) and T.counter() == 9)
end

-- 6. debug.getregistry() edits do not overwrite the host's own entries. The
--    executor's own state pointer used to sit under this key.
do
	local reg = debug.getregistry()
	reg.__customluau_executor_owner = {}
	debug.getregistry() -- carries the edit through, as the view does
	T.twice = function(x)
		return x * 2
	end
	hookfunction(T.twice, function(x)
		return x * 3
	end)
	local ok, value = pcall(T.twice, 5)
	check("hook dispatch survives a registry edit", ok and value == 15, tostring(ok) .. " " .. tostring(value))
end

-- 7. setrawmetatable gives no userdata a host type's metatable (the host tells
--    its userdata apart by metatable and reads the payload as that type).
do
	local instanceMeta = getrawmetatable(game)
	check("game has a metatable", type(instanceMeta) == "table")
	check("newproxy cannot become an Instance", not pcall(setrawmetatable, newproxy(), instanceMeta))
	-- a CFrame is a host box userdata here (a Vector3 is a native vector, which
	-- the host never reads as a box)
	check("a CFrame box cannot become an Instance", not pcall(setrawmetatable, CFrame.new(1, 2, 3), instanceMeta))
	check("an Instance keeps its own metatable", pcall(setrawmetatable, game, instanceMeta))
	check("a guest metatable on a proxy still works", pcall(setrawmetatable, newproxy(), {}))
	local t = setrawmetatable({}, { __index = function() return 5 end })
	check("setrawmetatable on a table still works", t.anything == 5)
end

if #failures == 0 then
	print("executor-hook-security-ok")
else
	print(table.concat(failures, "\n"))
end
