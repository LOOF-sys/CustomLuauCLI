--!nolint
-- Target for the --capture-sample regression test: a dispatcher loop, which is
-- the shape the sampler exists to profile. The loop back edge is where the VM
-- raises interrupts, so samples land inside it.

local registers = table.create(8, 0)
local program = {}
for index = 1, 300 do
    program[index] = { index % 4, index, (index * 7) % 251 }
end

local pc = 1
local accumulator = 0
while pc <= #program do
    local instruction = program[pc]
    local op, a, b = instruction[1], instruction[2], instruction[3]
    if op == 0 then registers[1] = a + b
    elseif op == 1 then registers[2] = bit32.bxor(a, b)
    else registers[3] = b end
    accumulator = accumulator + registers[1] + registers[2] + registers[3]
    pc = pc + 1
end
print("sampler-target-ok", accumulator)
