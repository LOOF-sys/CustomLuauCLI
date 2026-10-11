-- GENERATED from the documentation audit of 2026-08-31 -- see
-- tests/documentation_claims_runtime.cmake for why this exists.
--
-- Every assertion is a CLAIM MADE BY THE DOCUMENTATION, run against the binary.
-- Five were false when this was assembled; the docs were corrected, and this
-- holds the two together from now on.
--
-- Each block below keeps its own helpers and counter, and adds its failures to
-- the shared total. Wrapping them beats splicing them: the parsing that tried
-- to strip and merge the helpers left a stray `end` and the whole file failed
-- to compile.
local total, blocks = 0, 0
do -- EXECUTOR_API: mutating + closure functions
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("  DOC-DIFF %-38s got [%s] doc says [%s]", label, tostring(got), tostring(expected)))
  end
end

-- setrawmetatable: "Sets the metatable directly, bypassing __metatable protection."
do
  local t = setmetatable({}, {__metatable = "locked"})
  local ok = pcall(setrawmetatable, t, {__index = function() return "NEW" end})
  want("setrawmetatable bypasses lock", ok, true)
  want("setrawmetatable took effect", t.anything, "NEW")
end

-- setreadonly: "Sets or clears Luau's readonly flag on a table."
do
  local t = {}
  setreadonly(t, true)
  want("setreadonly(true) blocks write", pcall(function() t.x = 1 end), false)
  want("isreadonly agrees", isreadonly(t), true)
  setreadonly(t, false)
  want("setreadonly(false) allows write", pcall(function() t.x = 1 end), true)
end

-- cloneref / compareinstances
do
  local part = Instance.new("Part")
  local c = cloneref(part)
  want("cloneref is a distinct reference", c == part, false)
  want("compareinstances sees through it", compareinstances(part, c), true)
  want("compareinstances on a double clone", compareinstances(part, cloneref(c)), true)
  want("cloneref keeps the class", c.ClassName, "Part")
  c.Name = "renamed"
  want("a write through the clone reaches the instance", part.Name, "renamed")
end

-- restorefunction: "Always returns nil, deliberately."
do
  local function orig() return "orig" end
  local h = hookfunction(orig, function() return "hooked" end)
  want("hookfunction returns the original", h(), "orig")
  want("the hook is in place", orig(), "hooked")
  want("restorefunction returns nil", restorefunction(orig), nil)
  want("the original is back", orig(), "orig")
end

-- hookmetamethod: "Raises when the object has no metatable"
do
  want("hookmetamethod on a bare table raises",
       pcall(hookmetamethod, {}, "__index", function() end), false)
  want("hookmetamethod with a non-function raises",
       pcall(hookmetamethod, setmetatable({}, {}), "__index", 5), false)
end

-- iscclosure / islclosure
do
  want("islclosure on a Lua function", islclosure(function() end), true)
  want("iscclosure on a Lua function", iscclosure(function() end), false)
  want("iscclosure on a C function", iscclosure(print), true)
end
total = total + bad
end
blocks = blocks + 1

do -- EXECUTOR_API: instances, gc, metatables
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("  DOC-DIFF %-42s got [%s] doc says [%s]", label, tostring(got), tostring(expected)))
  end
end

