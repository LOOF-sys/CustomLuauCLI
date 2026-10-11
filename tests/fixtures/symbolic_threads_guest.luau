-- Guest for tests/symbolic_threads_runtime.cmake: 300 coroutines each enter the
-- VM (and so get an engine of their own), then die and are collected.
local Vm = {}
function Vm.run(V)
	V[2] = V[1] + 1
end

local alive = setmetatable({}, { __mode = "k" })
for i = 1, 300 do
	local co = coroutine.create(function()
		Vm.run({ i })
	end)
	coroutine.resume(co)
	alive[co] = true
end

local rounds = 0
while next(alive) ~= nil and rounds < 5000 do
	local _ = table.create(1000, 0)
	rounds += 1
end
-- the keys are cleared in the atomic step; the threads are freed by the sweep after it
for _ = 1, 2000 do
	local _ = table.create(1000, 0)
end
print("collected", next(alive) == nil)
