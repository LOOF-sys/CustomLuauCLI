-- Guest for tests/symbolic_jcccb_runtime.cmake, mode `meta`: a symbolic
-- comparison that only an __lt metamethod can decide, so inverting it takes
-- the negated comparison (the metamethod still runs, its answer flipped).
-- Functions live in a table so -O2 cannot inline them.
local Vm = {}
local meta = {
	__lt = function(a, b)
		return a.n < b.n
	end,
}

function Vm.run(V)
	local a, b = V.a, V.b
	if a < b then
		print("less")
	else
		print("not less")
	end
end

Vm.run({ a = setmetatable({ n = 1 }, meta), b = setmetatable({ n = 2 }, meta) })