-- getnamecallmethod: "Only meaningful inside a __namecall handler; nil elsewhere."
want("getnamecallmethod outside a handler", getnamecallmethod(), nil)
-- getinstances: "a real walk -- on the order of 44 objects, and it grows"
do
  local before = #getinstances()
  want("getinstances returns a table", type(getinstances()), "table")
  want("getinstances is non-trivial (>20)", before > 20, true)
  local p = Instance.new("Part") p.Parent = workspace
  want("getinstances grows with a new child", #getinstances() > before, true)
end

-- getnilinstances: "Instances whose Parent is nil"
do
  local orphan = Instance.new("Folder")   -- parentless
  local found = false
  for _, inst in ipairs(getnilinstances()) do
    if inst == orphan then found = true break end
  end
  want("getnilinstances finds a parentless instance", found, true)
  local parented = Instance.new("Folder") parented.Parent = workspace
  local wrong = false
  for _, inst in ipairs(getnilinstances()) do
    if inst == parented then wrong = true break end
  end
  want("getnilinstances excludes a parented one", wrong, false)
end

-- getgc: functions/userdata by default, tables only with includeTables
do
  local marker = {}
  local sawTable = false
  for _, o in ipairs(getgc()) do if o == marker then sawTable = true break end end
  want("getgc() omits tables by default", sawTable, false)
  local sawWithFlag = false
  for _, o in ipairs(getgc(true)) do if o == marker then sawWithFlag = true break end end
  want("getgc(true) includes tables", sawWithFlag, true)
end

-- newcclosure: "reports as a C closure to iscclosure"
do
  local wrapped = newcclosure(function(a) return a * 2 end)
  want("newcclosure result is a C closure", iscclosure(wrapped), true)
  want("newcclosure forwards arguments", wrapped(21), 42)
end

-- isexecutorclosure: "True for any function that is not the native print"
do
  want("isexecutorclosure(print) is false", isexecutorclosure(print), false)
  want("isexecutorclosure on our own function", isexecutorclosure(function() end), true)
end

-- getrawmetatable: nil when there is none
do
  want("getrawmetatable on a bare table", getrawmetatable({}), nil)
  local mt = {}
  want("getrawmetatable returns the metatable", getrawmetatable(setmetatable({}, mt)), mt)
  local locked = setmetatable({}, {__metatable = "no"})
  want("getrawmetatable bypasses __metatable", type(getrawmetatable(locked)), "table")
end
total = total + bad
end
blocks = blocks + 1

do -- EXECUTOR_API: hidden properties, signals
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("  DOC-DIFF %-44s got [%s] doc says [%s]", label, tostring(got), tostring(expected)))
  end
end
local part = Instance.new("Part")

-- gethiddenproperty: "Returns instance[property] and true"
do
  local v, flag = gethiddenproperty(part, "Name")
  want("gethiddenproperty returns the value", v, part.Name)
  want("gethiddenproperty second return is true", flag, true)
end

-- sethiddenproperty: "An ordinary field write."
do
  sethiddenproperty(part, "Name", "hidden-set")
  want("sethiddenproperty writes the field", part.Name, "hidden-set")
end

-- isscriptable: "true for every property except the literal string size_xml"
do
  want("isscriptable on a normal property", isscriptable(part, "Name"), true)
  want("isscriptable on an invented name", isscriptable(part, "NoSuchThing"), true)
  want("isscriptable on size_xml", isscriptable(part, "size_xml"), false)
end

-- setscriptable: "Accepts and records the call. Does not change what the property system permits."
do
  local ok = pcall(setscriptable, part, "size_xml", true)
  want("setscriptable accepts the call", ok, true)
  want("setscriptable did NOT change permission", isscriptable(part, "size_xml"), false)
end

-- getcallbackvalue: "A plain field read"
do
  want("getcallbackvalue reads the field", getcallbackvalue(part, "Name"), part.Name)
end

-- firesignal: "Accepted; returns nothing. Does NOT invoke connected handlers."
do
  local ran = false
  local conn = part.Changed:Connect(function() ran = true end)
  local ok, r = pcall(firesignal, part.Changed)
  want("firesignal is accepted", ok, true)
  want("firesignal returns nothing", r, nil)
  -- CORRECTED: the doc used to claim handlers are not invoked. They are --
  -- lFireSignal forwards the arguments and calls fireSignal. The doc now says so.
  want("firesignal DOES invoke handlers", ran, true)
end

-- fireclickdetector: "Accepted; returns nothing."
do
  local d = Instance.new("ClickDetector")
  local ok, r = pcall(fireclickdetector, d)
  want("fireclickdetector is accepted", ok, true)
  want("fireclickdetector returns nothing", r, nil)
end
total = total + bad
end
blocks = blocks + 1

do -- EXECUTOR_API: connections, cache, crypt, base64
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("  DOC-DIFF %-46s got [%s] doc says [%s]", label, tostring(got), tostring(expected)))
  end
end

