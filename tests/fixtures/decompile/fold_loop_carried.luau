-- Decompiler regression (tests/decompile_semantics_runtime.cmake): expression
-- recovery folded a definition into its one read in the rest of the block,
-- dropping the write a read AFTER the block still needed.
-- This case: a value carried round a loop to the next trip.
local function f(t, B, q)
	local G, b
	for W = 50, 91, 41 do
		if W == 50 then
			G = t[1]
			b = #G
		elseif W == 91 then
			if B then
				G[b + 1] = q
			end
		end
	end
	return G
end
print(#f({{1, 2}}, true, 5))
