--!nolint
-- VM limits and error text, pinned against Studio (RBX_52).
--
-- These are exactly the things an obfuscated loader probes to decide whether it
-- is running on a real client: the depth at which recursion gives up, how deeply
-- pcall can nest, and the precise wording of a handful of errors. A host that
-- differs on any of them is trivially detectable, and none of it was covered.
--
-- The depths are BUILD-SENSITIVE. They fall out of the interpreter's C stack
-- budget, so a compiler flag change or a Luau update can move them silently while
-- every other test still passes. That is the main reason they are pinned here.

local failures = 0
local function eq(label, got, want)
    if got ~= want then
        failures = failures + 1
        print(string.format("FAIL %s: got %s want %s", label, tostring(got), tostring(want)))
    end
end

-- Depth counters. Each drives the interpreter to its limit under pcall and
-- reports how many frames it managed.
local function plainDepth()
    local n = 0
    local function f() n = n + 1; f() end
    pcall(f)
    return n
end
local function tailDepth()
    local n = 0
    local function f() n = n + 1; return f() end
    pcall(f)
    return n
end
local function pcallDepth()
    local n = 0
    local function f() n = n + 1; pcall(f) end
    pcall(f)
    return n
end
local function coroutineDepth()
    local n = 0
    local function f() n = n + 1; f() end
    local co = coroutine.create(function() f() end)
    coroutine.resume(co)
    return n
end

eq("lua recursion depth", plainDepth(), 19997)
eq("tailcall depth",      tailDepth(), 19997)
eq("nested pcall depth",  pcallDepth(), 9999)
eq("coroutine depth",     coroutineDepth(), 19999)

-- Error text. The position prefix is stripped because it carries this file's
-- path; everything after it is what a client produces verbatim.
local function errText(fn)
    local ok, err = pcall(fn)
    if ok then return "<no error>" end
    return (tostring(err):gsub("^.*:%d+: ", ""))
end

eq("stack overflow text", errText(function() local function f() f() end f() end),
    "stack overflow")
eq("Enum.FromValue no argument", errText(function() return Enum.Material.FromValue() end),
    "missing argument #1 to 'FromValue' (Enum expected)")
eq("Enum.FromName no argument", errText(function() return Enum.Material.FromName() end),
    "missing argument #1 to 'FromName' (Enum expected)")
eq("EnumItem.IsA no argument", errText(function() return Enum.Material.Plastic.IsA() end),
    "missing argument #1 to 'IsA' (EnumItem expected)")
eq("readonly table modify", errText(function() local t = table.freeze({}) t.a = 1 end),
    "attempt to modify a readonly table")
eq("index nil with nil", errText(function() local x = nil return x[nil] end),
    "attempt to index nil with nil")

-- loadstring EXISTS on a client and raises when called -- it is not absent, which
-- matters because a probe that only checks `loadstring == nil` sees a function and
-- concludes it is on an executor. The message carries no position prefix.
eq("loadstring is a function", type(loadstring), "function")
eq("loadstring refuses", errText(function() return loadstring("return 1") end),
    "loadstring() is not available")

-- SERVICE SURFACE AN OBFUSCATED LOADER READS BEFORE IT COMMITS TO ANYTHING.
-- Measured against Studio (RBX_26).
local http = game:GetService("HttpService")

-- HttpEnabled RAISED on read here, so an ordinary property access that works on
-- a client aborted the script. The capture records the type but not the value,
-- so the documented default is used and only the TYPE is asserted as measured.
eq("HttpService.HttpEnabled type", type(http.HttpEnabled), "boolean")

-- A client reports one message for every malformed document, with no position
-- and no detail. This host reported its own parser diagnostic ("invalid JSON
-- literal at byte 0"), which is more useful and completely wrong.
eq("JSONDecode failure text", errText(function() return http:JSONDecode("{bad") end),
    "Can't parse JSON")

-- ... and valid documents must still decode. The first version of the message
-- fix moved the raise OUTSIDE the failure branch, so every document failed; this
-- assertion is what makes that impossible to ship again.
do
    local ok, value = pcall(function() return http:JSONDecode('{"a":1}').a end)
    if not ok or value ~= 1 then
        failures = failures + 1
        print(string.format("FAIL JSONDecode on valid input: ok=%s value=%s",
            tostring(ok), tostring(value)))
    end
end

-- RunService predicates. IsStudio is deliberately FALSE and is NOT a defect:
-- this host presents itself as a real player client, down to sending a
-- Roblox/WinInet User-Agent rather than RobloxStudio, and a check that asks both
-- would catch the two disagreeing. A Studio capture answers true because Studio
-- is a different environment, not because this is wrong.
local run = game:GetService("RunService")
eq("RunService:IsStudio", run:IsStudio(), false)
eq("RunService:IsClient", run:IsClient(), true)
eq("RunService:IsRunning", run:IsRunning(), true)

-- Random:NextUnitVector, against Studio (RBX_53, RBX_111).
--
-- Two things are asserted and the SECOND matters more. The vectors themselves are
-- bit-exact on six seeds -- but the draw ACCOUNTING is the part that silently
-- corrupts everything downstream: this used Marsaglia rejection over two
-- nextDouble() calls per attempt, so it consumed at least two draw pairs and
-- sometimes more, where a client consumes exactly one. Any script drawing after a
-- unit vector was reading a different stream position from that point on.
--
-- The vectors below are the SECOND of each seed, so they only reproduce if the
-- first call consumed the right number of draws too.
local unitVectors = {
    { 1121646050, -0.80132180452346802, -0.22982615232467651, 0.55232536792755127 },
    { 1848853924, -0.68859940767288208, -0.72072088718414307, -0.07995152473449707 },
    { 0, 0.20298026502132416, 0.16289705038070679, -0.96553796529769897 },
    { 1, 0.24933037161827087, 0.40982198715209961, -0.87742823362350464 },
    { -1, 0.0059819556772708893, 0.99555677175521851, 0.093972444534301758 },
    { 42, 0.52142351865768433, 0.14696091413497925, 0.84054744243621826 },
}
for _, row in ipairs(unitVectors) do
    local generator = Random.new(row[1])
    generator:NextUnitVector()
    local vector = generator:NextUnitVector()
    if vector.X ~= row[2] or vector.Y ~= row[3] or vector.Z ~= row[4] then
        failures = failures + 1
        print(string.format("FAIL NextUnitVector seed %d: got %.17g %.17g %.17g",
            row[1], vector.X, vector.Y, vector.Z))
    end
end

-- ONE draw pair, so a NextNumber after a unit vector is the SECOND of the stream.
do
    local afterVector = Random.new(42)
    afterVector:NextUnitVector()
    local plain = Random.new(42)
    plain:NextNumber()
    if afterVector:NextNumber() ~= plain:NextNumber() then
        failures = failures + 1
        print("FAIL NextUnitVector consumed the wrong number of draws")
    end
end

if failures == 0 then
    print("vm-limits-ok")
else
    error(string.format("vm limits: %d check(s) failed", failures))
end
