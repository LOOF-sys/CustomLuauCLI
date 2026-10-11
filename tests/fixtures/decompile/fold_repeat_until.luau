-- Decompiler regression (tests/decompile_semantics_runtime.cmake): expression
-- recovery folded a definition into its one read in the rest of the block,
-- dropping the write a read AFTER the block still needed.
-- the until condition reads the value defined in the body
local function f(t)
	local x
	local n = 0
	repeat
		n += 1
		x = t[n].v
		print("step", x + 0)
	until x > 2
	return n
end
print(f({ { v = 1 }, { v = 2 }, { v = 3 } }))
