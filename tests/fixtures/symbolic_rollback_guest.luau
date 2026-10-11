-- Guest for tests/symbolic_rollback_runtime.cmake.
--
-- `machine` reads its decisions out of V, which the setup registers as virtual
-- context, so every branch on them is a symbolic jcc and symbolic.jcc explores
-- the side the run does not take. Each untaken side mutates a different kind
-- of state -- table contents and LAYOUT (#t borders and iteration order depend
-- on it), globals, open and closed upvalues, buffers, metatables, closures
-- capturing locals, the RNG, the scheduler -- and the trace printed at the end
-- must be byte-identical to a run with no debugger at all.

math.randomseed(1234) -- speculation must not advance it
local shared = { 1, 2, 3, nil, 5 }
local hashy = { a = 1, b = 2 }
local buf = buffer.create(8)
local moved = { 10, 20, 30 }
local closedCounter = 0
local function bumpClosed()
	closedCounter += 1
	return closedCounter
end
gcount = 0
local log = {}

local function describe(t)
	local keys = {}
	for k, v in pairs(t) do
		table.insert(keys, tostring(k) .. "=" .. tostring(v))
	end
	table.sort(keys)
	return "#" .. #t .. "{" .. table.concat(keys, ",") .. "}"
end

local function machine(V)
	local openLocal = 10
	local captured = function()
		return openLocal
	end
	for step = 1, #V do
		local decision = V[step]
		if decision == 1 then
			-- untaken in the real run (V holds no 1): grows and reshapes tables
			for i = 6, 40 do
				shared[i] = i
			end
			shared[4] = 4
			hashy.c = 3
			hashy.a = nil
			for i = 1, 30 do
				hashy["k" .. i] = i
			end
			table.insert(shared, 1, "front")
			table.sort(log)
			-- an explicit nil destination means "the source": the write lands in
			-- argument 1, which a rule keyed on argument 5 failed to save. The
			-- only write to `moved`, so nothing else saves it first.
			table.move(moved, 1, 3, 2, nil)
		elseif decision == 2 then
			gcount = 99
			newGlobal = "should not exist"
			openLocal = 77
			bumpClosed()
			buffer.writeu32(buf, 0, 0xdeadbeef)
			setmetatable(hashy, { __index = function() return "meta" end })
		elseif decision == 3 then
			local made = {}
			for i = 1, 5 do
				local copy = i
				made[i] = function()
					copy += 1
					return copy
				end
			end
			print("speculative print must never appear")
			math.random(1, 100)
			coroutine.wrap(function() gcount = -1 end)()
			task.spawn(function() gcount = -2 end)
			shared = { "replaced" }
		elseif decision == 4 then
			local t = nil
			t.field = 1 -- errors: the path ends here
		else
			-- the side the real run takes
			table.insert(log, "step" .. step .. ":" .. tostring(decision))
		end
		if decision > 100 then
			-- never true: its untaken side is the real one, its taken side writes
			closedCounter = closedCounter + 1000
			shared[1] = "taken-side"
		end
	end
	return captured()
end

local result = machine({ 7, 8, 9, 10, 11 })
print("result", result)
print("shared", describe(shared))
print("hashy", describe(hashy), getmetatable(hashy))
print("closed", closedCounter, "global", gcount, newGlobal)
print("buffer", buffer.readu32(buf, 0))
print("moved", describe(moved))
print("log", table.concat(log, " "))
print("random", math.random(1, 1000000))
