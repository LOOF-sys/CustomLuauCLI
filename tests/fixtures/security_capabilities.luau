-- SecurityCapabilities, and Instance.Capabilities, pinned against a real client.
--
-- Captured 2026-08-30 at REAL LocalScript security level (studio-harness
-- SECCAP1, a Play-mode capture rather than the edit poller, because
-- fromCurrent() answers "what can the CALLING context do" and is therefore
-- security-level-sensitive by definition).
--
-- What was wrong: Instance.Capabilities answered `number 0` on every instance.
-- A client answers a SecurityCapabilities value with an empty tostring. So
-- `typeof(x.Capabilities)` read "number" here and "SecurityCapabilities" there
-- -- on Folder, Part, Script, LocalScript, Actor and ModuleScript alike, which
-- makes it a tamper tell available to anything that bothers to look. The write
-- side was wrong in BOTH directions too: it refused, as "read only", a write a
-- client accepts.

local failures = 0
local function check(label, got, want)
    if got ~= want then
        failures += 1
        print(string.format("FAIL %s: got %s want %s", label, tostring(got), tostring(want)))
    else
        print(string.format("ok   %s = %s", label, tostring(got)))
    end
end
local function errorOf(fn)
    local ok, err = pcall(fn)
    if ok then return "<did not raise>" end
    return (tostring(err):gsub("^%[?[^%]\n]*%]?:%d+:%s*", ""))
end

-- ------------------------------------------------------------ the type ----
check("typeof new()", typeof(SecurityCapabilities.new()), "SecurityCapabilities")
-- An empty set prints as the EMPTY STRING -- not "none", not the type name.
check("tostring new() is empty", tostring(SecurityCapabilities.new()), "")
check("tostring new() length", #tostring(SecurityCapabilities.new()), 0)

-- ---------------------------------------------------------- the ordering --
-- *** NOT argument order. *** Both of these print RunClientScript first, and
-- the two values compare EQUAL: it is a set, not a sequence.
local ab = SecurityCapabilities.new(Enum.SecurityCapability.Network,
                                    Enum.SecurityCapability.RunClientScript)
local ba = SecurityCapabilities.new(Enum.SecurityCapability.RunClientScript,
                                    Enum.SecurityCapability.Network)
check("order is canonical (a)", tostring(ab), "RunClientScript | Network")
check("order is canonical (b)", tostring(ba), "RunClientScript | Network")
check("argument order does not matter", ab == ba, true)

-- Duplicates collapse.
check("duplicates collapse",
    tostring(SecurityCapabilities.new(Enum.SecurityCapability.Network,
                                      Enum.SecurityCapability.Network)),
    "Network")

check("single capability",
    tostring(SecurityCapabilities.new(Enum.SecurityCapability.RunClientScript)),
    "RunClientScript")

-- ------------------------------------------------------- argument checks --
-- A STRING is refused, and so is a NUMBER: the usual enum coercion that other
-- datatypes allow does not apply here, and the sentence is the bare one.
check("string argument refused",
    errorOf(function() return SecurityCapabilities.new("RunClientScript") end),
    "Invalid value for enum 'SecurityCapability'")
check("number argument refused",
    errorOf(function() return SecurityCapabilities.new(0) end),
    "Invalid value for enum 'SecurityCapability'")

-- ------------------------------------------------------------ no members --
-- A client exposes none. The message is UNQUOTED for this type (it is quoted
-- for RotationCurveKey on the same client -- see curve_keys.luau).
check("no members",
    errorOf(function() return SecurityCapabilities.new().Capabilities end),
    "Capabilities is not a valid member of SecurityCapabilities")

-- ---------------------------------------------------------- fromCurrent ----
local current = SecurityCapabilities.fromCurrent()
check("fromCurrent typeof", typeof(current), "SecurityCapabilities")
-- The exact string a client printed, at LocalScript level AND at plugin level.
check("fromCurrent length", #tostring(current), 592)
check("fromCurrent first", tostring(current):match("^[^|]+"):gsub("%s+$", ""), "RunClientScript")
check("fromCurrent last", tostring(current):match("[^|]+$"):gsub("^%s+", ""), "AvatarBehavior")
check("fromCurrent is not empty", current == SecurityCapabilities.new(), false)

-- --------------------------------------------------- Instance.Capabilities --
-- The defect this fixture exists for.
for _, className in ipairs({"Folder", "Part", "Script", "LocalScript", "Actor", "ModuleScript"}) do
    local instance = Instance.new(className)
    check(className .. ".Capabilities typeof", typeof(instance.Capabilities),
        "SecurityCapabilities")
    check(className .. ".Capabilities is empty", tostring(instance.Capabilities), "")
end

do
    local folder = Instance.new("Folder")
    -- Refused, with the type named -- NOT "read only", which is what this host
    -- used to say and which was wrong about the reason as well as the outcome.
    check("write boolean refused", errorOf(function() folder.Capabilities = true end),
        "Unable to assign property Capabilities. SecurityCapabilities expected, got boolean")
    check("write number refused", errorOf(function() folder.Capabilities = 0 end),
        "Unable to assign property Capabilities. SecurityCapabilities expected, got number")
    -- ACCEPTED, and it reads back.
    local ok = pcall(function()
        folder.Capabilities = SecurityCapabilities.new(Enum.SecurityCapability.Network)
    end)
    check("write SecurityCapabilities accepted", ok, true)
    check("written value reads back", tostring(folder.Capabilities), "Network")
end

if failures == 0 then
    print("SECURITY-CAPABILITIES OK")
else
    print(string.format("SECURITY-CAPABILITIES FAILED (%d)", failures))
end
