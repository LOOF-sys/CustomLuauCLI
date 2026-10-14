-- Second guest for tests/symbolic_maxhistory_runtime.cmake (E9): an
-- accumulation fed by two chains -- the accumulator and the loop index, through
-- a multiply -- 200000 steps long. The cut used to follow only the deepest
-- input, so the other chain stayed past maxhistory and every later node cut
-- again: thousands of cuts of maxhistory/2 nodes each, and the run stalled.
local acc = 0
for i = 1, 200000 do
	acc = acc + i * 3
end
OUT = acc
print("OUT", OUT)
