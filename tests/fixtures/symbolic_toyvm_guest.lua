-- A minimal register VM: R is the virtual register file, ip the virtual pc.
local function vm(code, consts, env)
	local R = {}
	local ip = 1
	while true do
		local ins = code[ip]
		local op = ins[1]
		if op == 1 then
			R[ins[2]] = consts[ins[3]] -- LOADK
		elseif op == 2 then
			R[ins[2]] = R[ins[3]] + R[ins[4]] -- ADD
		elseif op == 3 then
			R[ins[2]] = env[consts[ins[3]]] -- GETGLOBAL
		elseif op == 4 then
			R[ins[2]](R[ins[3]]) -- CALL 1 arg
		elseif op == 5 then
			if R[ins[2]] < R[ins[3]] then -- JLT
				ip = ins[4] - 1
			end
		elseif op == 6 then
			R[ins[2]] = R[ins[3]] .. R[ins[4]] -- CONCAT
		elseif op == 7 then
			return R[ins[2]]
		end
		ip = ip + 1
	end
end

local result = vm({
	{ 1, 1, 1 }, -- R1 = 10
	{ 1, 2, 2 }, -- R2 = 20
	{ 2, 3, 1, 2 }, -- R3 = R1 + R2
	{ 3, 4, 3 }, -- R4 = print
	{ 4, 4, 3 }, -- print(R3)
	{ 5, 2, 1, 9 }, -- if R2 < R1 goto 9
	{ 1, 5, 4 }, -- R5 = "small"
	{ 4, 4, 5 }, -- print(R5)
	{ 1, 6, 5 }, -- R6 = "-end"
	{ 6, 7, 3, 6 }, -- R7 = R3 .. R6
	{ 7, 7 }, -- return R7
}, { 10, 20, "print", "small", "-end" }, getfenv())
print("result", result)
