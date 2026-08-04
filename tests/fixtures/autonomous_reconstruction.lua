local discardedConstant = 991337
local discardedTable = {
    marker = "discard-this-branch",
}

local function calculate(input)
    local useful = 4
    local captured = useful
    useful = 814229
    local discardedMath = input * discardedConstant
    local discardedRead = discardedTable.marker
    return (input + captured) * 2
end

local output = print
local answer = calculate(3)
output("autonomous-slice", answer)

local branchableLuaArgument = 24681357
local function constantLuaReturn(unused)
    return 9
end
output("lua-return-argument", constantLuaReturn(branchableLuaArgument))
