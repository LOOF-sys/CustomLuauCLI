-- Guest for tests/symbolic_pcallmove_runtime.cmake (path): the side of the
-- jump on FLAG the run does not take calls inner(21) through pcall, through
-- xpcall, and print through pcall.
FLAG = false
local function inner(x)
	return x * 2
end
local function f()
	if FLAG then
		local ok, v = pcall(inner, 21)
		local ok2, v2 = xpcall(inner, print, 10)
		local ok3 = pcall(print, "never printed")
		OUT = (ok and v or "stubbed") .. "/" .. (ok2 and v2 or "stubbed") .. "/" .. tostring(ok3)
	end
end
f()
print("done")
