-- DEBUGGER STEALTH: the DEBUGGER under test (see debugger_stealth_attacker.luau): registers every callback kind and concealed hooks,
-- and does ordinary debugger work (prints, allocates, reads the guest env).
-- None of it may be observable from the executor script.
-- Line spoofing off: the attacker is multi-line (debugger_stealth_runtime.cmake).
xdebug.line_spoofing(false)
local guest = xdebug.getfenv()
local fired = {}
local function note(k) fired[k] = (fired[k] or 0) + 1 end

xdebug.connect("monitor", function(c) note("error"); print("[dbg] error:", c.error); c.resume() end, "error")
xdebug.connect("monitor", function(c) note("calls"); c.resume() end, "calls", print, tostring, string.format)
xdebug.connect("monitor", function(c) note("globals"); c.resume() end, "globals", "baseglobals")
xdebug.connect("watch", function(c) note("watch"); c.resume() end, "watched_global", "write")
xdebug.connect("operation", function(c) note("op_add"); c.resume() end, "add")

-- Concealed hooks on C functions: a bare Lua hook and a newcclosure hook.
local oRep; oRep = xdebug.hookfunc(string.rep, function(...) note("hook_rep"); return oRep(...) end)
local oPcall; oPcall = xdebug.hookfunc(pcall, newcclosure(function(...) note("hook_pcall"); return oPcall(...) end))
local oNew; oNew = xdebug.hookfunc(Instance.new, newcclosure(function(...) note("hook_new"); return oNew(...) end))
local mt = getrawmetatable(game)
local oNI; oNI = xdebug.hookfunc(mt.__newindex, newcclosure(function(s, k, v) note("hook_ni"); return oNI(s, k, v) end))

-- Hook a GUEST Lua function as soon as it exists (lazily, from a line stop),
-- the way the docs describe hooking guest code.
local hookedTarget = false
xdebug.connect("execution", function(c)
  note("line")
  if not hookedTarget and type(guest.target) == "function" then
    hookedTarget = true
    local oT; oT = xdebug.hookfunc(guest.target, function(...)
      note("hook_target")
      return xdebug.secure_call(1, oT, ...)
    end)
    print("[dbg] hooked guest.target")
  end
  c.resume()
end, "line")

print("[dbg] setup complete")
