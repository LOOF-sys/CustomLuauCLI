-- Decompiler regression (tests/decompile_semantics_runtime.cmake): expression
-- recovery folded a definition into its one read in the rest of the block,
-- dropping the write a read AFTER the block still needed.
-- This case: a plain local assigned in an if arm and returned.
local function f(c, g)
	local x = tostring(c)
	local y = 0
	if c then
		x = g()
		y = x / 2
	end
	return x, y
end
print(f(true, function() return 10 end))
