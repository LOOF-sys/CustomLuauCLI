-- Guest for tests/symbolic_spill_runtime.cmake: one vwrite whose history is a
-- 30000-step chain (acc, and the loop index it reads), far past a small
-- memory budget. Functions live in a table so -O2 cannot inline them.
local Vm = {}

function Vm.run(V)
	local acc = 0
	for i = 1, 30000 do
		acc = acc + i % 7
	end
	V[2] = V[1] + acc
	print("done", acc)
end

Vm.run({ 5 })
