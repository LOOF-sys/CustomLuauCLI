-- Guest for tests/hook_live_frame_runtime.cmake: no hooks of its own. The
-- debugger setup hooks table.concat and, from inside that hook, the Lua
-- function that called it -- while that function is running. (Any library
-- function that is not a FASTCALL builtin would do: bit32.bxor called as
-- bit32.bxor(...) runs as a builtin and never reaches a hook on its closure.)
local upv = 10

-- in a table: at -O2 a local function this small is inlined into its caller
-- and a call to it never reaches the hook
local M = {}
function M.work(n)
	local a = n + upv
	local text = table.concat({ a }, "") -- the setup hooks work from here
	local b = a * 2
	upv += 1
	return b + upv, text
end

print("first", M.work(1))
print("second", M.work(2))
print("upv", upv)
