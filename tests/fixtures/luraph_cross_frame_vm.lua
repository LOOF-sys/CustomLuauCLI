-- Luraph-style call-threaded handlers communicate through table slots across
-- short-lived Lua frames instead of one long-lived IronBrew dispatch frame.
local bank = {}

local function load_callee()
    bank[0] = print
end

local function load_arguments()
    bank[1] = "luraph-vm"
    bank[2] = 20
end

local function transform_argument()
    bank[2] = bank[2] + 22
end

local function emit()
    bank[0](bank[1], bank[2])
end

load_callee()
load_arguments()
transform_argument()
emit()
