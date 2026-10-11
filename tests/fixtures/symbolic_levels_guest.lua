-- Guest for tests/symbolic_levels_runtime.cmake: a VM inside a VM.
--
-- L1 is a register VM (vm1: R its register file, ip its pc). Its program is
-- itself an interpreter -- L2 -- whose register file S is a table held in L1's
-- R[2], whose bytecode is a flat table of numbers held in R[1], and whose pc
-- is R[3]. So every L2 operation is a run of L1 instructions, and every L1
-- instruction a run of Luau ones.
local Vm = {}

-- L1's code, from an assembler with labels.
local function assemble(lines)
	local labels, code = {}, {}
	for _, line in lines do
		if type(line) == "string" then
			labels[line] = #code + 1
		else
			table.insert(code, line)
		end
	end
	for _, ins in code do
		for i = 2, 4 do
			if type(ins[i]) == "string" then
				ins[i] = labels[ins[i]]
			end
		end
	end
	return code
end

function Vm.vm1(code, K)
	local R = {}
	local ip = 1
	while true do
		local ins = code[ip]
		local op = ins[1]
		ip = ip + 1
		if op == 1 then
			R[ins[2]] = K[ins[3]] -- LOADK
		elseif op == 2 then
			R[ins[2]] = R[ins[3]] -- MOVE
		elseif op == 3 then
			R[ins[2]] = R[ins[3]][R[ins[4]]] -- GETT
		elseif op == 4 then
			R[ins[2]][R[ins[3]]] = R[ins[4]] -- SETT
		elseif op == 5 then
			R[ins[2]] = R[ins[3]] + R[ins[4]] -- ADD
		elseif op == 7 then
			R[ins[2]] = R[ins[3]] * R[ins[4]] -- MUL
		elseif op == 8 then
			ip = ins[2] -- JMP
		elseif op == 9 then
			if R[ins[2]] == R[ins[3]] then -- JEQ
				ip = ins[4]
			end
		elseif op == 10 then
			if R[ins[2]] < R[ins[3]] then -- JLT
				ip = ins[4]
			end
		elseif op == 11 then
			R[ins[2]](R[ins[3]]) -- CALL with one argument
		elseif op == 13 then
			R[ins[2]] = {} -- NEWT
		else
			return -- RET
		end
	end
end

-- L2's program, four numbers an instruction: op, a, b, c.
--   1 LOADI S[a] = b     2 ADD S[a] = S[b] + S[c]   3 MUL S[a] = S[b] * S[c]
--   4 PRINT print(S[a])  5 JLT if S[a] < S[b] then go to instruction c
--   6 HALT
local function at(instruction)
	return (instruction - 1) * 4 + 1
end
local program = {
	1, 1, 5, 0, -- 1: S1 = 5
	1, 2, 7, 0, -- 2: S2 = 7
	2, 3, 1, 2, -- 3: S3 = S1 + S2
	4, 3, 0, 0, -- 4: print(S3)
	3, 4, 3, 2, -- 5: S4 = S3 * S2
	1, 5, 100, 0, -- 6: S5 = 100
	5, 4, 5, at(9), -- 7: if S4 < S5 then go to 9
	4, 5, 0, 0, -- 8: print(S5)
	4, 4, 0, 0, -- 9: print(S4)
	6, 0, 0, 0, -- 10: HALT
}

-- The L2 interpreter, as L1 code. L1 registers: R1 the bytecode, R2 S, R3 the
-- pc, R4 the stride, R5..R7 the operand offsets, R8 print, R10 op, R12..R14
-- a, b and c, R21..R25 the opcodes it dispatches on.
local interpreter = assemble({
	{ 1, 1, 1 }, -- R1 = program
	{ 13, 2 }, -- R2 = {}: S
	{ 1, 3, 2 }, -- R3 = 1
	{ 1, 4, 3 }, -- R4 = 4
	{ 1, 5, 2 }, -- R5 = 1
	{ 1, 6, 4 }, -- R6 = 2
	{ 1, 7, 5 }, -- R7 = 3
	{ 1, 8, 6 }, -- R8 = print
	{ 1, 21, 2 },
	{ 1, 22, 4 },
	{ 1, 23, 5 },
	{ 1, 24, 3 },
	{ 1, 25, 7 },
	"top",
	{ 3, 10, 1, 3 }, -- op = code[pc]
	{ 5, 11, 3, 5 },
	{ 3, 12, 1, 11 }, -- a
	{ 5, 11, 3, 6 },
	{ 3, 13, 1, 11 }, -- b
	{ 5, 11, 3, 7 },
	{ 3, 14, 1, 11 }, -- c
	{ 5, 3, 3, 4 }, -- pc += 4
	{ 9, 10, 21, "loadi" },
	{ 9, 10, 22, "add" },
	{ 9, 10, 23, "mul" },
	{ 9, 10, 24, "print" },
	{ 9, 10, 25, "jlt" },
	{ 12 }, -- HALT
	"loadi",
	{ 4, 2, 12, 13 }, -- S[a] = b
	{ 8, "top" },
	"add",
	{ 3, 15, 2, 13 },
	{ 3, 16, 2, 14 },
	{ 5, 17, 15, 16 },
	{ 4, 2, 12, 17 }, -- S[a] = S[b] + S[c]
	{ 8, "top" },
	"mul",
	{ 3, 15, 2, 13 },
	{ 3, 16, 2, 14 },
	{ 7, 17, 15, 16 },
	{ 4, 2, 12, 17 }, -- S[a] = S[b] * S[c]
	{ 8, "top" },
	"print",
	{ 3, 15, 2, 12 },
	{ 11, 8, 15 }, -- print(S[a])
	{ 8, "top" },
	"jlt",
	{ 3, 15, 2, 12 },
	{ 3, 16, 2, 13 },
	{ 10, 15, 16, "taken" },
	{ 8, "top" },
	"taken",
	{ 2, 3, 14 }, -- pc = c
	{ 8, "top" },
})

-- K: the bytecode, 1, 4, 2, 3, print, 5
Vm.vm1(interpreter, { program, 1, 4, 2, 3, print, 5 })