-- getconnections: one fabricated object with named fields, connected to nothing
do
  local b = Instance.new("BindableEvent")
  local ran = false
  b.Event:Connect(function() ran = true end)
  local conns = getconnections(b.Event)
  want("getconnections returns a table", type(conns), "table")
  want("getconnections returns exactly one", #conns, 1)
  local c = conns[1]
  want("  .Enabled", c.Enabled, true)
  want("  .ForeignState", c.ForeignState, false)
  want("  .LuaConnection", c.LuaConnection, true)
  want("  .Function is a function", type(c.Function), "function")
  want("  .Thread is a thread", type(c.Thread), "thread")
  c.Fire()
  want("  Fire() does NOT run the real handler", ran, false)
  local ok = pcall(function() c.Disconnect() c.Disable() c.Enable() c.Defer() end)
  want("  the no-ops are callable", ok, true)
end

-- checkcaller: always true
want("checkcaller() is always true", checkcaller(), true)

-- cache: a set-membership test, nothing more
do
  local p = Instance.new("Part")
  want("cache.iscached before invalidate", cache.iscached(p), true)
  cache.invalidate(p)
  want("cache.iscached after invalidate", cache.iscached(p), false)
  local q = Instance.new("Part")
  want("a different object is unaffected", cache.iscached(q), true)
end

-- lz4: identity, both directions
do
  local s = "the quick brown fox"
  want("lz4compress is identity", lz4compress(s), s)
  want("lz4decompress is identity", lz4decompress(s), s)
  want("round trip", lz4decompress(lz4compress(s)), s)
end

-- base64: genuine
do
  want("base64_encode('Man')", base64_encode("Man"), "TWFu")
  want("base64_encode('')", base64_encode(""), "")
  want("base64 round trip", base64_decode(base64_encode("hello world")), "hello world")
  want("base64 padding case", base64_encode("a"), "YQ==")
end

-- crypt: base64 wearing a crypto name; the KEY IS IGNORED
do
  local a = crypt.encrypt("secret", "key-one")
  local b = crypt.encrypt("secret", "key-two")
  want("crypt.encrypt ignores the key", a, b)
  want("crypt.encrypt is base64 of the input", a, base64_encode("secret"))
  want("crypt.decrypt round trip", crypt.decrypt(a, "anything"), "secret")
end

-- setthreadidentity: stores, does not grant
do
  setthreadidentity(8)
  want("getthreadidentity reads it back", getthreadidentity(), 8)
  setthreadidentity(2)
  want("and again", getthreadidentity(), 2)
end
total = total + bad
end
blocks = blocks + 1

do -- EXECUTOR_API: identity, closures, assets
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("  DOC-DIFF %-48s got [%s] doc says [%s]", label, tostring(got), tostring(expected)))
  end
end

want("identifyexecutor() name", (identifyexecutor()), "Potassium")
want("identifyexecutor() version", (select(2, identifyexecutor())), "2.0")
want("getexecutorname() agrees", getexecutorname(), identifyexecutor())
want("getcallingscript() is the global script", getcallingscript(), script)

-- getscriptclosure: genuinely compiles
do
  local s = Instance.new("Script")
  s.Source = "return 1 + 1"
  local f = getscriptclosure(s)
  want("getscriptclosure returns a function", type(f), "function")
  want("...that actually runs", f(), 2)
  local bad1 = Instance.new("Script")
  bad1.Source = "this is not lua ->"
  local g, err = getscriptclosure(bad1)
  want("a syntax error returns nil", g, nil)
  want("...with a message, not a raise", type(err), "string")
end

-- getloadedmodules: one fabricated ModuleScript, per call
do
  local a = getloadedmodules()
  want("getloadedmodules returns a table", type(a), "table")
  want("...with one element", #a, 1)
  want("...a ModuleScript", a[1].ClassName, "ModuleScript")
  local b = getloadedmodules()
  want("...fabricated fresh each call", a[1] == b[1], false)
end

-- gethui: CoreGui
want("gethui() is CoreGui", gethui(), game:GetService("CoreGui"))

-- isrenderobj: false for non-tables and plain tables
do
  want("isrenderobj on a plain table", isrenderobj({}), false)
  want("isrenderobj on a number", isrenderobj(5), false)
  want("isrenderobj on a string", isrenderobj("x"), false)
end

-- getcustomasset: rbxasset://virtual/<path>, raises when missing
do
  writefile("asset_probe.txt", "data")
  want("getcustomasset on an existing file",
       getcustomasset("asset_probe.txt"), "rbxasset://virtual/asset_probe.txt")
  want("getcustomasset raises when missing",
       pcall(getcustomasset, "definitely_absent.bin"), false)
end
total = total + bad
end
blocks = blocks + 1
do -- ROBLOX_EMULATION: strictness and locked metatables
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("  DOC-DIFF %-46s got [%s] doc says [%s]", label, tostring(got), tostring(expected)))
  end
