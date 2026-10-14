-- Guest for tests/symbolic_pathmemory_runtime.cmake: a "VM" whose register file
-- R is a table, so its key check `R[1] == "secret"` is a symbolic jump. With
-- the wrong key the run skips the body and the setup explores it: 300,000
-- steps, once making only garbage, once keeping every table it makes.
local Vm = {}
function Vm.run(key, keep)
	local R = { key, 0 }
	if R[1] == "secret" then
		local acc = 0
		local kept = {}
		for i = 1, 300000 do
			acc = acc + i * 3
			if keep then
				kept[#kept + 1] = { i, acc }
			end
		end
		R[2] = acc
	end
	return R[2]
end
print("garbage", Vm.run("wrong", false))
print("kept", Vm.run("wrong", true))
