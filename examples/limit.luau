-- Run with ONE of:
-- custom-luau.exe --run-seconds 2        examples/limit.luau   --> __deadline__
-- custom-luau.exe --run-instructions 1e5 examples/limit.luau   --> __budget__
--
-- The infinite loop below is the POINT: this example exists to show the two
-- stop mechanisms. Run with neither flag it simply hangs, which looks like the
-- example is broken rather than incomplete.
local count = 0
while true do
    count += 1
end
