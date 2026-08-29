--!nolint
-- Target for the --capture-sample regression test: a dispatcher loop, which is
-- the shape the sampler exists to profile. The loop back edge is where the VM
-- raises interrupts, so samples land inside it.
--
-- The dispatcher is deliberately a CLOSURE over `pc` and `accumulator` rather
-- than straight-line code in the main chunk, because that is the shape the
-- sampler is actually pointed at: a VM interpreter keeps its guest program
-- counter in an UPVALUE and does GETUPVAL/SETUPVAL on it every dispatch. Run at
-- main-chunk scope those would be plain registers, the "u" array would never be
-- written, and the upvalue half of the record would go untested.

local registers = table.create(8, 0)
local program = {}
for index = 1, 300 do
    program[index] = { index % 4, index, (index * 7) % 251 }
end

-- Non-finite values, live in the sampled frame on purpose. "%.17g" spells these
-- -nan(ind) / inf / -inf, none of which is JSON, so a record carrying one used to
-- be unparseable -- and silently: the capture writes happily and only the reader
-- fails. Kept as upvalues AND copied into registers below so both encoders see
-- them.
local notANumber = 0 / 0
local positiveInfinity = 1 / 0
local negativeInfinity = -1 / 0

local function makeDispatcher()
    local pc = 1              -- captured below, so it is a real upvalue
    local accumulator = 0     -- ditto
    local function dispatch()
        while pc <= #program do
            local instruction = program[pc]
            local op, a, b = instruction[1], instruction[2], instruction[3]
            if op == 0 then registers[1] = a + b
            elseif op == 1 then registers[2] = bit32.bxor(a, b)
            else registers[3] = b end
            accumulator = accumulator + registers[1] + registers[2] + registers[3]
            -- hold the non-finite values in live registers of this frame
            local liveNan, livePosInf, liveNegInf =
                notANumber, positiveInfinity, negativeInfinity
            if liveNan == liveNan or livePosInf < liveNegInf then
                accumulator = accumulator + 1
            end
            pc = pc + 1
        end
        return accumulator
    end
    return dispatch
end

print("sampler-target-ok", makeDispatcher()())
