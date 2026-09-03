-- FloatCurveKey and RotationCurveKey, pinned against a real client.
--
-- Captured 2026-08-30 (studio-harness DTYPE1/DTYPE2/DTYPE3/DTYPE4). Before that
-- capture this host had FloatCurveKey wrong in three ways and RotationCurveKey
-- constructing a record with NO MEMBERS AT ALL -- it answered
-- "Time is not a valid member of RotationCurveKey" for every one of the five a
-- client exposes.
--
-- None of these defects RAISED on the way in. A guest building a rotation curve
-- got an object that constructed happily and then refused every read, and a
-- guest reading FloatCurveKey.LeftTangent got 0 where a client gives nil. That
-- is the present-but-wrong class: no sample stops, the answers are just
-- different. Hence a fixture that checks VALUES, not existence.

local failures = 0
local function check(label, got, want)
    local ok = got == want
    if not ok then
        failures += 1
        print(string.format("FAIL %s: got %s want %s", label, tostring(got), tostring(want)))
    else
        print(string.format("ok   %s = %s", label, tostring(got)))
    end
end

local function errorOf(fn)
    local ok, err = pcall(fn)
    if ok then return "<did not raise>" end
    -- strip a "chunk:line: " prefix if the message carries one, so the test
    -- pins the SENTENCE rather than this file's line numbering
    local text = tostring(err)
    return (text:gsub("^%[?[^%]\n]*%]?:%d+:%s*", ""))
end

-- ---------------------------------------------------------------- arity ----
-- Two OR three arguments. A client accepts the two-argument form and defaults
-- the interpolation to Cubic; this host used to demand three. Every wrong count
-- gives the SAME bare sentence, measured at 0, 1 and 4 arguments.
check("fck.new() error", errorOf(function() return FloatCurveKey.new() end),
    "FloatCurveKey.new expects 2 or 3 input arguments")
check("fck.new(0) error", errorOf(function() return FloatCurveKey.new(0) end),
    "FloatCurveKey.new expects 2 or 3 input arguments")
check("fck.new(4 args) error",
    errorOf(function() return FloatCurveKey.new(0, 1, Enum.KeyInterpolationMode.Cubic, 9) end),
    "FloatCurveKey.new expects 2 or 3 input arguments")
check("rck.new(0) error", errorOf(function() return RotationCurveKey.new(0) end),
    "RotationCurveKey.new expects 2 or 3 input arguments")
check("rck.new(4 args) error",
    errorOf(function() return RotationCurveKey.new(0, CFrame.new(), Enum.KeyInterpolationMode.Cubic, 9) end),
    "RotationCurveKey.new expects 2 or 3 input arguments")

-- The two-argument form works and defaults to Cubic.
local f2 = FloatCurveKey.new(0, 5)
check("fck 2-arg interpolation", tostring(f2.Interpolation), "Enum.KeyInterpolationMode.Cubic")
check("fck 2-arg Time", f2.Time, 0)
check("fck 2-arg Value", f2.Value, 5)

-- ------------------------------------------------------------- tangents ----
-- *** THE TWO TYPES DIFFER HERE. *** FloatCurveKey leaves them nil until
-- written; RotationCurveKey starts them at 0. The old code gave both a 0.
check("fck LeftTangent starts nil", f2.LeftTangent, nil)
check("fck RightTangent starts nil", f2.RightTangent, nil)
check("fck tostring fresh", tostring(f2), "{Cubic, 0, 5, nil, nil}")

f2.LeftTangent = 7
check("fck tostring after L=7", tostring(f2), "{Cubic, 0, 5, 7, nil}")
f2.RightTangent = -2.5
check("fck tostring after R=-2.5", tostring(f2), "{Cubic, 0, 5, 7, -2.5}")
check("fck LeftTangent reads back", f2.LeftTangent, 7)

-- A client does NOT type-check a tangent write; refusing the string would be a
-- divergence in the strict direction, which is just as visible as the loose one.
local looseOk = pcall(function() f2.LeftTangent = "x" end)
check("fck tangent write is untyped", looseOk, true)

-- Time is writable too.
local f3 = FloatCurveKey.new(0, 5)
f3.Time = 3
check("fck Time writable", f3.Time, 3)

-- Equality is componentwise and includes the tangents.
local g, h = FloatCurveKey.new(0, 5), FloatCurveKey.new(0, 5)
check("fck equal when identical", g == h, true)
h.LeftTangent = 7
check("fck unequal when tangent differs", g == h, false)

-- ------------------------------------------------- RotationCurveKey ----
local r = RotationCurveKey.new(1, CFrame.new(4, 5, 6))
check("rck Time", r.Time, 1)
check("rck Interpolation", tostring(r.Interpolation), "Enum.KeyInterpolationMode.Cubic")
check("rck LeftTangent starts 0", r.LeftTangent, 0)
check("rck RightTangent starts 0", r.RightTangent, 0)

-- *** THE POSITION IS DROPPED. *** new(1, CFrame.new(4,5,6)).Value is the
-- IDENTITY on a client: only the 3x3 basis survives. Measured, not assumed --
-- it is the sort of thing that looks like a bug in a capture until you see it
-- reproduce on every rotated input.
check("rck Value drops position", tostring(r.Value), "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
check("rck tostring", tostring(r), "{Cubic, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0}")

-- Writing Value drops the position on the same rule as construction.
local rw = RotationCurveKey.new(0, CFrame.new())
rw.Value = CFrame.new(9, 9, 9)
check("rck write Value drops position", tostring(rw.Value), "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
rw.LeftTangent = 4
check("rck tostring after writes", tostring(rw),
    "{Cubic, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 4, 0}")

-- A non-CFrame value is not refused; it yields the identity.
local rn = RotationCurveKey.new(0, 5, Enum.KeyInterpolationMode.Cubic)
check("rck numeric value -> identity", tostring(rn.Value), "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")

-- All five members exist on a rotation key. This is the assertion that would
-- have caught the original defect.
for _, name in ipairs({"Time", "Value", "Interpolation", "LeftTangent", "RightTangent"}) do
    local ok = pcall(function() return r[name] end)
    check("rck ." .. name .. " readable", ok, true)
end

-- ------------------------------------------------------ error wording ----
-- The bare enum sentence, NOT the positioned luaL one. A number is refused too,
-- so this is not enum coercion.
check("rck string interpolation error",
    errorOf(function() return RotationCurveKey.new(0, CFrame.new(), "Cubic") end),
    "Invalid value for enum 'KeyInterpolationMode'")
check("fck number interpolation error",
    errorOf(function() return FloatCurveKey.new(0, 5, 3) end),
    "Invalid value for enum 'KeyInterpolationMode'")

-- The member name is QUOTED for RotationCurveKey. It is bare for Content and
-- SecurityCapabilities on the same client, so this is per-datatype, not a
-- global style.
check("rck absent member is quoted",
    errorOf(function() return r.RotationValue end),
    "'RotationValue' is not a valid member of RotationCurveKey")

if failures == 0 then
    print("CURVE-KEYS OK")
else
    print(string.format("CURVE-KEYS FAILED (%d)", failures))
end
