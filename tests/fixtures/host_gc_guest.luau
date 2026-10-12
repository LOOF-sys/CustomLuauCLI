-- tests/host_gc_runtime.cmake: a register VM whose every iteration is a vwrite
-- (so one csymcb call) and allocates nothing, so the guest's collector never
-- runs; and one unreferenced table of the guest's, held weakly, that only the
-- guest's own collector may free.
local weak = setmetatable({}, { __mode = "k" })
weak[{}] = true
local Vm = {}
function Vm.run(n)
	local R = { 0, 1 }
	for i = 1, n do
		R[1] = R[1] + R[2]
	end
	return R[1]
end
local result = Vm.run(40000)
local left = 0
for _ in weak do
	left += 1
end
print("guest", result, left)
