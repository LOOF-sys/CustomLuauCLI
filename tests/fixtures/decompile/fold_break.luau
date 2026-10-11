-- Decompiler regression (tests/decompile_semantics_runtime.cmake): expression
-- recovery folded a definition into its one read in the rest of the block,
-- dropping the write a read AFTER the block still needed.
-- a later write in the loop is skipped by break, so the value escapes
local function f(t, stop)
	local x = -1
	local i = 0
	while true do
		i += 1
		if t[i] then
			x = t[i].v
			print("seen", x + 1)
		end
		if i >= stop then
			break
		end
		x = 0
	end
	return x
end
print(f({ { v = 5 }, { v = 7 } }, 2))
