--!nolint
-- Datatype properties that are FLOAT32 on a Roblox client and were doubles here.
--
-- Every expected value below was measured in Studio (RBX_54 / RBX_59) and is
-- written out in full: a f32-roundtrip check alone would pass on a value that is
-- float32 but wrong, and the point of these is that they match Roblox exactly.
--
-- The failure this class produces is invisible to ordinary comparison: the
-- numbers print the same to a few digits and compare equal under tolerance. A
-- Luraph v15 loader folds them into a decryption key, so one wrong ULP turns the
-- whole program into garbage.

local failures = 0
local function exact(label, got, want)
    local text = string.format("%.17g", got)
    if text ~= want then
        failures = failures + 1
        print(string.format("FAIL %s: got %s want %s", label, text, want))
    end
end
local function f32(x)
    local b = buffer.create(4)
    buffer.writef32(b, 0, x)
    return buffer.readf32(b, 0)
end
local function isF32(label, value)
    if value ~= f32(value) then
        failures = failures + 1
        print("FAIL " .. label .. " is not a float32: " .. string.format("%.17g", value))
    end
end

exact("Vector2.Magnitude(1,1)",  Vector2.new(1, 1).Magnitude,        "1.4142135381698608")
exact("Vector2.Magnitude(8,..)", Vector2.new(8, 29.28125).Magnitude, "30.354433059692383")
exact("Vector3:Dot",             Vector3.new(1,2,3):Dot(Vector3.new(0.1,0.2,0.3)), "1.4000000953674316")
exact("Vector3:Angle parallel",  Vector3.new(1,2,3):Angle(Vector3.new(2,4,6)),     "0")
exact("NumberRange.Min",         NumberRange.new(0.1, 0.9).Min,      "0.10000000149011612")

local h, s = Color3.new(0.2, 0.4, 0.6):ToHSV()
exact("Color3:ToHSV h", h, "0.58333331346511841")
exact("Color3:ToHSV s", s, "0.66666668653488159")

local _, angle = CFrame.Angles(0.3, 0.4, 0.5):ToAxisAngle()
exact("CFrame:ToAxisAngle angle", angle, "0.74406415224075317")
exact("CFrame:Lerp .Y", CFrame.new(0,1,0):Lerp(CFrame.new(0,3,0), 0.2).Y, "1.3999999761581421")

-- Storage width: these are stored as float32 on a client and were doubles here.
-- Each must be constructed with a value that is NOT exactly representable in
-- float32 -- the whole class hid for months behind probes that used 0.5, which
-- is exact in both widths and therefore cannot show the difference.
exact("NumberSequenceKeypoint.Time",  NumberSequenceKeypoint.new(0.3, 0.7).Time, "0.30000001192092896")
exact("ColorSequenceKeypoint.Time",   ColorSequenceKeypoint.new(0.3, Color3.new(1,0,0)).Time, "0.30000001192092896")
exact("PhysicalProperties.Density",   PhysicalProperties.new(1.1, 2.2, 0.3).Density, "1.1000000238418579")

-- CFrame stores its POSITION as float32. Read through GetComponents, which does
-- not round on access -- .X does, and that is what hid this.
local wide = CFrame.new(1.1, 2.2, 3.3)
local comp = {wide:GetComponents()}
exact("CFrame components[1]", comp[1], "1.1000000238418579")
exact("CFrame components[2]", comp[2], "2.2000000476837158")
exact("CFrame components[3]", comp[3], "3.2999999523162842")
if comp[1] ~= wide.X then
    failures = failures + 1
    print("FAIL CFrame GetComponents disagrees with .X")
end

-- Lerp is float32 THROUGHOUT on a client, not double rounded once.
exact("Vector3:Lerp(8,1,0.3)", Vector3.new(8,0,0):Lerp(Vector3.new(1,0,0), 0.3).X, "5.8999996185302734")
exact("Vector2:Lerp(8,1,0.3)", Vector2.new(8,0):Lerp(Vector2.new(1,0), 0.3).X, "5.8999996185302734")

-- The transform accumulates in float32 too, and PointToObjectSpace subtracts
-- BEFORE rotating -- so a frame's own position maps to exactly the zero vector.
local m1 = CFrame.new(1.1, 2.2, 3.3) * CFrame.Angles(0.3, 0.4, 0.5)
local m2 = CFrame.new(0.5, -1.5, 2.5) * CFrame.Angles(-0.2, 0.1, 0.7)
exact("(cf * cf2).X", (m1 * m2).X, "3.1400694847106934")
exact("PointToObjectSpace self .Y", m1:PointToObjectSpace(m1.Position).Y, "0")

-- Color3.fromHex existed on Roblox and was missing here entirely.
exact("Color3.fromHex G", Color3.fromHex("112233").G, "0.13333334028720856")

-- Vector3.Magnitude must agree with the native library on the SAME vector.
-- These disagreed before: the property answered a double, vector.magnitude a float.
local v = Vector3.new(1, 1, 1)
if v.Magnitude ~= vector.magnitude(v) then
    failures = failures + 1
    print("FAIL Vector3.Magnitude disagrees with vector.magnitude")
end

-- CFrame's two routes to the same component must agree; .Position was narrowed
-- through pushValue while .X/.Y/.Z read the double directly.
local c = CFrame.new(1.1, 2.2, 3.3) * CFrame.Angles(0.3, 0.4, 0.5)
for _, axis in ipairs({"X", "Y", "Z"}) do
    isF32("CFrame." .. axis, c[axis])
    isF32("CFrame:Inverse()." .. axis, c:Inverse()[axis])
end
if c.Position.X ~= c.X or c.Position.Y ~= c.Y or c.Position.Z ~= c.Z then
    failures = failures + 1
    print("FAIL CFrame .Position and .X/.Y/.Z disagree")
end

-- Path2D, from the same measurement round.
local gui = Instance.new("ScreenGui")
local path = Instance.new("Path2D")
path.Parent = gui
local rect = path:GetBoundingRect()
if rect.Min.X >= 0 or rect.Max.X <= 0 then
    failures = failures + 1
    print("FAIL empty Path2D GetBoundingRect signs are inverted")
end
local ok, err = pcall(function() return path:GetPositionOnCurve(0.5) end)
if ok or tostring(err) ~= "Path2D:GetPositionOnCurve() attempting to query with zero segments" then
    failures = failures + 1
    print("FAIL Path2D zero-segment message: " .. tostring(err))
end

if failures == 0 then
    print("f32-surface-ok")
else
    error(string.format("f32 surface: %d check(s) failed", failures))
end
