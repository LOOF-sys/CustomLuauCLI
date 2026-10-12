-- tests/symbolic_reuse_runtime.cmake: thousands of short-lived tables, each
-- made with a concrete value in it that is read back into the context -- so
-- each vwrite's walk reaches the write of the table's slot. The collector
-- frees the tables and the allocator puts new ones where they were.
local function run()
	local V = { a = 1, b = 0 }
	for i = 1, 3000 do
		local t = { i * 2, i }
		V.b = t[1] + V.a
		-- garbage, so the collector runs and addresses are reused
		for _ = 1, 8 do
			local junk = table.create(64, i)
			junk[1] = junk
		end
	end
	return V.b
end

print("b", run())
