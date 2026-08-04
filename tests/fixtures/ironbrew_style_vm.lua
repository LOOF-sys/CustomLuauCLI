-- Small deterministic interpreter with IronBrew's essential execution shape:
-- a numeric instruction stream, table-backed virtual registers, and a
-- fetch/decode/dispatch loop. Opcode numbers and handlers are deliberately
-- local to this fixture; no generated IronBrew source is embedded here.
local instructions = {
    { 1, 0, "print" },
    { 2, 1, "vm-alpha" },
    { 2, 2, 7 },
    { 3, 0, 2 },
    { 4 },
}

local function run()
    local registers = {}
    local pc = 1

    while true do
        local instruction = instructions[pc]
        local opcode = instruction[1]

        if opcode == 1 then
            registers[instruction[2]] = getfenv()[instruction[3]]
        elseif opcode == 2 then
            registers[instruction[2]] = instruction[3]
        elseif opcode == 3 then
            local base = instruction[2]
            registers[base](registers[base + 1], registers[base + 2])
        elseif opcode == 4 then
            return
        end

        pc += 1
    end
end

run()
