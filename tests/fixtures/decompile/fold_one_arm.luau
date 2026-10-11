-- Decompiler regression (tests/decompile_semantics_runtime.cmake): expression
-- recovery folded a definition into its one read in the rest of the block,
-- dropping the write a read AFTER the block still needed.
-- the write after the def happens in one arm only
local function f(t, c)
	local x = 0
	if t then
		x = t.v
		print("got", x * 2)
	end
	if c then
		x = 100
	end
	return x
end
print(f({ v = 4 }, false), f({ v = 4 }, true))
