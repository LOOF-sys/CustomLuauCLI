-- tests/symbolic_budgets_runtime.cmake, history: one value that lives for the
-- whole run, so every step that fed it is live history -- far more than the
-- budget, which must go to disk instead of staying in memory.
local acc = 0
for i = 1, 400000 do
	acc = acc + (i % 7)
end
print("acc", acc)