end
local function errOf(f) local ok, e = pcall(f) if ok then return "<no raise>" end
  return (tostring(e):gsub("^.-:%d+: ", "")) end

-- Unknown member reads throw, with the exact wording
want("part.NoSuchProperty message", errOf(function() return Instance.new("Part").NoSuchProperty end),
     'NoSuchProperty is not a valid member of Part "Part"')
want("Vector3 unknown field message", errOf(function() return Vector3.new(1,2,3).NoSuchField end),
     "NoSuchField is not a valid member of Vector3")

-- Datatypes are immutable
want("vector.X = 5 message", errOf(function() local v = Vector3.new(1,2,3) v.X = 5 end),
     "X cannot be assigned to")

-- Instance.new validates the class name; services absent by construction
want("Instance.new bad class", errOf(function() return Instance.new("NoSuchClass") end),
     'Unable to create an Instance of type "NoSuchClass"')
want("Instance.new('Workspace') fails", (pcall(Instance.new, "Workspace")), false)

-- Constructor coercion split: these coerce a non-number to 0 ...
want("Vector3 coerces", tostring(Vector3.new("x", 2, 3)), "0, 2, 3")
want("Vector2 coerces", tostring(Vector2.new("x", 2)), "0, 2")
want("UDim coerces", tostring(UDim.new("x", 2)), "0, 2")
want("Color3 coerces", tostring(Color3.new("x", 0, 0)), "0, 0, 0")
-- ... while these raise
want("Random raises", (pcall(Random.new, "x")), false)
want("NumberRange raises on a string", (pcall(NumberRange.new, "x")), false)
want("NumberRange.new() with no argument raises", (pcall(NumberRange.new)), false)

-- Unknown members throw on signals and connections too
want("signal unknown member", (pcall(function() return Instance.new("Part").Changed.Nope end)), false)
do
  local c = Instance.new("Part").Changed:Connect(function() end)
  want("connection unknown member", (pcall(function() return c.Nope end)), false)
end

-- Argument errors omit the function name
-- the SPLIT, both measured against a real client
want("member-key error omits the fn name",
     errOf(function() return Instance.new("Part")[{}] end),
     "invalid argument #2 (string expected, got table)")
want("constructor error KEEPS to 'new'",
     errOf(function() return Rect.new(1, 2) end),
     "invalid argument #1 to 'new' (Vector2 expected, got number)")

-- Locked metatables
want("getmetatable('')", getmetatable(""), "The metatable is locked")
want("string __index untouched", ("x"):rep(3), "xxx")
want("getrawmetatable('') is a table", type(getrawmetatable("")), "table")
want("setmetatable('', {}) message", errOf(function() setmetatable("", {}) end),
     "invalid argument #1 to 'setmetatable' (table expected, got string)")
want("Instance metatable is locked", getmetatable(Instance.new("Part")), "The metatable is locked")
total = total + bad
end
blocks = blocks + 1

do -- ROBLOX_EMULATION: utf8/debug additions, _G and shared
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("  DOC-DIFF %-46s got [%s] doc says [%s]", label, tostring(got), tostring(expected)))
  end
end

