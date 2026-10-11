-- Decompiler regression (tests/decompile_semantics_runtime.cmake): expression
-- recovery folded a definition into its one read in the rest of the block,
-- dropping the write a read AFTER the block still needed.
-- This case: an indexed value assigned in an if arm and returned.
local function f(g, e, b)
	if g then
		e = g.x
		b = e / 2
	end
	return e, b
end
print(f({x = 10}, 1, 2))
