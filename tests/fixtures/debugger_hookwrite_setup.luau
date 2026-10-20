-- writefile from a hook body, the hooked function called on a coroutine.wrap
-- thread first and then on the main thread. Both files are the debugger's:
-- on disk under ./workspace, and invisible to the guest.
local env = xdebug.getfenv()
local calls = 0
local orig
orig = xdebug.hookfunc(env.CFrame.new, function(...)
	calls += 1
	local name = "hook" .. calls .. ".txt"
	writefile(name, "from the hook body, call " .. calls)
	print("[setup] hook call " .. calls .. ": isfile -> " .. tostring(isfile(name)))
	return orig(...)
end)
xdebug.fend(function()
	print("[setup] fend: isfile hook1/hook2:", isfile("hook1.txt"), isfile("hook2.txt"))
end)