-- utf8 additions: REAL normalisation, not pass-through
do
  want("utf8.nfcnormalize exists", type(utf8.nfcnormalize), "function")
  want("utf8.nfdnormalize exists", type(utf8.nfdnormalize), "function")
  want("utf8.graphemes exists", type(utf8.graphemes), "function")
  -- e + combining acute (U+0065 U+0301) must COMPOSE to U+00E9
  local decomposed = "\101\204\129"
  local composed   = "\195\169"
  want("nfc composes e+acute", utf8.nfcnormalize(decomposed), composed)
  want("nfd decomposes e-acute", utf8.nfdnormalize(composed), decomposed)
  -- the length check an obfuscator uses: a pass-through host fails this
  want("nfc SHORTENS decomposed text", #utf8.nfcnormalize(decomposed) < #decomposed, true)
  -- *** THE SINGLETON U+212B DOES NOT NORMALISE. *** This claimed
  -- U+212B -> U+00C5, which is what Unicode says and what Python's
  -- unicodedata answers -- and it is NOT what a real client does.
  -- nfcnormalize never expands a singleton, so U+212B comes back unchanged,
  -- and nfdnormalize expands it and then writes a NUL codepoint. Measured
  -- 2026-09-03, probes NORM1/NORM2/NORM3; the full rule is pinned by
  -- tests/unicode_normalize_runtime.cmake.
  want("U+212B nfc is unchanged", utf8.nfcnormalize("\226\132\171"), "\226\132\171")
  want("U+212B nfd expands and adds a NUL", utf8.nfdnormalize("\226\132\171"), "\065\204\138\000")
end

-- debug additions accepted, no offline effect
do
  for _, n in ipairs({"profilebegin","profileend","getmemorycategory",
                      "setmemorycategory","resetmemorycategory","dumpcodesize"}) do
    want("debug." .. n .. " exists", type(debug[n]), "function")
  end
  want("profilebegin is callable", (pcall(debug.profilebegin, "x")), true)
  want("setmemorycategory is callable", (pcall(debug.setmemorycategory, "x")), true)
end

-- _G and shared are plain tables, NOT the global environment
want("_G.print is nil", _G.print, nil)
want("shared.print is nil", shared.print, nil)
want("_G == shared", _G == shared, false)
want("_G is a table", type(_G), "table")
do
  local n = 0
  for _ in pairs(_G) do n = n + 1 end
  want("_G starts empty", n, 0)
end
total = total + bad
end
blocks = blocks + 1

do -- ROBLOX_EMULATION: record datatypes
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("  DOC-DIFF %-44s got [%s] doc says [%s]", label, tostring(got), tostring(expected)))
  end
end
local function e(f) local ok,m = pcall(f) return ok and "<no raise>" or (tostring(m):gsub("^.-:%d+: ","")) end

-- the missing-member message is NOT uniform: quoted on some, bare on others
want("RotationCurveKey (quoted)",
     e(function() return RotationCurveKey.new(0, CFrame.new()).RotationValue end),
     "'RotationValue' is not a valid member of RotationCurveKey")
want("CatalogSearchParams (quoted)",
     e(function() return CatalogSearchParams.new().NOT_A_REAL_MEMBER end),
     "'NOT_A_REAL_MEMBER' is not a valid member of CatalogSearchParams")
want("Content (bare)",
     e(function() return Content.none.Value end),
     "Value is not a valid member of Content")
want("SecurityCapabilities (bare)",
     e(function() return SecurityCapabilities.new().Capabilities end),
     "Capabilities is not a valid member of SecurityCapabilities")

-- the enum-argument message is a property of the DATATYPE, not the enum
want("FloatCurveKey enum message",
     e(function() return FloatCurveKey.new(0, 5, "Cubic") end),
     "Invalid value for enum 'KeyInterpolationMode'")
want("SecurityCapabilities enum message",
     e(function() return SecurityCapabilities.new("RunClientScript") end),
     "Invalid value for enum 'SecurityCapability'")
want("TweenInfo enum message",
     e(function() return TweenInfo.new(1, "Quad") end),
     "TweenInfo.new second argument expects Enum.EasingStyle input")
-- ...and PathWaypoint does not refuse a string at all
want("PathWaypoint accepts and DISCARDS a string",
     (pcall(function() return PathWaypoint.new(Vector3.new(), "Walk") end)), true)

-- SharedTable: constructs, then raises on every index (a LOUD failure)
want("SharedTable constructs", (pcall(function() return SharedTable.new() end)), true)
want("SharedTable raises on index",
     (pcall(function() return SharedTable.new().anything end)), false)
total = total + bad
end
blocks = blocks + 1

do -- ROBLOX_EMULATION: enum interning, loadstring
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("  DOC-DIFF %-46s got [%s] doc says [%s]", label, tostring(got), tostring(expected)))
  end
end

-- EnumItems are interned: RAW identity, the thing __eq cannot reveal
do
  local z = Enum.Axis.Z
  want("GetEnumItems()[3] is the same object", rawequal(z, Enum.Axis:GetEnumItems()[3]), true)
  want("FromValue(2) is the same object", rawequal(z, Enum.Axis:FromValue(2)), true)
  want("FromName('Z') is the same object", rawequal(z, Enum.Axis:FromName("Z")), true)
  local t = {}
  t[Enum.Axis.Z] = "hit"
  want("a table keyed by an EnumItem round-trips", t[Enum.Axis:FromValue(2)], "hit")
  -- the ARRAY is fresh per call and deliberately NOT interned
  want("GetEnumItems() array is fresh per call",
       rawequal(Enum.Axis:GetEnumItems(), Enum.Axis:GetEnumItems()), false)
  -- interned items are immutable
  want("EnumItem.Name refuses assignment", (pcall(function() z.Name = "x" end)), false)
  want("EnumItem.Value refuses assignment", (pcall(function() z.Value = 9 end)), false)
  want("a new field refuses assignment", (pcall(function() z.Whatever = 1 end)), false)
