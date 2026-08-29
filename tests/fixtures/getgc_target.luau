--!nolint
-- Target for the getgc regression test.
--
-- getgc USED TO BE A STUB: it returned a one-element table holding _G. That is
-- the worst kind of missing feature, because it is present-but-dead -- every
-- caller that walked the result found exactly one object and concluded the heap
-- held nothing, rather than getting an error that would have named the problem.
-- The consumer of this is a deobfuscator hunting a VM interpreter closure that
-- keeps its guest program counter in an UPVALUE; the sampler's "u" array covers
-- that only while the closure is ON the stack, so getgc is the only way to reach
-- one that is merely reachable.
--
-- Every line below is printed as ONE space-separated token pair. print() with
-- multiple arguments separates them with a TAB, which silently defeats a reader
-- matching on a space.

local function tally(list)
    local counts = {}
    for _, value in ipairs(list) do
        local kind = type(value)
        counts[kind] = (counts[kind] or 0) + 1
    end
    return counts
end

local default = getgc()
local defaultCounts = tally(default)
print("getgc-count " .. #default)
print("getgc-functions " .. (defaultCounts["function"] or 0))

-- Tables are opt-in, exactly as on a real executor: the table set is much larger
-- and most callers are hunting closures.
local withTables = getgc(true)
local tableCounts = tally(withTables)
print("getgc-tables-optin " .. (tableCounts["table"] or 0))
print("getgc-tables-default " .. (defaultCounts["table"] or 0))

-- *** THE CAPABILITY THIS EXISTS FOR. *** A closure that is reachable but NOT on
-- the call stack has to be findable by identity, and its captured state has to be
-- readable once found. If either half breaks, the feature is decoration.
local sentinel = "GETGC_SENTINEL_4471"
local function holder()
    return sentinel
end

local found = false
local readBack = nil
for _, value in ipairs(getgc()) do
    if value == holder then
        found = true
        local ok, captured = pcall(debug.getupvalue, value, 1)
        if ok then
            readBack = captured
        end
        break
    end
end
print("getgc-found-closure " .. tostring(found))
print("getgc-upvalue-matches " .. tostring(readBack == sentinel))

-- Every entry must be a live value of one of the promised types. A dead object
-- handed back here would be a use-after-free the moment the sweep runs, and it
-- would most likely show up as a type outside this set.
local unexpected = 0
for _, value in ipairs(withTables) do
    local kind = type(value)
    if kind ~= "function" and kind ~= "userdata" and kind ~= "table" then
        unexpected = unexpected + 1
    end
end
print("getgc-unexpected-types " .. unexpected)

-- The walk iterates the allocator's own pages. Allocating hard and walking again
-- catches a walk that corrupts the heap or that captured a stale page list.
local ballast = {}
for index = 1, 20000 do
    ballast[index] = { index, tostring(index) }
end
local after = getgc()
local stillThere = false
for _, value in ipairs(after) do
    if value == holder then
        stillThere = true
        break
    end
end
print("getgc-after-alloc " .. #after)
print("getgc-survives-alloc " .. tostring(stillThere))
print("getgc-target-ok")
