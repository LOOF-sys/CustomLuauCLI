-- Guest for tests/symbolic_realmode_runtime.cmake: a toy register VM that
-- leaves virtual operation twice -- into Native.mix, code that is not
-- virtualized, for a whole call; and inside Native.steps between two marker
-- calls the setup turns into symbolic.vmexit(1) and symbolic.vmenter(1).
-- Everything is reached through tables so -O2 inlines none of it.
Native = {}
Marks = {}

function Marks.exit() end
function Marks.enter() end

function Native.mix(x)
	local a = x * 3
	local b = a + 7
	local t = { b }
	t[2] = a
	return t[1] + t[2]
end

-- Writes its result straight into the VM's register file: a vwrite, whose
-- walk back must stop at a[2].
function Native.steps(R, dest, x)
	local a = x * 3 -- a[0]: symbolic operation
	Marks.exit()
	a = a + 1 -- a[1]: real mode
	a = a * 2 -- a[2]: real mode
	Marks.enter()
	a = a - 5 -- a[3]: symbolic again; it reads a[2], which leads nowhere
	R[dest] = a
end

local function vm(code, consts)
	local R = {}
	local ip = 1
	while true do
		local ins = code[ip]
		local op = ins[1]
		if op == 1 then
			R[ins[2]] = consts[ins[3]]
		elseif op == 2 then
			R[ins[2]] = R[ins[3]] + R[ins[4]]
		elseif op == 7 then
			return R[ins[2]]
		elseif op == 10 then
			R[ins[2]] = Native.mix(R[ins[3]])
		elseif op == 11 then
			Native.steps(R, ins[2], R[ins[3]])
		end
		ip = ip + 1
	end
end

print("result", vm({
	{ 1, 1, 1 }, -- R1 = 5
	{ 2, 2, 1, 1 }, -- R2 = R1 + R1
	{ 10, 3, 2 }, -- R3 = mix(R2)       67
	{ 11, 4, 1 }, -- R4 = steps(R1)     27
	{ 2, 5, 3, 4 }, -- R5 = R3 + R4
	{ 7, 5 },
}, { 5 }))
