-- Guest for tests/symbolic_api_runtime.cmake. Each function exercises one
-- part of the symbolic API; the setup registers its context by local name.
--
-- The functions live in a table and are called through it: at -O2 (the
-- default, as on Roblox) Luau INLINES a small local function into its caller,
-- and an inlined function's own prototype never runs -- no fingerprint, name
-- or register rule naming it would ever match.
local Vm = {}

-- A buffer as the register file, plus a second buffer with one registered range.
function Vm.bufferVm(mem, scratch)
	buffer.writeu32(mem, 0, 41)
	local x = buffer.readu32(mem, 0)
	buffer.writeu32(mem, 4, x + 1)
	buffer.writeu8(scratch, 3, 7) -- inside the registered range [2, 6)
	buffer.writeu8(scratch, 9, 9) -- outside it
	return buffer.readu32(mem, 4)
end

-- One table slot registered as a vreg, then moved to another slot.
function Vm.slotVm(t)
	t.a = 5
	local before = t.a * 2 -- read of the vreg at t.a
	t.b = before
	local after = t.b + 1 -- after vregs_update, t.b is the vreg
	return after
end

-- A register registered as a vreg: every read and write of it is an event.
function Vm.registerVm(seed)
	local acc = seed
	acc = acc + 3
	acc = acc * 2
	return acc
end

-- Branches for jcc events, symbolic.jcc from a handler, and symbolize().
function Vm.branchVm(R)
	local out = 0
	if R[1] > 10 then -- taken in the real run
		out = R[1] - 10
	else
		out = R[1] + 100 -- only reachable speculatively
	end
	local marker = out * 1 -- the handler symbolizes this MUL
	return out + marker
end

local mem = buffer.create(16)
local scratch = buffer.create(16)
print("buffer", Vm.bufferVm(mem, scratch))
print("slot", Vm.slotVm({}))
print("register", Vm.registerVm(4))
print("branch", Vm.branchVm({ 15 }))
