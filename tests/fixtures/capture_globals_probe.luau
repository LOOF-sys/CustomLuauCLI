--!nolint
-- Counts every reachable global name. Used twice by
-- custom-luau-capture-globals-runtime: once plain, once per capture flag, to
-- prove which flags are visible to a guest and which are not.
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
local n = 0
for _ in pairs(names) do n = n + 1 end
print("GLOBAL-COUNT " .. n)
