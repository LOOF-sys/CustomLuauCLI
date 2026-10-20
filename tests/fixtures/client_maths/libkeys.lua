local out = {}
for _, name in { "math", "debug", "task", "string", "table", "bit32", "buffer", "utf8", "coroutine", "os", "vector" } do
	local t = getfenv(0)[name]
	if type(t) == "table" then
		local ks = {}
		for k, v in pairs(t) do ks[#ks + 1] = tostring(k) end
		out[#out + 1] = "LIB| " .. name .. " " .. #ks .. " " .. table.concat(ks, ",")
	else
		out[#out + 1] = "LIB| " .. name .. " " .. type(t)
	end
end
local g = {}
for k in pairs(getfenv(0)) do g[#g + 1] = tostring(k) end
out[#out + 1] = "LIB| env " .. #g .. " " .. table.concat(g, ",")
print(table.concat(out, string.char(10)))
