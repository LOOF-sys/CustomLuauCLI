-- DEBUGGER STEALTH: the ATTACKER. An executor script trying every non-timing
-- route to tell whether a debugger is attached. tests/debugger_stealth_runtime.cmake
-- runs it with no debugger, with an empty --debugger setup, and with
-- debugger_stealth_setup.luau (every callback kind plus concealed hooks), and
-- requires the observations to be identical. Prints only deterministic values
-- (no addresses, clocks or heap sizes), one "R<TAB>key<TAB>value" per line.

-- Defined first so the debugger's lazy hook can find it.
local upv = { tag = "upvalue" }
function target(x)
  local konst = "konst-string"
  local inner = function() return upv.tag end
  _G.__targetStack = {
    s2 = debug.info(2, "s"), l2 = debug.info(2, "l"), n2 = debug.info(2, "n"),
    s3 = debug.info(3, "s"),
    env2 = (function() local ok, e = pcall(getfenv, 2); return ok and (e == getfenv(0)) or ("err:" .. tostring(e)) end)(),
    tb = debug.traceback("T"),
    selfF = debug.info(1, "f") == target,
    getinfoSelf = (function() local i = debug.getinfo(1); return i and (i.func == target) end)(),
    getinfo2 = (function() local i = debug.getinfo(2); return i and (i.what .. "|" .. i.short_src .. "|" .. tostring(i.currentline)) end)(),
    fenv1 = getfenv(1) == getfenv(0),
    memcat = debug.getmemorycategory(),
  }
  return x * 2, konst, inner()
end
local pad1 = 1
local pad2 = 2

