--!nolint
-- EnumItems are SINGLETONS in Roblox. Every accessor must return the SAME
-- object, because table indexing on userdata uses RAW IDENTITY and not __eq.
--
-- This defect was invisible to every value-level probe for the whole of the
-- Luraph v15 investigation: tostring, typeof and == all agreed while rawequal
-- was false, so an EnumItem used as a table key silently missed here and hit on
-- Roblox. Each assertion below is a route that was measured against Studio.

local failures = 0
local function check(label, condition)
    if not condition then
        failures = failures + 1
        print("FAIL " .. label)
    end
end

local direct = Enum.Axis.Z
local items  = Enum.Axis:GetEnumItems()
local byVal  = Enum.Axis:FromValue(2)
local byName = Enum.Axis:FromName("Z")

-- Every route yields ONE object.
check("direct is stable",      rawequal(direct, Enum.Axis.Z))
check("GetEnumItems interned", rawequal(direct, items[3]))
check("FromValue interned",    rawequal(direct, byVal))
check("FromName interned",     rawequal(direct, byName))
check("items == FromValue",    rawequal(items[3], byVal))

-- The enum and the container above it were already correct; keep them that way.
check("Enum.Axis stable", rawequal(Enum.Axis, Enum.Axis))

-- The ARRAY is freshly built per call on both hosts -- it is the items inside
-- that must be shared. Interning the items must not accidentally intern this.
check("GetEnumItems array is fresh",
      not rawequal(Enum.Axis:GetEnumItems(), Enum.Axis:GetEnumItems()))

-- The cross-route table round trips: the actual failure mode. All three of
-- these returned nil before interning and hit on Roblox.
local t = {}
t[direct] = "viaDirect"
check("store direct, load items", t[items[3]] == "viaDirect")
t = {}
t[items[3]] = "viaItems"
check("store items, load direct", t[direct] == "viaItems")
check("store items, load items",  t[Enum.Axis:GetEnumItems()[3]] == "viaItems")

-- Distinct items must NOT collapse into one object.
check("distinct items differ", not rawequal(Enum.Axis.X, Enum.Axis.Z))
check("distinct enums differ", not rawequal(Enum.Axis.X, Enum.NormalId.Right))

-- Interning must not disturb value semantics.
check("equality still holds", direct == items[3])
check("tostring unchanged",   tostring(direct) == "Enum.Axis.Z")
check("typeof unchanged",     typeof(direct) == "EnumItem")
check("Name unchanged",       direct.Name == "Z")
check("Value unchanged",      direct.Value == 2)
check("EnumType unchanged",   direct.EnumType == Enum.Axis)

-- Interning makes EnumItems SHARED, so guest mutation would now corrupt the
-- singleton for every later reader rather than one throwaway copy. Every write
-- route must stay refused; this is a stronger requirement after interning than
-- before it.
local shared = Enum.Axis.Z
local function refused(fn) return not (pcall(fn)) end
check("Name not assignable",     refused(function() shared.Name = "HACKED" end))
check("Value not assignable",    refused(function() shared.Value = 999 end))
check("EnumType not assignable", refused(function() shared.EnumType = Enum.Font end))
check("new field refused",       refused(function() shared.injected = true end))
check("setmetatable refused",    refused(function() setmetatable(shared, {}) end))
check("rawset refused",          refused(function() rawset(shared, "x", 1) end))
-- and the singleton is intact afterwards, by every route
check("Name survives",     Enum.Axis.Z.Name == "Z")
check("Value survives",    Enum.Axis.Z.Value == 2)
check("FromValue clean",   Enum.Axis:FromValue(2).Name == "Z")
check("identity survives", rawequal(Enum.Axis.Z, Enum.Axis:GetEnumItems()[3]))

if failures == 0 then
    print("enum-identity-ok")
else
    error(string.format("enum identity: %d check(s) failed", failures))
end
