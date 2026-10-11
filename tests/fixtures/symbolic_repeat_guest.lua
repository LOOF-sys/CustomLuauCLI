-- Guest for tests/symbolic_repeat_runtime.cmake: a FLAT register VM. Its
-- virtual CALL only pushes the return pc and moves the pc -- there is no Luau
-- call per virtual call and no depth -- so the decompiler can only find the
-- function, and the loop, by the blocks repeating in the log.
local function vm(code, consts)
	local R = {}
	local returns = {}
	local ip = 1
	while true do
		local ins = code[ip]
		local op = ins[1]
		if op == 1 then
			R[ins[2]] = consts[ins[3]] -- LOADK
		elseif op == 2 then
			R[ins[2]] = R[ins[3]] + R[ins[4]] -- ADD
		elseif op == 3 then
			R[ins[2]] = R[ins[3]] * R[ins[4]] -- MUL
		elseif op == 4 then
			R[ins[2]] = R[ins[3]] - R[ins[4]] -- SUB
		elseif op == 5 then
			if R[ins[2]] < R[ins[3]] then -- JLT
				ip = ins[4] - 1
			end
		elseif op == 6 then
			returns[#returns + 1] = ip -- CALL: the pc moves, nothing else
			ip = ins[2] - 1
		elseif op == 7 then
			ip = returns[#returns] -- RET
			returns[#returns] = nil
		elseif op == 8 then
			print("out", R[ins[2]]) -- PRINT
		elseif op == 9 then
			return R[ins[2]] -- HALT
		end
		ip = ip + 1
	end
end

print("result", vm({
	{ 1, 1, 1 }, -- 1: R1 = 3
	{ 1, 2, 2 }, -- 2: R2 = 4
	{ 5, 2, 1, 99 }, -- 3: if R2 < R1 goto 99 (falls through: a jcc right before the call)
	{ 6, 40 }, -- 4: call F
	{ 8, 10 }, -- 5: print R10
	{ 1, 1, 3 }, -- 6: R1 = 5
	{ 1, 2, 4 }, -- 7: R2 = 6
	{ 5, 2, 1, 99 }, -- 8: if R2 < R1 goto 99 (falls through)
	{ 6, 40 }, -- 9: call F
	{ 3, 9, 10, 10 }, -- 10: R9 = R10 * R10
	{ 6, 40 }, -- 11: call F
	{ 6, 40 }, -- 12: call F, back to back: no jcc between, not a loop
	{ 8, 3 }, -- 13: print R3
	{ 1, 11, 5 }, -- 14: R11 = 0
	{ 1, 12, 7 }, -- 15: R12 = 3
	{ 1, 13, 6 }, -- 16: R13 = 1
	{ 3, 8, 13, 12 }, -- 17: R8 = R13 * R12  (the loop: one block a turn,
	{ 2, 9, 8, 11 }, -- 18: R9 = R8 + R11     split by the jcc at 23)
	{ 4, 8, 9, 13 }, -- 19: R8 = R9 - R13
	{ 3, 9, 8, 8 }, -- 20: R9 = R8 * R8
	{ 2, 8, 9, 12 }, -- 21: R8 = R9 + R12
	{ 2, 11, 11, 13 }, -- 22: R11 = R11 + R13
	{ 5, 11, 12, 17 }, -- 23: if R11 < R12 goto 17
	{ 8, 8 }, -- 24: print R8
	{ 9, 8 }, -- 25: halt R8
	{}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, -- 26..39
	{ 2, 3, 1, 2 }, -- 40: F: R3 = R1 + R2
	{ 3, 4, 3, 3 }, -- 41: R4 = R3 * R3
	{ 4, 5, 4, 1 }, -- 42: R5 = R4 - R1
	{ 2, 6, 5, 2 }, -- 43: R6 = R5 + R2
	{ 3, 7, 6, 3 }, -- 44: R7 = R6 * R3
	{ 2, 10, 7, 5 }, -- 45: R10 = R7 + R5
	{ 7 }, -- 46: return
}, { 3, 4, 5, 6, 0, 1, 3 }))