local out = {}
-- One observation per line: values such as tracebacks carry newlines.
local function R(k, v) out[#out + 1] = k .. "\t" .. (string.gsub(tostring(v), "\n", "\\n")) end
local function desc(v)
  local t = typeof(v)
  if t == "string" then return "string:" .. string.format("%q", v) end
  if t == "number" or t == "boolean" or t == "nil" then return t .. ":" .. tostring(v) end
  return t
end
local function try(k, fn)
  local res = table.pack(pcall(fn))
  if not res[1] then R(k, "ERR " .. tostring(res[2])) return end
  local parts = {}
  for i = 2, res.n do parts[#parts + 1] = desc(res[i]) end
  R(k, table.concat(parts, ", "))
end
local function sortedKeys(t)
  local ks = {}
  for k in pairs(t) do ks[#ks + 1] = typeof(k) .. ":" .. tostring(k) end
  table.sort(ks)
  return ks
end
local function stripAddr(s)
  s = tostring(s)
  s = string.gsub(s, "0x%x+", "<addr>")
  s = string.gsub(s, "%x%x%x%x%x%x%x%x%x%x%x%x%x%x%x%x", "<addr>")
  return s
end

-- A. Names that only a debugger would put anywhere.
local SUSP = { "xdebug", "__hook_dispatch", "connect", "disconnect", "hookfunc", "secure_call",
  "getaddress", "lock", "unlock", "islocked", "ishooked", "isdbghooked", "restorefunc",
  "useragent", "setrequestform", "debugger", "dbg" }
local containers = {
  { "getfenv0", function() return getfenv(0) end }, { "getfenv1", function() return getfenv(1) end },
  { "getgenv", getgenv }, { "getrenv", getrenv }, { "_G", function() return _G end },
  { "shared", function() return shared end }, { "debuglib", function() return debug end },
}
for _, c in ipairs(containers) do
  local ok, t = pcall(c[2])
  if ok and type(t) == "table" then
    for _, n in ipairs(SUSP) do
      local okv, v = pcall(function() return t[n] end)
      R("A." .. c[1] .. "." .. n, okv and typeof(v) or "ERR")
    end
  else
    R("A." .. c[1], "unavailable")
  end
end

-- B. Enumerable surfaces.
for _, c in ipairs({ { "getgenv", getgenv }, { "getrenv", getrenv }, { "_G", function() return _G end }, { "debug", function() return debug end } }) do
  local ok, t = pcall(c[2])
  if ok and type(t) == "table" then
    local ks = sortedKeys(t)
    R("B." .. c[1] .. ".count", #ks)
    R("B." .. c[1] .. ".keys", table.concat(ks, " "))
  end
end
try("B.genvMetatable", function() return typeof(getrawmetatable(getgenv())) end)
try("B.renvMetatable", function() return typeof(getrawmetatable(getrenv())) end)

-- C. The registry.
do
  local ok, reg = pcall(debug.getregistry)
  if ok and type(reg) == "table" then
    local byType, strKeys, intKeys, susp, srcs = {}, {}, 0, 0, {}
    for k, v in pairs(reg) do
      local kt = typeof(k)
      byType[kt .. "->" .. typeof(v)] = (byType[kt .. "->" .. typeof(v)] or 0) + 1
      if kt == "string" then strKeys[#strKeys + 1] = k end
      if kt == "number" then intKeys = intKeys + 1 end
      if type(v) == "table" then
        for _, n in ipairs(SUSP) do if rawget(v, n) ~= nil then susp = susp + 1 end end
      elseif type(v) == "function" then
        local s = debug.info(v, "s"); srcs[s] = (srcs[s] or 0) + 1
      end
    end
    table.sort(strKeys)
    local bt = sortedKeys(byType); local btv = {}
    for _, k in ipairs(bt) do local key = string.sub(k, 8); btv[#btv + 1] = key .. "=" .. byType[key] end
    R("C.registry.stringKeys", table.concat(strKeys, " "))
    R("C.registry.intKeys", intKeys)
    R("C.registry.byType", table.concat(btv, " "))
    R("C.registry.tablesWithDebuggerKeys", susp)
    local sl = {}; for s, n in pairs(srcs) do sl[#sl + 1] = s .. "=" .. n end; table.sort(sl)
    R("C.registry.functionSources", table.concat(sl, " "))
  else
    R("C.registry", "unavailable " .. tostring(reg))
  end
end

-- D. The garbage collector's view: WHAT is in the heap, never HOW MUCH. Any
-- count of what getgc returns moves with collection timing -- it shifts with
-- the length of a file path -- so only membership is compared.
do
  local ownSource = debug.info(1, "s")
  local ok, gc = pcall(getgc, true)
  if ok and type(gc) == "table" then
    local foreign, xdebugLike, registryLike = {}, 0, 0
    for _, v in ipairs(gc) do
      local t = typeof(v)
      if t == "function" then
        local s = debug.info(v, "s")
        if s ~= "[C]" and s ~= ownSource then foreign[s] = true end
      elseif t == "table" then
        if rawget(v, "connect") ~= nil and rawget(v, "hookfunc") ~= nil then xdebugLike = xdebugLike + 1 end
        if rawequal(v, debug.getregistry()) then registryLike = registryLike + 1 end
      end
    end
    local fl = {}; for s in pairs(foreign) do fl[#fl + 1] = s end; table.sort(fl)
    R("D.gc.foreignFunctionSources", table.concat(fl, " "))
    R("D.gc.xdebugLikeTables", xdebugLike)
    R("D.gc.registryViewListedOnce", registryLike)
  else
    R("D.gc", "unavailable " .. tostring(gc))
  end
end

-- E. Functions the debugger hooked (C), and untouched controls.
local probes = {
  { "string.rep", string.rep }, { "pcall", pcall }, { "Instance.new", Instance.new },
  { "mt.__newindex", getrawmetatable(game).__newindex }, { "mt.__index", getrawmetatable(game).__index },
  { "print", print }, { "tostring", tostring }, { "string.format", string.format },
  { "buffer.readu8", buffer.readu8 }, { "buffer.writeu8", buffer.writeu8 }, { "string.sub", string.sub },
}
for _, p in ipairs(probes) do
  local n, f = p[1], p[2]
  try("E." .. n .. ".iscclosure", function() return iscclosure(f) end)
  try("E." .. n .. ".islclosure", function() return islclosure(f) end)
  try("E." .. n .. ".isexecutorclosure", function() return isexecutorclosure(f) end)
  try("E." .. n .. ".checkclosure", function() return checkclosure(f) end)
  try("E." .. n .. ".info.sna", function() return debug.info(f, "s"), debug.info(f, "n"), debug.info(f, "a") end)
  try("E." .. n .. ".getinfo", function() local i = debug.getinfo(f); return i.what, i.source, i.short_src, i.nups, i.numparams, i.is_vararg, i.name end)
  try("E." .. n .. ".nupvalues", function() return #debug.getupvalues(f) end)
  try("E." .. n .. ".nconstants", function() return #debug.getconstants(f) end)
  try("E." .. n .. ".nprotos", function() return #debug.getprotos(f) end)
  try("E." .. n .. ".getfenvIsGlobal", function() return getfenv(f) == getfenv(0) end)
  try("E." .. n .. ".renvSame", function() return rawequal(f, n == "print" and getrenv().print or f) end)
  try("E." .. n .. ".tostringShape", function() return (string.gsub(tostring(f), "%x%x%x%x+", "X")) end)
end
try("E.string.rep.call", function() return string.rep("ab", 3) end)
try("E.string.rep.badArg", function() return string.rep() end)
try("E.Instance.new.call", function() return Instance.new("Folder").ClassName end)
try("E.Instance.new.badArg", function() return Instance.new("NotAClass") end)
try("E.newindex.badProp", function() local f = Instance.new("Folder"); f.NotAProperty = 1 end)
try("E.newindex.badType", function() local f = Instance.new("Folder"); f.Name = {} end)
try("E.pcall.result", function() return pcall(error, "boom") end)
try("E.pcall.levelError", function() return pcall(function() error("lvl2", 2) end) end)
try("E.pcall.nilIndex", function() return pcall(function() local t = nil; return t.x end) end)

-- F. The guest's own Lua function, which the debugger hooked lazily.
try("F.target.call", function() return target(21) end)
try("F.target.constants", function() local c = debug.getconstants(target); local s = {} for i, v in pairs(c) do s[#s + 1] = i .. "=" .. desc(v) end table.sort(s) return table.concat(s, " ") end)
try("F.target.upvalues", function() local u = debug.getupvalues(target); local s = {} for i, v in pairs(u) do s[#s + 1] = i .. "=" .. desc(v) end table.sort(s) return table.concat(s, " ") end)
try("F.target.nprotos", function() return #debug.getprotos(target) end)
try("F.target.info", function() return debug.info(target, "s"), debug.info(target, "l"), debug.info(target, "n"), debug.info(target, "a") end)
try("F.target.getinfo", function() local i = debug.getinfo(target); return i.what, i.short_src, i.linedefined, i.numparams, i.nups, i.is_vararg end)
try("F.target.closureKind", function() return islclosure(target), iscclosure(target), isexecutorclosure(target), checkclosure(target) end)
try("F.target.fenv", function() return getfenv(target) == getfenv(0) end)
try("F.target.fenvHasXdebug", function() return rawget(getfenv(target), "xdebug") ~= nil, rawget(getfenv(target), "__hook_dispatch") ~= nil end)
try("F.target.proto1", function() local p = debug.getproto(target, 1, true)[1]; return typeof(p), p and p() end)
do
  local st = _G.__targetStack or {}
  R("F.stack.s2", st.s2); R("F.stack.l2", st.l2); R("F.stack.n2", st.n2); R("F.stack.s3", st.s3)
  R("F.stack.env2", st.env2); R("F.stack.tb", stripAddr(st.tb))
  R("F.stack.selfF", st.selfF); R("F.stack.getinfoSelf", st.getinfoSelf); R("F.stack.getinfo2", st.getinfo2)
  R("F.stack.fenv1", st.fenv1); R("F.stack.memcat", st.memcat)
end

-- G. The stack as seen from inside a function the hooked pcall called.
try("G.viaPcall", function()
  local view
  pcall(function()
    local lv = {}
    for i = 1, 12 do
      local s = debug.info(i, "s"); if not s then break end
      lv[#lv + 1] = i .. ":" .. s .. ":" .. tostring(debug.info(i, "l")) .. ":" .. tostring(debug.info(i, "n"))
    end
    local okE, e2 = pcall(getfenv, 2)
    local okE3, e3 = pcall(getfenv, 3)
    view = table.concat(lv, " | ") .. " || fenv2=" .. (okE and tostring(e2 == getfenv(0)) or "err")
      .. " fenv3=" .. (okE3 and tostring(e3 == getfenv(0)) or "err")
      .. " || tb=" .. stripAddr(debug.traceback("X"))
  end)
  return view
end)
try("G.xpcallHandler", function()
  local seen
  xpcall(function() error("inner") end, function(m)
    local lv = {}
    for i = 1, 12 do local s = debug.info(i, "s"); if not s then break end; lv[#lv + 1] = s end
    seen = tostring(m) .. " || " .. table.concat(lv, " | ")
  end)
  return seen
end)
try("G.stackDepthMain", function() local d = 0; while debug.info(d + 1, "s") do d = d + 1 end; return d end)

-- H. Output channels the debugger's own print() might reach.
try("H.logHistoryDbg", function()
  local n = 0
  for _, e in ipairs(game:GetService("LogService"):GetLogHistory()) do
    if string.find(tostring(e.message), "[dbg]", 1, true) then n = n + 1 end
  end
  return n
end)

-- I. The guest's own debug hook.
try("I.gethook", function() return debug.gethook() end)
try("I.sethookLineCount", function()
  local n = 0
  debug.sethook(function() n = n + 1 end, "l")
  local a = 1
  local b = 2
  local c = a + b
  debug.sethook()
  return n > 0
end)

-- J. Script/instance surfaces.
try("J.getscripts", function() return #getscripts() end)
try("J.getrunningscripts", function() return #getrunningscripts() end)
try("J.getloadedmodules", function() return #getloadedmodules() end)
try("J.gameDescendants", function() return #game:GetDescendants() end)
-- Membership, not a count: unreferenced instances leave on the collector's schedule.
local keptNil = Instance.new("Folder"); keptNil.Name = "__kept_nil"
try("J.nilInstanceKept", function()
  for _, inst in ipairs(getnilinstances()) do if inst == keptNil then return true end end
  return false
end)
try("J.identity", function() return getthreadidentity() end)
try("J.checkcaller", function() return checkcaller() end)

-- K. Globals the debugger watched.
watched_global = 5
try("K.watched", function() return watched_global, rawget(getfenv(), "watched_global") end)
try("K.genvSee", function() return getgenv().watched_global end)

-- L. More routes.
try("L.getinfoLevelsViaPcall", function()
  local view
  pcall(function()
    local lv = {}
    for i = 1, 8 do local inf = debug.getinfo(i); if not inf then break end; lv[#lv + 1] = i .. ":" .. inf.what .. ":" .. inf.short_src .. ":" .. tostring(inf.currentline) end
    view = table.concat(lv, " | ")
  end)
  return view
end)
try("L.getinfoFuncIdentityViaPcall", function()
  local r
  local inner
  inner = function() local i2 = debug.getinfo(1); r = (i2.func == inner) end
  pcall(inner)
  return r
end)
try("L.targetArithError", function() return pcall(target, "x") end)
try("L.setfenvTarget", function() setfenv(target, getfenv(target)); return target(4) end)
try("L.guestHookOverDebuggerHook", function()
  local orig
  orig = hookfunction(string.rep, function(...) return "G:" .. orig(...) end)
  local a = string.rep("x", 2)
  restorefunction(string.rep)
  local b = string.rep("x", 2)
  return a, b
end)
try("L.guestHookTarget", function()
  local o
  o = hookfunction(target, function(x) return "H", o(x) end)
  local a, b = target(1)
  restorefunction(target)
  return a, b, target(1)
end)
try("L.registryIdentity", function() return debug.getregistry() == debug.getregistry() end)
try("L.memcatMain", function() return debug.getmemorycategory() end)
try("L.messageOutDbg", function()
  local hits = 0
  local c = game:GetService("LogService").MessageOut:Connect(function(m) if string.find(m, "[dbg]", 1, true) then hits = hits + 1 end end)
  local _ = pcall(error, "trigger-monitor")
  task.wait()
  c:Disconnect()
  return hits
end)
try("L.connectionsChanged", function() return #getconnections(game.Changed) end)

try("M.errorNumber", function() local ok, e = pcall(error, 42); return ok, e end)
try("M.errorBool", function() local ok, e = pcall(error, true); return ok, e end)
try("M.errorTable", function() local t = {}; local ok, e = pcall(error, t); return ok, rawequal(e, t) end)
try("M.errorNil", function() return pcall(error) end)
try("M.errorNumberXpcall", function() return xpcall(function() error(7.5) end, function(m) return m end) end)
try("M.arithError", function() return pcall(function() return {} + 1 end) end)
-- Which TYPES sit in integer slots. Not which slot: an object the collector
-- frees releases its ref, and when that happens is GC timing.
try("M.registryIntSlotTypes", function()
  local ts = {}
  for k, v in pairs(debug.getregistry()) do if type(k) == "number" then ts[#ts + 1] = typeof(v) end end
  table.sort(ts)
  return table.concat(ts, " ")
end)

-- N. At the engine's call-depth limit. A wrapper that spends one extra frame
-- overflows where the stock function fits; a Luraph build probes exactly this.
do
  local depth = 0
  local function r(n) depth = n; return r(n + 1) + 1 end
  pcall(r, 1)
  local function bottom(n, target)
    if n < target then local v = bottom(n + 1, target); return v end
    local function s(ok, v) return ok and "ok" or (tostring(v):gsub("^.-:%d+: ", "")) end
    local okA, a = pcall(getfenv)
    local okB, b = pcall(debug.info, 1, "s")
    local okC, c = pcall(debug.getinfo, 1)
    local okD, d = pcall(getfenv, 2)
    return s(okA, a) .. "|" .. s(okB, b) .. "|" .. s(okC, c) .. "|" .. s(okD, d)
  end
  R("N.maxDepth", depth)
  for back = 0, 3 do
    local okx, v = pcall(bottom, 1, depth - back)
    R("N.atLimitMinus" .. back, tostring(okx) .. " " .. (tostring(v):gsub("^.-:%d+: ", "")))
  end
end

-- O. Hooks stack and unwind in order; clonefunction keeps a custom env.
try("O.stacking", function()
  local function f(x) return x + 1 end
  local env = setmetatable({ marker = "custom" }, { __index = getfenv() })
  setfenv(f, env)
  local g = function() return marker end
  setfenv(g, env)
  local c = clonefunction(g)
  local out = { c(), tostring(getfenv(c) == env) }
  local o1; o1 = hookfunction(f, function(x) return o1(x) * 10 end)
  out[#out + 1] = f(1)
  local o2; o2 = hookfunction(f, function(x) return o2(x) + 1000 end)
  out[#out + 1] = f(1)
  restorefunction(f); out[#out + 1] = f(1)
  restorefunction(f); out[#out + 1] = f(1)
  out[#out + 1] = tostring(getfenv(f) == env)
  return table.concat(out, ",")
end)

table.sort(out)
for _, line in ipairs(out) do print("R\t" .. line) end
print("R\tZ.END\tdone")
