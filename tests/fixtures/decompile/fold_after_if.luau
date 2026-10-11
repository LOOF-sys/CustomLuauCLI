-- Decompiler regression (tests/decompile_semantics_runtime.cmake): expression
-- recovery folded a definition into its one read in the rest of the block,
-- dropping the write a read AFTER the block still needed.
-- This case: a write in an if arm is read after the if (e = g(); b = e / 2; return e, b).
local function f(g, z, e, b)
	if z == 57 then
		e = g()
		b = e / 2
	end
	return e, b
end
print(f(function() return 10 end, 57, 1, 2))
print(f(function() return 10 end, 1, 1, 2))
