-- A concealed hook on HOOK_TARGET that passes the guest's call straight on.
-- Line spoofing off: the guest is multi-line and its expected lines are real.
xdebug.line_spoofing(false)
local env = xdebug.getfenv()
local target = env
for part in string.gmatch("HOOK_TARGET", "[^.]+") do
	target = target[part]
end
local orig
local said = false
orig = xdebug.hookfunc(target, function(...)
	if not said then
		said = true
		print("[setup] hooked HOOK_TARGET")
	end
	return orig(...)
end)
