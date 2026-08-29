--!nonstrict
-- Regression test for --path2d-substitute.
--
-- The flag exists because the Luraph v15 runtime checks that Instance.new is the
-- original C function via debug.info, so a Lua wrapper cannot instrument those
-- samples at all -- substituting a Path2D query result has to happen in the host.
--
-- What is asserted here is the CONTRACT, not any particular value:
--   * a listed query returns the mapped value verbatim
--   * an UNLISTED query still computes normally and is not fabricated
--   * the argument matches on its bit pattern, so a plain decimal in the map
--     file matches the double the guest passes
--
-- That last one is the reason this test exists. The first implementation keyed on
-- the argument's TEXT and silently missed 4 of 5 real keys, because "%.17g"
-- renders 0.77777779102325 as 0.77777779102324995. A miss is invisible -- the
-- query just computes -- so nothing would have failed.

local failures = 0
local function ok(label, condition)
    if not condition then
        failures = failures + 1
        print(string.format("FAIL %s", label))
    end
end
local function exact(label, got, want)
    local text = string.format("%.17g", got)
    if text ~= want then
        failures = failures + 1
        print(string.format("FAIL %s: got %s want %s", label, text, want))
    end
end

local gui = Instance.new("ScreenGui")
local frame = Instance.new("Frame")
frame.Size = UDim2.new(0, 173, 0, 293)
frame.Parent = gui
local path = Instance.new("Path2D")
path.Parent = frame
path:SetControlPoints({
    Path2DControlPoint.new(UDim2.new(0.25, -3, 0.375, 0), UDim2.new(0, 0, 0, 0),
                           UDim2.new(-0.0625, 5, 0, 6)),
    Path2DControlPoint.new(UDim2.new(0.5, 1, 0.125, 7), UDim2.new(0, -7, 0, -6),
                           UDim2.new(0, 0, 0, 0)),
})

-- listed in the map with a non-trivial decimal: the bit-pattern key is what
-- makes this match at all
local listed = path:GetPositionOnCurveArcLength(0.77777779102325)
exact("listed POCarc X is the mapped value", listed.X.Scale, "0.125")
exact("listed POCarc Y is the mapped value", listed.Y.Scale, "0.875")

local tangent = path:GetTangentOnCurveArcLength(0.5)
exact("listed TOCarc X is the mapped value", tangent.X, "11")
exact("listed TOCarc Y is the mapped value", tangent.Y, "22")

exact("listed GetLength is the mapped value", path:GetLength(), "1234.5")

-- NOT listed: must still be computed. The values are deliberately absurd in the
-- map above, so a fabricated answer here would be obvious rather than plausible.
local unlisted = path:GetPositionOnCurveArcLength(0.25)
ok("unlisted POCarc still computes", unlisted.X.Scale > -1 and unlisted.X.Scale < 1
    and unlisted.X.Scale ~= 0.125)
local plain = path:GetPositionOnCurve(0.25)
ok("unlisted plain POC still computes", plain.X.Scale ~= 0.125)

if failures == 0 then
    print("path2d-substitute-ok")
else
    error(string.format("path2d substitute: %d check(s) failed", failures))
end