end

-- loadstring: source only, bytecode never accepted
do
  want("loadstring exists", type(loadstring), "function")
  local f = loadstring("return 1")
  want("loadstring compiles source", f and f(), 1)
  local g, err = loadstring("LuaP")
  want("a binary chunk returns nil", g, nil)
  want("...with a compile error, not a raise", type(err), "string")
  -- *** ASSERT THE PREFIX, NOT THE SENTENCE. *** That a binary chunk is fed to
  -- the compiler as SOURCE, is named after that source, and fails on line 1 is
  -- this host's behaviour. The wording after the prefix belongs to the Luau
  -- parser and moves with the Luau version -- the doc carried an older one
  -- ("Expected identifier when parsing expression") for a long time, which is
  -- exactly the kind of claim that should never have been pinned verbatim.
  local wantPrefix = '[string "LuaP"]:1: '
  want("...named after the source, failing on line 1",
       string.sub(tostring(err), 1, #wantPrefix), wantPrefix)
end
total = total + bad
end
blocks = blocks + 1
do -- README: the executor debug-routine table
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("  DOC-DIFF %-46s got [%s] README says [%s]", label, tostring(got), tostring(expected)))
  end
end

-- debug.getlocals: "a plain table of values plus n, each ALSO KEYED BY NAME --
-- the same shape getupvalues, getconstants, getprotos and getstack return"
do
  local report
  local function f()
    local alpha, beta = 7, "b"
    report = debug.getlocals(1)
  end
  f()
  want("getlocals n", report.n, 2)
  want("getlocals[1] positional", report[1], 7)
  want("getlocals keyed by NAME (alpha)", report.alpha, 7)
  want("getlocals keyed by NAME (beta)", report.beta, "b")
end

-- the README claims the SAME SHAPE for these four
do
  local function g() return 1 end
  want("getconstants returns a table", type(debug.getconstants(g)), "table")
  want("getprotos returns a table", type(debug.getprotos(g)), "table")
  want("getupvalues returns a table", type(debug.getupvalues(g)), "table")
  want("getstack returns a table", type(debug.getstack(1)), "table")
  want("...and each carries n", type(debug.getstack(1).n), "number")
end

-- debug.setlocal: "returns the name written, or nil when there is no such local"
do
  local function h()
    local only = 1
    return debug.setlocal(1, 1, 2), debug.setlocal(1, 99, 0)
  end
  local a, b = h()
  want("setlocal returns the name", a, "only")
  want("setlocal past the end returns nil", b, nil)
end

-- debug.gethook: "hook, mask, count"
do
  want("gethook with no hook set", (debug.gethook()), nil)
  local function noop() end
  debug.sethook(noop, "l", 0)
  local hk, mask = debug.gethook()
  want("gethook returns the hook", hk, noop)
  want("gethook returns the mask", mask, "l")
  debug.sethook()
  want("sethook() with no arguments clears", (debug.gethook()), nil)
end

-- debug.getregistry: "The Luau registry table."
want("getregistry returns a table", type(debug.getregistry()), "table")

-- setproto is --unsafe only
want("setproto refuses without --unsafe",
     (pcall(debug.setproto, function() end, 1, function() end)), false)
total = total + bad
end
blocks = blocks + 1

do -- DEBUGGER.md: getlocals / getlocal on a function that is NOT running
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("  DOC-DIFF %-38s got [%s] doc says [%s]", label, tostring(got), tostring(expected)))
  end
end

-- DEBUGGER.md described getlocals as returning {name=,value=,live=,register=}
-- records, with a returned function reporting `hi nil false 0`. It never did.
-- The record builder (pushDeclaredLocals) exists in the source and has NO
-- CALLERS; lDebugGetLocals deliberately answers {n = 0} instead and says so.
-- The doc was corrected to match; this holds the two together.
local function test()
  local hi = "123"
end
test()

