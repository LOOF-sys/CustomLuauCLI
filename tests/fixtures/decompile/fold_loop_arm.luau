-- Decompiler regression (tests/decompile_semantics_runtime.cmake): expression
-- recovery folded a definition into its one read in the rest of the block,
-- dropping the write a read AFTER the block still needed.
-- This case: a value written in one loop arm and read in the other.
local function f(g, y)
	local e = tostring(g)
	for i = 1, 2 do
		if i == 1 then
			e = y[i]
			print(e)
		else
			print(e)
		end
	end
	return e
end
print(f(true, {10, 20}))
