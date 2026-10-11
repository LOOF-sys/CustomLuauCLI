-- Guest for tests/symbolic_luraphshape_runtime.cmake: a toy VM with the shape
-- of Luraph 14.7, whose devirtualization needed four engine changes.
--
--   * A virtual function is a wrapper F (vararg) made by a closure factory. F
--     makes the register file, packs its varargs with a Lua helper, takes
--     getfenv(), and hands the interpreter -- an inner closure -- to pcall. It
--     returns the virtual results itself: `return unpack(stk, a, b)`.
--   * The virtual code patches its own code: PATCHOP writes an opcode it
--     computed into the opcode array, PATCHK a constant into an operand array.
--   * CALL packs what the callee returned with the same Lua helper
--     (`return select("#", ...), {...}`) and copies it in a loop on the count.
--   * A virtual function is also a metamethod (`__index = F`): the host calls
--     it, twice, from the same place.
-- The VM reaches its builtins through locals, as Luraph does through its
-- helper table: a read of the globals table is the virtual program's.
local unpack = table.unpack or unpack
local select, getfenv, pcall, setmetatable, error = select, getfenv, pcall, setmetatable, error
local H = {}
H.pack = function(...)
	return select("#", ...), { ... }
end
H.stack = function()
	return {}
end

local LOADK, GETGLOBAL, CALL, ADD, PATCHOP, PATCHK, RETURN, ARG, INDEX, NEWMETA, CLOSURE, MOVE =
	1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12

local make
make = function(proto)
	local ops, A, B, C = proto.ops, proto.a, proto.b, proto.c
	return function(...)
		local stk = H.stack()
		local pc = 1
		local count, va = H.pack(...)
		local env = getfenv()
		local ok, first, last = pcall(function()
			while true do
				local op = ops[pc]
				if op == LOADK then
					stk[A[pc]] = B[pc]
				elseif op == ARG then
					stk[A[pc]] = va[B[pc]]
				elseif op == MOVE then
					stk[A[pc]] = stk[B[pc]]
				elseif op == GETGLOBAL then
					stk[A[pc]] = env[B[pc]]
				elseif op == ADD then
					stk[A[pc]] = stk[B[pc]] + stk[C[pc]]
				elseif op == CALL then
					local base = A[pc]
					local n, results = H.pack(stk[base](unpack(stk, base + 1, base + B[pc])))
					for i = 1, n do
						if i <= C[pc] then
							stk[base + i - 1] = results[i]
						end
					end
				elseif op == PATCHOP then
					ops[B[pc]] = stk[A[pc]]
				elseif op == PATCHK then
					B[C[pc]] = stk[A[pc]]
				elseif op == INDEX then
					stk[A[pc]] = stk[B[pc]][C[pc]]
				elseif op == NEWMETA then
					stk[A[pc]] = setmetatable({}, { __index = stk[B[pc]] })
				elseif op == CLOSURE then
					stk[A[pc]] = make(B[pc])
				elseif op == RETURN then
					return A[pc], B[pc]
				end
				pc += 1
			end
		end)
		if not ok then
			error(first, 0)
		end
		return unpack(stk, first, last)
	end
end

local function assemble(list)
	local proto = { ops = {}, a = {}, b = {}, c = {} }
	for i, ins in list do
		proto.ops[i], proto.a[i], proto.b[i], proto.c[i] = ins[1], ins[2], ins[3], ins[4]
	end
	return proto
end

-- double(_, k): returns k + k (called as __index(t, k))
local double = assemble({
	{ ARG, 1, 2 },
	{ ADD, 2, 1, 1 },
	{ RETURN, 2, 2 },
})

local main = assemble({
	{ LOADK, 1, 0 }, -- 1   r1 = 0
	{ LOADK, 2, 1 }, -- 2   r2 = 1
	{ ADD, 3, 1, 2 }, -- 3   r3 = r1 + r2: 1, LOADK's opcode
	{ PATCHOP, 3, 6 }, -- 4   ops[6] = r3: instruction 6 becomes the LOADK the program computed
	{ LOADK, 4, 40 }, -- 5   r4 = 40
	{ 0, 5, 2 }, -- 6   (patched to LOADK) r5 = 2
	{ ADD, 6, 4, 5 }, -- 7   r6 = r4 + r5: 42
	{ PATCHK, 6, 0, 10 }, -- 8   B[10] = r6: instruction 10's constant is the 42 the program computed
	{ GETGLOBAL, 7, "print" }, -- 9   r7 = print
	{ LOADK, 8, 0 }, -- 10  r8 = (patched) 42
	{ CALL, 7, 1, 0 }, -- 11  print(r8)
	{ GETGLOBAL, 9, "tostring" }, -- 12  r9 = tostring
	{ LOADK, 10, 7 }, -- 13  r10 = 7
	{ CALL, 9, 1, 1 }, -- 14  r9 = tostring(r10)
	{ GETGLOBAL, 11, "print" }, -- 15  r11 = print
	{ MOVE, 12, 9 }, -- 16  r12 = r9
	{ CALL, 11, 1, 0 }, -- 17  print(r12)
	{ CLOSURE, 13, double }, -- 18  r13 = double
	{ NEWMETA, 14, 13 }, -- 19  r14 = setmetatable({}, { __index = r13 })
	{ INDEX, 15, 14, 4 }, -- 20  r15 = r14[4]: double through the host
	{ INDEX, 16, 14, 5 }, -- 21  r16 = r14[5]: again, from the same place
	{ RETURN, 15, 16 }, -- 22  return r15, r16
})

print("returned", make(main)())
