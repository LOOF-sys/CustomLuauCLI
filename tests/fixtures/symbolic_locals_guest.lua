-- Guest for tests/symbolic_repeat_runtime.cmake: the flat VM of
-- symbolic_repeat_guest.lua running a program that fills 200 registers and
-- sums them. With no function to split it, the listing's top level names 201
-- registers -- more than the 200 locals a Luau function may have.
local function vm(code, consts)
	local R = {}
	local ip = 1
	while true do
		local ins = code[ip]
		local op = ins[1]
		if op == 1 then
			R[ins[2]] = consts[ins[3]] -- LOADK
		elseif op == 2 then
			R[ins[2]] = R[ins[3]] + R[ins[4]] -- ADD
		elseif op == 9 then
			return R[ins[2]] -- HALT
		end
		ip = ip + 1
	end
end

local code, consts = {}, {}
for i = 1, 200 do
	consts[i] = i
	code[#code + 1] = { 1, i, i } -- R[i] = i
end
consts[201] = 0
code[#code + 1] = { 1, 201, 201 } -- R201 = 0
for i = 1, 200 do
	code[#code + 1] = { 2, 201, 201, i } -- R201 = R201 + R[i]
end
code[#code + 1] = { 9, 201 }
print("sum", vm(code, consts))
