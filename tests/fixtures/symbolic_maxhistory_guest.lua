-- Guest for tests/symbolic_maxhistory_runtime.cmake: one accumulation 5000
-- steps long, written to OUT (declared) at the end -- a chain of history far
-- deeper than the setup's maxhistory.
local acc = 0
for i = 1, 5000 do
	acc = acc + i
end
OUT = acc
print("OUT", OUT)
