-- Guest for tests/symbolic_pathmemory_runtime.cmake: a "VM" whose register file
-- R is a table, so its key check `R[1] == "secret"` is a symbolic jump. With
-- the wrong key the run skips the body and the setup explores it: 300,000
-- steps, once making only garbage, once keeping every table it makes (history
-- the path keeps live), once keeping 10 KB strings (Lua heap a path cannot
-- free); and 40,000 steps whose sum the path's write of R[2] walks back whole
-- (under maxhistory), through history stored to disk on the way.
local Vm = {}
function Vm.run(key, keep, steps)
	local R = { key, 0 }
	if R[1] == "secret" then
		local acc = 0
		local kept = {}
		for i = 1, steps do
			acc = acc + i * 3
			if keep == "tables" then
				kept[#kept + 1] = { i, acc }
			elseif keep == "strings" then
				kept[#kept + 1] = string.rep("x", 10000) .. i
			end
		end
		R[2] = acc
	end
	return R[2]
end
print("garbage", Vm.run("wrong", nil, 300000))
print("tables", Vm.run("wrong", "tables", 300000))
print("strings", Vm.run("wrong", "strings", 300000))
print("chain", Vm.run("wrong", nil, 40000))
