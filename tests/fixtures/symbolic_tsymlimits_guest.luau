-- Guest for tests/symbolic_tsymlimits_runtime.cmake. V is the virtual context:
-- each read of it is a C-symbolic read, a fresh T-symbol. Line numbers matter.
local Vm = {}

function Vm.run(V)
	local a = V.a
	if a > 100 then
		local z = a + 5
		local w = z + 6
		print("path", w, a)
	end
	local b = a + 1
	local c = b + 1
	local d = c + 1
	print("d", d)
	local e = a * 2
	print("e", e)
	print("a1", a)
	print("a2", a)
	print("a3", a)
	local f = V.a
	print("f", f + 1)
	local box = {}
	box.v = f
	local g = box.v
	print("g", g + 1)
end

Vm.run({ a = 4 })
