--!nolint
-- Dumps every global name the host exposes, for the documentation-coverage
-- check in globals_documented_runtime.cmake.
--
-- *** pairs(getfenv(0)) IS NOT ENOUGH. *** The globals table is deliberately
-- emptied: names live in genv/renv behind __index, so a raw iteration sees
-- three entries and would make this test pass vacuously. The chain has to be
-- walked, and getgenv()/getrenv() collected too.
local seen, names = {}, {}
local function collect(t, depth)
    if type(t) ~= "table" or depth > 6 or seen[t] then return end
    seen[t] = true
    for key, value in pairs(t) do
        if type(key) == "string" then names[key] = type(value) end
    end
    local meta = getmetatable(t)
    if type(meta) == "table" and type(rawget(meta, "__index")) == "table" then
        collect(rawget(meta, "__index"), depth + 1)
    end
end

collect(getfenv(0), 0)
if getgenv then collect(getgenv(), 0) end
if getrenv then collect(getrenv(), 0) end

local sorted = {}
for key in pairs(names) do table.insert(sorted, key) end
table.sort(sorted)
for _, key in ipairs(sorted) do print("GLOBAL " .. key) end
print("GLOBAL-COUNT " .. #sorted)