local locals = debug.getlocals(test)
want("getlocals(returned f) is a table", type(locals), "table")
want("getlocals(returned f).n is 0", locals.n, 0)
want("getlocals(returned f) has no [1]", locals[1], nil)
want("getlocals(returned f) has no name key", locals.hi, nil)
-- The record fields the old text promised must be absent, not merely unused.
want("no record shape at [1]", type(locals[1]), "nil")

-- *** THE NAMES ARE STILL REACHABLE, one at a time. *** This half of the doc
-- was right and is the reason the getlocals behaviour is acceptable.
local declaredName, declaredValue = debug.getlocal(test, 1)
want("getlocal(returned f) gives the declared name", declaredName, "hi")
want("getlocal(returned f) gives no value", declaredValue, nil)

-- getstack/setstack are documented as the EXCEPTION: register slots exist only
-- while a frame is live, so these still raise.
want("getstack raises for a returned f", (pcall(debug.getstack, test, 1)), false)
want("setstack raises for a returned f", (pcall(debug.setstack, test, 1, 5)), false)

-- setlocal returns the NAME it wrote, so a caller can tell a hit from a miss.
local function target()
  local alpha, beta = 1, "before"
  want("setlocal by level returns the name", debug.setlocal(1, 1, 99), "alpha")
  want("setlocal by function returns the name", debug.setlocal(target, 2, "after"), "beta")
  want("setlocal actually wrote alpha", alpha, 99)
  want("setlocal actually wrote beta", beta, "after")
  want("setlocal misses return nil", debug.setlocal(1, 99, 0), nil)
end
target()

total = total + bad
end
blocks = blocks + 1

do -- ROBLOX_EMULATION: the local player's identity
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("  DOC-DIFF %-38s got [%s] doc says [%s]", label, tostring(got), tostring(expected)))
  end
end

-- The name and account age were "LocalPlayer" and 0 until they were decided.
-- Both were values no real account can have, and protectors read both -- Name
-- for per-user gating, AccountAge for the "new account" heuristics that gate
-- free trials. These are a CHOICE rather than a capture, which is why they live
-- here rather than in the captured-defaults table.
local player = game:GetService("Players").LocalPlayer
want("LocalPlayer.Name", player.Name, "petduplicatordude")
want("LocalPlayer.DisplayName", player.DisplayName, "petduplicatordude")
want("LocalPlayer.AccountAge", player.AccountAge, 913)
want("LocalPlayer.UserId", player.UserId, 4484524399)
want("GetFullName", player:GetFullName(), "Players.petduplicatordude")

-- Roblox names the character model after the player; it must track the name.
want("Character tracks the name", player.Character and player.Character.Name,
     "petduplicatordude")

-- AccountAge is set on the LOCAL player only. Any other Player keeps the class
-- default, so a blanket change would show up here.
want("other Player keeps the default", Instance.new("Player").AccountAge, 0)

total = total + bad
end
blocks = blocks + 1

do -- ROBLOX_EMULATION: Loaded is an EVENT, IsLoaded is the boolean
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("  DOC-DIFF %-38s got [%s] doc says [%s]", label, tostring(got), tostring(expected)))
  end
end

-- game.Loaded was set as a boolean PROPERTY, which shadowed the signal that
-- kSignalOwners already scoped. `game.Loaded:Wait()` -- an idiom real scripts
-- use constantly -- failed with "attempt to index boolean" where a client hands
-- back an RBXScriptSignal. The boolean belongs on game:IsLoaded(), which is a
-- separate member -- false until Loaded fires, 100 ms into the script (this
-- block runs before the script has yielded once).
want("game.Loaded is a signal", typeof(game.Loaded), "RBXScriptSignal")
want("game:IsLoaded() is false before Loaded", game:IsLoaded(), false)
want("the signal is still truthy", game.Loaded and true or false, true)
want("it connects", (pcall(function() return game.Loaded:Connect(function() end) end)), true)

-- The scoping that makes this safe: a name can be an EVENT on one class and a
-- PROPERTY on another, and kSignalOwners keeps them apart. Explosion.Hit is a
-- signal while Mouse.Hit is a CFrame; Sound.Looped is a boolean while
-- AudioPlayer.Looped is an event.
want("Explosion.Hit is a signal", typeof(Instance.new("Explosion").Hit), "RBXScriptSignal")
want("Sound.Looped is a boolean", typeof(Instance.new("Sound").Looped), "boolean")

total = total + bad
end
blocks = blocks + 1

print("DC| blocks = " .. tostring(blocks))
print("DC| wrong = " .. tostring(total))
