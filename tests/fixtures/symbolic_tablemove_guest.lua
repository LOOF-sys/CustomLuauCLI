-- R is declared (the setup, at rawlen(R)). Three native writes into it:
--   1. rawset(R, 1, v) from a concrete pack     -> documented as a vwrite
--   2. table.insert(R, v) from a concrete value -> documented as a vwrite
--   3. table.move(src, 1, 2, 4, R) with src a concrete table: writes R[4], R[5]
-- and a 4th: table.move from a table holding T-symbols (read from R).
local R = { 0, 0, 0, 0, 0, 0, 0, 0 }
rawlen(R)
local src = { 10, 20 }
rawset(R, 1, src[1])
table.insert(R, 99)
table.move(src, 1, 2, 4, R)
local t = { R[2], R[3] }
table.move(t, 1, 2, 6, R)
print(R[1], R[4], R[5], R[6], R[9])
