-- Guest for tests/symbolic_poison_runtime.cmake. V is the virtual context.
-- V.decoy is junk the program routes through its context and formats; the
-- value printed first is a real computation through a scratch slot:
--   print <- y = scratch.t - 3 <- scratch.t = x * 2 <- x = a + 1 <- a = V.a
-- and the second is V.b as it is.
-- Functions live in a table so -O2 cannot inline them.
local Vm = {}

function Vm.run(V, scratch)
	local a = V.a
	for _ = 1, 3 do
		V.decoy = V.decoy + 1
		local _ = string.format("%d", V.decoy)
	end
	local x = a + 1
	scratch.t = x * 2
	local y = scratch.t - 3
	print("y", y)
	print("b", V.b)
end

Vm.run({ a = 4, b = 9, decoy = 0 }, {})
