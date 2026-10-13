-- A shape-A VM in miniature: the wrapper pcalls its "interpreter" with the
-- virtual call's arguments (Luraph v15: `local F,C,k,l,e = Z(function(...) ... end, ...)`).
-- R is the register file (declared by the setup at rawlen(R)). The virtual
-- program reads R[1], R[2] and calls a virtual function with them; the
-- interpreter stores its parameters into R[3], R[4].
local R = { "function", 42, 0, 0 }
rawlen(R)
local Z = pcall
local function interp(a, b)
	R[3] = a
	R[4] = b
	return a
end
local function wrapper(...)
	local ok, r = Z(interp, ...)
	if ok then
		return r
	end
end
local W = { wrapper = wrapper }
local x = W.wrapper(R[1], R[2])
print("done", x, R[3], R[4])
