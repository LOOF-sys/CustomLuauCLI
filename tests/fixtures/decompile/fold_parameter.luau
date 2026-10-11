-- Decompiler regression (tests/decompile_semantics_runtime.cmake): expression
-- recovery folded a definition into its one read in the rest of the block,
-- dropping the write a read AFTER the block still needed.
-- This case: a parameter reassigned in an if arm and returned.
local function f(g, e)
	if g then
		e = g()
		print(e + 1)
	end
	return e
end
print(f(function() return 10 end, 1))
