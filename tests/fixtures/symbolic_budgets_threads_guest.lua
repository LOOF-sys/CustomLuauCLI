-- tests/symbolic_budgets_runtime.cmake, the output: three coroutines take
-- turns writing the global OUT (a vwrite: the setup declares it), a thousand
-- writes a turn, so their entries -- about 420,000 -- are interleaved in the
-- output, and each thread's program is told apart by its own constants.
local function worker(id, n)
	for i = 1, n do
		OUT = id * 1000000 + i * 3 + (i % 5)
		if i % 1000 == 0 then
			coroutine.yield()
		end
	end
end

local workers = {}
for id = 1, 3 do
	workers[id] = coroutine.create(worker)
end
local first = true
local running = true
while running do
	running = false
	for id = 1, 3 do
		local co = workers[id]
		if coroutine.status(co) ~= "dead" then
			running = true
			if first then
				assert(coroutine.resume(co, id, 20000))
			else
				assert(coroutine.resume(co))
			end
		end
	end
	first = false
end
print("OUT", OUT)
