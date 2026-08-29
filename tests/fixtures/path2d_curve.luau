--!nolint
-- Path2D curve evaluation, pinned against bit-exact Studio values (RBX_69).
--
-- These were expensive to find and are easy to lose: every value here depends on
-- the GROUPING of one float32 expression, and any of several mathematically
-- identical rewrites silently changes them.

local failures = 0
local function exact(label, got, want)
    local text = string.format("%.17g", got)
    if text ~= want then
        failures = failures + 1
        print(string.format("FAIL %s: got %s want %s", label, text, want))
    end
end

local gui = Instance.new("ScreenGui")
gui.Parent = game:GetService("Players").LocalPlayer:WaitForChild("PlayerGui")
local frame = Instance.new("Frame")
frame.Size = UDim2.new(0, 173, 0, 293)
frame.Parent = gui

local function CP(a, c, e, g, i, k)
    return Path2DControlPoint.new(UDim2.new(a, 0, c, 0), UDim2.new(e, 0, g, 0), UDim2.new(i, 0, k, 0))
end

-- The RBX_69 S1 shape: two control points, NON-dyadic scales. Dyadic values are
-- exactly representable and cannot show a precision difference at all, so a test
-- written with them would pass against a broken evaluator.
local path = Instance.new("Path2D")
path.Parent = frame
path:SetControlPoints({
    CP(0, 0,   0, 0,      0.4, -0.3),
    CP(1, 0.2, -0.4, 0.5, 0,   0),
})

-- *** THE ENDPOINT OVERSHOOT. *** The last control point's X is exactly 1, and a
-- client answers ONE ULP ABOVE it. Every convex evaluation returns exactly 1, so
-- this single value is what selects the correct coefficient grouping out of four
-- otherwise indistinguishable ones. If this reads 1, the grouping has regressed.
local endpoint = path:GetPositionOnCurve(1)
exact("POC(1).X overshoots", endpoint.X.Scale, "1.0000001192092896")
exact("POC(1).Y",            endpoint.Y.Scale, "0.20000012218952179")

-- Interior samples, all exact against Studio.
local mid = path:GetPositionOnCurve(0.5)
exact("POC(0.5).X", mid.X.Scale, "0.5")
exact("POC(0.5).Y", mid.Y.Scale, "0.17500002682209015")

local quarter = path:GetPositionOnCurve(0.25)
exact("POC(0.25).X", quarter.X.Scale, "0.26875001192092896")
exact("POC(0.25).Y", quarter.Y.Scale, "-0.024999989196658134")

-- The tangent shares the cubic's coefficients and the same grouping.
local tangent = path:GetTangentOnCurve(0)
exact("TOC(0).Y", tangent.Y, "-263.70001220703125")

-- Arc length: zero distance is the START, exactly. The bisection used to run its
-- full 24 steps even for a zero target and converge to ~5.6e-10 instead.
local atZero = path:GetPositionOnCurveArcLength(0)
exact("POCarc(0).X is exactly 0", atZero.X.Scale, "0")
exact("POCarc(0).Y is exactly 0", atZero.Y.Scale, "0")

-- A path WITH OFFSETS, and a TWO-SEGMENT path. Both were badly wrong until the
-- resolve-then-add and c2 groupings landed; each exercises a different part.
--   * offsets: the position and the tangent are resolved to pixels SEPARATELY
--     and added, not added in UDim2 space and resolved once.
--   * two segments: the second segment was uniformly one ULP out before that.
local offsets = Instance.new("Path2D")
offsets.Parent = frame
offsets:SetControlPoints({
    Path2DControlPoint.new(UDim2.new(0.1, 7, 0.2, -3), UDim2.new(0, 0, 0, 0), UDim2.new(0.25, 11, -0.125, 5)),
    Path2DControlPoint.new(UDim2.new(0.8, -13, 0.6, 9), UDim2.new(-0.3, 4, 0.4, -6), UDim2.new(0, 0, 0, 0)),
})
local o25 = offsets:GetPositionOnCurve(0.25)
exact("offsets POC(0.25).X", o25.X.Scale, "0.32513096928596497")
exact("offsets POC(0.25).Y", o25.Y.Scale, "0.26649558544158936")
local o75 = offsets:GetPositionOnCurve(0.75)
exact("offsets POC(0.75).X", o75.X.Scale, "0.5608336329460144")
exact("offsets POC(0.75).Y", o75.Y.Scale, "0.70675021409988403")

local twoSeg = Instance.new("Path2D")
twoSeg.Parent = frame
twoSeg:SetControlPoints({
    Path2DControlPoint.new(UDim2.new(0, 0, 0, 0), UDim2.new(0, 0, 0, 0), UDim2.new(0.3, 0, 0.4, 0)),
    Path2DControlPoint.new(UDim2.new(0.5, 0, 0.9, 0), UDim2.new(-0.2, 0, 0.1, 0), UDim2.new(0.2, 0, -0.1, 0)),
    Path2DControlPoint.new(UDim2.new(1, 0, 0.1, 0), UDim2.new(-0.35, 0, -0.2, 0), UDim2.new(0, 0, 0, 0)),
})
local t25 = twoSeg:GetPositionOnCurve(0.25)
exact("2-segment POC(0.25).X", t25.X.Scale, "0.28750002384185791")
exact("2-segment POC(0.25).Y", t25.Y.Scale, "0.63749992847442627")
-- The junction. u=0.5 must land on the middle control point, and the Y here is
-- NOT the control point's exact value -- it is what a client answers.
local junction = twoSeg:GetPositionOnCurve(0.5)
exact("2-segment junction .X", junction.X.Scale, "0.5")
exact("2-segment junction .Y", junction.Y.Scale, "0.89999991655349731")

-- ARC-LENGTH ENDPOINT BEHAVIOUR IS NOT PINNED HERE, DELIBERATELY.
-- Roblox returns the FIRST control point for POCarc(1) on the sample's
-- 5-segment path (RBX_18 sweep) and a point near the END on this 1-segment
-- shape (RBX_69: 0.99999445676803589, 0.2000071108341217). A parameter-space
-- frac(t) rule reproduces the first and breaks the second; a distance-space
-- modulo reproduces the second and breaks the first. Neither is right, so
-- nothing here asserts either -- an assertion would lock in whichever guess was
-- current. What IS asserted is POCarc(0), above, which both agree on.

-- Straight paths must stay EXACT -- this is the constraint every change to the
-- length machinery has to survive, and it caught two rejected attempts.
local straight = Instance.new("Path2D")
straight.Parent = frame
straight:SetControlPoints({
    CP(0, 0, 0, 0, 0, 0),
    CP(1, 0, 0, 0, 0, 0),
})
exact("straight path length", straight:GetLength(), "173")

-- NEAR-CUSP GEOMETRY. A cubic whose two tangents nearly cancel has a point where
-- |B'(t)| approaches zero -- the curve almost stops and reverses. The arc-length
-- walk divides by that speed when it converts a distance back to a parameter, so
-- these shapes are where a bisection or a Newton step would produce NaN, diverge,
-- or fail to terminate. They were not covered by anything here until a Studio
-- sweep turned them up: on this family a client's own arc-length query breaks
-- down badly (it leaves the curve entirely and answers points tens of thousands
-- of pixels away), so the shapes are reachable, not hypothetical.
--
-- rx = -0.0483184 is the EXACT cusp for this geometry, solved from dy/dt = 0 and
-- dx/dt = 0 at the same t; the others bracket it, and +0.7455455 is the second
-- cusp, near t = 0.963 instead of t = 0.037.
--
-- WHAT IS ASSERTED HERE IS ONLY WHAT CANNOT BE WRONG: every result is finite, and
-- the reported length lies between the chord and the control polygon, which is a
-- theorem about Bezier curves rather than a measurement. The arc-length ANSWERS
-- are deliberately not pinned, for the same reason as the endpoint note above --
-- a client's are wrong on these shapes and ours are not yet known to be right.
local function finite(label, v)
    if v ~= v or v == math.huge or v == -math.huge then
        failures = failures + 1
        print(string.format("FAIL %s: non-finite (%s)", label, tostring(v)))
    end
end

for _, rx in ipairs({ -0.0483184, -0.046875, -0.0625, -0.078125, 0.7455455 }) do
    local cusp = Instance.new("Path2D")
    cusp.Parent = frame
    cusp:SetControlPoints({
        Path2DControlPoint.new(UDim2.new(0.25, -3, 0.375, 0), UDim2.new(0, 0, 0, 0), UDim2.new(rx, 5, 0, 6)),
        Path2DControlPoint.new(UDim2.new(0.5, 1, 0.125, 7), UDim2.new(0, -7, 0, -6), UDim2.new(0, 0, 0, 0)),
    })

    local length = cusp:GetLength()
    finite(string.format("cusp rx=%g GetLength", rx), length)

    -- Bezier length bounds: at least the chord, at most the control polygon.
    local p0x, p0y = 0.25 * 173 - 3, 0.375 * 293
    local p1x, p1y = p0x + rx * 173 + 5, p0y + 6
    local p2x, p2y = 0.5 * 173 + 1 - 7, 0.125 * 293 + 7 - 6
    local p3x, p3y = 0.5 * 173 + 1, 0.125 * 293 + 7
    local function dist(ax, ay, bx, by)
        return math.sqrt((bx - ax) ^ 2 + (by - ay) ^ 2)
    end
    local chord = dist(p0x, p0y, p3x, p3y)
    local polygon = dist(p0x, p0y, p1x, p1y) + dist(p1x, p1y, p2x, p2y) + dist(p2x, p2y, p3x, p3y)
    if length < chord - 1e-6 or length > polygon + 1e-6 then
        failures = failures + 1
        print(string.format("FAIL cusp rx=%g length %.6f outside [%.6f, %.6f]", rx, length, chord, polygon))
    end

    for step = 0, 32 do
        local u = step / 32
        local at = cusp:GetPositionOnCurveArcLength(u)
        local tan = cusp:GetTangentOnCurveArcLength(u)
        finite(string.format("cusp rx=%g POCarc(%g).X", rx, u), at.X.Scale)
        finite(string.format("cusp rx=%g POCarc(%g).Y", rx, u), at.Y.Scale)
        finite(string.format("cusp rx=%g TOCarc(%g).X", rx, u), tan.X)
        finite(string.format("cusp rx=%g TOCarc(%g).Y", rx, u), tan.Y)
    end

    -- Zero distance is the start exactly, on cusp geometry as everywhere else.
    local origin = cusp:GetPositionOnCurveArcLength(0)
    exact(string.format("cusp rx=%g POCarc(0).X", rx), origin.X.Scale, "0.23265895247459412")
end

-- GETLENGTH AGAINST 20 BIT-EXACT STUDIO VALUES (RBX_90 sweep).
--
-- KNOWN GAP, PINNED DELIBERATELY: this host currently matches 8 of these exactly,
-- is ONE FLOAT32 ULP LOW on 11, and TWO ULP low on one (rx = -0.078125, the worst
-- shape measured). That is a real outstanding bug, not an accepted tolerance --
-- GetLength is a value the Luraph sample harvests and packs into a buffer, so one
-- ULP changes the bytes.
--
-- It stayed hidden for a while because it was checked with a numeric epsilon of
-- 1e-5, which is LARGER than one ULP at these magnitudes (7.6e-06 near 83). Never
-- compare float32 results with an epsilon; compare the bits.
--
-- What is asserted is the INVARIANT, not the current values: the answer is within
-- one ULP either way. That fails the moment anything drifts, and it keeps passing
-- when the gap closes, so it does not need rewriting to fix the bug it documents.
--
-- Ruled out as the cause, all reproducing this host exactly: float32 evaluation
-- inside the subdivision, float32 chords, float32 accumulation, per-segment
-- narrowing, and four accumulation orders. Also refuted: that the chord lengths
-- use the float32-throughout Vector2.Magnitude -- they do not, that model scores
-- WORSE (8/20 against 10/20), so the walk and the datatype are separate paths.
--
-- *** The deep flatness tolerance was refitted, TWICE, and the second time for a
-- reason worth recording: the corpus it had always been fitted on was twenty
-- variants of ONE curve. *** Every sweep shape above is the same cubic with one
-- control point moved, so they are one correlated family, and no multi-segment
-- path was in the fit at all. The two multi-segment shapes below are exact only
-- on a window that both 1.3e-6 and the count-optimal 1.2585e-6 sit outside.
-- 1.2320e-6 is the middle of that window. It gives up one sweep shape to get
-- both of them, which is the right trade because a single sweep row is the most
-- correlated evidence here and those two are the least.
local studioLengths = {
    {-0.25, 100.38520050048828}, {-0.21875, 97.101425170898438},
    {-0.1875, 93.974655151367188}, {-0.15625, 91.039962768554688},
    {-0.125, 88.348648071289062}, {-0.109375, 87.118148803710938},
    {-0.09375, 85.983963012695312}, {-0.078125, 84.969436645507812},
    {-0.0625, 84.11468505859375}, {-0.046875, 83.522109985351562},
    {-0.03125, 83.36224365234375}, {-0.015625, 83.432373046875},
    {0, 83.623443603515625}, {0.015625, 83.888351440429688},
    {0.03125, 84.206787109375}, {0.0625, 84.970481872558594},
    {0.09375, 85.87933349609375}, {0.125, 86.921234130859375},
    {0.1875, 89.391860961914062}, {0.25, 92.385086059570312},
}
local exactCount = 0
for _, entry in ipairs(studioLengths) do
    local rx, want = entry[1], entry[2]
    local sweep = Instance.new("Path2D")
    sweep.Parent = frame
    sweep:SetControlPoints({
        Path2DControlPoint.new(UDim2.new(0.25, -3, 0.375, 0), UDim2.new(0, 0, 0, 0), UDim2.new(rx, 5, 0, 6)),
        Path2DControlPoint.new(UDim2.new(0.5, 1, 0.125, 7), UDim2.new(0, -7, 0, -6), UDim2.new(0, 0, 0, 0)),
    })
    local got = sweep:GetLength()
    -- one float32 ULP at this magnitude: mantissa is 24 bits, values are near 2^6.
    local ulp = 2 ^ (math.floor(math.log(want, 2)) - 23)
    if got == want then
        exactCount = exactCount + 1
    elseif math.abs(got - want) > ulp * 1.5 then
        failures = failures + 1
        print(string.format("FAIL GetLength rx=%g more than one ULP out: got %.17g want %.17g (%+.2f ULP)",
            rx, got, want, (got - want) / ulp))
    end
end
if exactCount < 13 then
    failures = failures + 1
    print(string.format("FAIL GetLength bit-exact count regressed: %d of 20, was 13", exactCount))
end

-- THE SAME SWEEP AT NON-DYADIC rx, MEASURED ON A CLIENT (RBX_142). The corpus
-- above is all dyadic (-0.0625, -0.046875, ...), where the span multiply is exact;
-- these twelve are clustered on the cusp at -0.0483184 and carry fractions, so they
-- exercise the flatness walk where the dyadic ones cannot. Eleven are bit-exact.
--
-- ALL TWELVE ARE NOW BIT-EXACT (2026-08-29). rx=-0.06 used to be the one miss --
-- 83.997451782226562 against a client's 83.997444152832031, one float32 ULP high --
-- and it was recorded as unreachable after an offline sweep of flatness tolerances
-- and accumulation orders found no variant reaching 12/12.
--
-- That conclusion was wrong, and instructively so: the sweep varied the tolerance
-- and the summation order but never the COEFFICIENT GROUPING, because the grouping
-- was believed settled. Reading the Studio binary's coefficient builder (RVA
-- 0x51252d1) showed c1 = 3*(p1-p0) and c3 = (3*(p1-p2) + p3) - p0, neither of which
-- this host was using. With those, the last ULP goes away on its own -- no flatness
-- change, which is exactly the risky edit the old note was right to refuse.
-- Pinned at 12 now: anything that loses one is a regression, not a known limit.
local nonDyadicExact = 0
for _, entry in ipairs({
    {-0.0625, 84.11468505859375},     {-0.06, 83.997444152832031},
    {-0.057, 83.865737915039062},     {-0.054, 83.745223999023438},
    {-0.0515, 83.654869079589844},    {-0.05, 83.605941772460938},
    {-0.0492, 83.581787109375},       {-0.0487, 83.5675048828125},
    {-0.0483184, 83.539451599121094}, {-0.048, 82.801063537597656},
    {-0.0475, 83.536575317382812},    {-0.0468, 83.520439147949219},
}) do
    local rx, want = entry[1], entry[2]
    local p = Instance.new("Path2D")
    p.Parent = frame
    p:SetControlPoints({
        Path2DControlPoint.new(UDim2.new(0.25, -3, 0.375, 0), UDim2.new(0, 0, 0, 0), UDim2.new(rx, 5, 0, 6)),
        Path2DControlPoint.new(UDim2.new(0.5, 1, 0.125, 7), UDim2.new(0, -7, 0, -6), UDim2.new(0, 0, 0, 0)),
    })
    local got = p:GetLength()
    local ulp = 2 ^ (math.floor(math.log(want, 2)) - 23)
    if got == want then
        nonDyadicExact = nonDyadicExact + 1
    elseif math.abs(got - want) > ulp * 1.5 then
        failures = failures + 1
        print(string.format("FAIL non-dyadic GetLength rx=%g more than one ULP out: got %.17g want %.17g",
            rx, got, want))
    end
end
if nonDyadicExact < 12 then
    failures = failures + 1
    print(string.format("FAIL non-dyadic GetLength bit-exact count regressed: %d of 12, want 12",
        nonDyadicExact))
end

-- *** THE LURAPH SAMPLE'S REAL PATH. *** 104x267 with THREE control points, two
-- segments. Every earlier capture in this project used a 173x293 six-point shape
-- because the sample DECRYPTES its curve from the payload, and the parameters it
-- derives changed as this host became more correct.
--
-- So the shape below is not a variant of the one under it -- it is the one whose
-- GetLength the loader actually hashes. It was 1 ULP HIGH until the tolerance was
-- refit a second time, and it is the third independent multi-segment shape, which
-- narrowed the admissible window by a factor of ten.
do
    local realFrame = Instance.new("Frame")
    realFrame.Size = UDim2.new(0, 104, 0, 267)
    realFrame.Parent = gui
    local real = Instance.new("Path2D")
    real.Parent = realFrame
    real:SetControlPoints({
        Path2DControlPoint.new(UDim2.new(0.5, 1, 0, -1), UDim2.new(0, 6, 0, 4),
            UDim2.new(0, 4, 0, -7)),
        Path2DControlPoint.new(UDim2.new(0.25, -2, 0.25, -7), UDim2.new(0, 0, 0, 0),
            UDim2.new(0, 3, 0, 4)),
        Path2DControlPoint.new(UDim2.new(0, -2, 0.125, -4), UDim2.new(0.0625, 0, 0, 2),
            UDim2.new(-0.125, -2, 0, 6)),
    })
    exact("sample REAL path GetLength, 2 segments", real:GetLength(),
        "109.99821472167969")
end

-- *** MULTI-SEGMENT LENGTHS. The whole fitted corpus above is single-segment, and
-- that is what hid the deep tolerance being wrong. *** These two are the sample's
-- own path -- the one whose GetLength is packed into a buffer the loader hashes --
-- open and closed. They are independent of each other and of the sweep family.
--
-- The ROOT tolerance does not move either of them: swept 3e-05 to 1e-04, both stay
-- put. So a failure here is the DEEP constant or the accumulation, never the root.
do
    local wide = Instance.new("Frame")
    wide.Size = UDim2.new(0, 173, 0, 293)
    wide.Parent = gui
    local U = {
        {0.25, 0, 0, 7},  {0, 0, 0, 0},  {0, 3, 0, 5},
        {0, -9, 0, 4},    {-0.0625, -8, -0.0625, -2},  {0, 0, 0, 0},
        {0, -3, 0.1875, -9}, {0, -1, -0.125, 3}, {0, 2, -0.125, 0},
        {0.25, -3, 0.375, 0}, {0, 0, 0, 0}, {-0.0625, 5, 0, 6},
        {0.5, 1, 0.125, 7}, {0, -7, 0, -6}, {0, -4, 0, -8},
        {0.5, -5, 0, 2},  {-0.125, -3, -0.0625, -7},  {0, 1, -0.0625, 3},
    }
    local pts = {}
    for i = 1, 6 do
        local a, b, c = U[(i - 1) * 3 + 1], U[(i - 1) * 3 + 2], U[(i - 1) * 3 + 3]
        pts[i] = Path2DControlPoint.new(
            UDim2.new(a[1], a[2], a[3], a[4]),
            UDim2.new(b[1], b[2], b[3], b[4]),
            UDim2.new(c[1], c[2], c[3], c[4]))
    end
    local multi = Instance.new("Path2D")
    multi.Parent = wide
    multi:SetControlPoints(pts)
    -- Bit-exact with a real client (repro/RBX_roblox_108_recapture2.txt) once the
    -- per-segment lengths are summed in FLOAT32, rounding after each add, the way
    -- Roblox does -- see robloxTotal in ensureLength(). Summing in double and
    -- rounding once lands one ULP low (349.68850708007812), a long-standing
    -- "cannot reproduce that number" gap (repro/RBX_25_arclen_truth.lua) that
    -- float32 accumulation closes WITHOUT moving the 1- and 2-segment lengths:
    -- RBX_126 stays 109.99821472167969 and the closed form below stays exact.
    exact("sample path GetLength, 5 segments", multi:GetLength(), "349.68853759765625")

    -- THE t = 1 WRAP, PINNED AGAINST A CLIENT (RBX_18/RBX_23). This path's
    -- float32-accumulated GetLength (349.68853759765625) is a hair ABOVE the exact
    -- sum of its five pieces (349.68851852416992), so a client's piece-by-piece
    -- float32 walk consumes every piece and still has 1.9e-05 left over -- it has
    -- run off the end -- and it answers the FIRST CONTROL POINT exactly. This host
    -- used to stop a hair short of the end instead (0.47106978, 0.00680866), which
    -- was the last unexplained value on this path; with the wrap it matches a
    -- client on all 41 points of the RBX_18 sweep. Not reachable on a
    -- single-segment path, so the cusp/straight/scale t = 1 pins below still hold.
    do
        local a = multi:GetPositionOnCurveArcLength(1)
        exact("sample path POCarc(1) wraps to CP1 .X", a.X.Scale, "0.25")
        exact("sample path POCarc(1) wraps to CP1 .Y", a.Y.Scale, "0.023890785872936249")
    end

    multi.Closed = true
    exact("sample path GetLength, closed, 6 segments", multi:GetLength(), "394.49200439453125")
    -- Closed, the last piece returns to CP1, so the end IS the start and a client
    -- answers {0.25, 0.023890785872936249} at t = 1 (RBX_18 line 132). This host
    -- landed 0.001 px short of it until the wrap above; it is now bit-exact.
    do
        local a = multi:GetPositionOnCurveArcLength(1)
        exact("sample path closed POCarc(1) .X", a.X.Scale, "0.25")
        exact("sample path closed POCarc(1) .Y", a.Y.Scale, "0.023890785872936249")
    end
end
-- THE 512x512 FLATNESS PROBES (RBX_79). These are the shapes the subdivision
-- criterion was originally pinned on, and the S-curves are the load-bearing ones:
-- an exact S has its midpoint ON its chord, so the excess |am| + |mb| - |ab| is
-- exactly zero, the very first flatness test passes whatever the tolerance, and
-- BOTH hosts answer the bare chord. Making the criterion "more correct" would
-- subdivide these and diverge from a client on every S-curve. That is why 512 is
-- asserted here rather than treated as an approximation to improve on.
local probeFrame = Instance.new("Frame")
probeFrame.Size = UDim2.new(0, 512, 0, 512)
probeFrame.Parent = gui

local function probe(rxs, rys, lxs, lys)
    local p = Instance.new("Path2D")
    p.Parent = probeFrame
    p:SetControlPoints({
        Path2DControlPoint.new(UDim2.new(0, 0, 0, 0), UDim2.new(0, 0, 0, 0), UDim2.new(rxs, 0, rys, 0)),
        Path2DControlPoint.new(UDim2.new(1, 0, 0, 0), UDim2.new(lxs, 0, lys, 0), UDim2.new(0, 0, 0, 0)),
    })
    return p
end

exact("S_MILD is the bare chord",   probe(0.25, 0.25, -0.25, -0.25):GetLength(), "512")
exact("S_STRONG is the bare chord", probe(0.5, 0.5, -0.5, -0.5):GetLength(), "512")
-- *** CONVEX_S IS THE ONE ROW THE TOLERANCE REFIT COST. *** It is exact at the
-- old 1.3e-6 and one ULP high at 1.2585e-6, and it is the ONLY row that moved in
-- that direction -- CONVEX below is one ULP high at every tolerance in the range,
-- so it is insensitive and not part of the trade. Recorded as a trade rather than
-- quietly dropped, because a later refit that recovers it without losing the six
-- sweep rows would be strictly better than either constant.
do
    local got = probe(0.125, 0.5, -0.25, 0.25):GetLength()
    local want = 625.150634765625
    local ulp = 2 ^ (math.floor(math.log(want, 2)) - 23)
    if math.abs(got - want) > ulp * 1.5 then
        failures = failures + 1
        print(string.format("FAIL CONVEX_S length drifted: got %.17g want %.17g (%+.2f ULP)",
            got, want, (got - want) / ulp))
    end
end
-- CONVEX is ONE ULP HIGH against Studio's 674.3502197265625 -- part of the same
-- outstanding gap as the sweep lengths above, recorded so it is not mistaken for
-- a pass. Asserted as the invariant, not the wrong value.
do
    local got = probe(0.25, 0.5, -0.25, 0.5):GetLength()
    local want = 674.3502197265625
    local ulp = 2 ^ (math.floor(math.log(want, 2)) - 23)
    if math.abs(got - want) > ulp * 1.5 then
        failures = failures + 1
        print(string.format("FAIL CONVEX length drifted: got %.17g want %.17g (%.2f ULP)",
            got, want, (got - want) / ulp))
    end
end

-- CRITERION-FORM PROBE. A curve whose midpoint is COLLINEAR with the chord but
-- lies BEYOND the far endpoint separates the two candidate flatness rules, which
-- agree on every ordinary curve:
--     excess |am| + |mb| - |ab|          = 256 px  -> subdivides -> ~847.85
--     perpendicular distance from m to ab = 0 px   -> passes     -> exactly 512
-- This host uses the excess rule. Studio has NOT been measured on this geometry
-- yet, so the answer is deliberately not pinned -- only the Bezier length bounds,
-- which hold whichever rule is right. If a client turns out to answer 512, the
-- criterion here is wrong in a way that never shows on ordinary curves.
do
    local overshoot = probe(1.5, 0.25, 0.5, -0.25)
    local got = overshoot:GetLength()
    if got ~= got or got == math.huge then
        failures = failures + 1
        print("FAIL overshoot GetLength non-finite")
    elseif got < 512 - 1e-6 or got > 1320.9 then
        failures = failures + 1
        print(string.format("FAIL overshoot length %.17g outside [chord 512, polygon 1320.9]", got))
    end
end

-- GETBOUNDINGRECT AGAINST STUDIO (RBX_69), FOUR SHAPES, SIXTEEN COMPONENTS.
--
-- This method had never been compared bit-exactly against a client before: the
-- only coverage was the empty-path sentinel and the Thickness expansion, both of
-- which this host reproduces exactly. Measured properly, EIGHT of the sixteen
-- components are exact and eight are out by one to five ULP, in BOTH directions.
--
-- The turning points themselves are not the problem -- they are solved from the
-- derivative rather than sampled, which is already right and is what stops the box
-- coming out too small. The gap is in how the extremum is evaluated once the
-- parameter is known. Evaluating in double and narrowing once instead of using the
-- per-step float32 Horner fixes S1's Max.Y exactly but breaks other components, so
-- it is not the answer either and is not applied.
--
-- Asserted as an invariant, like the GetLength block above: no component may drift
-- beyond five ULP, and the count that is bit-exact may not fall below eight. Both
-- keep passing if the gap is closed.
local function rectCheck(label, rectValue, wantMinX, wantMinY, wantMaxX, wantMaxY)
    local got = { rectValue.Min.X, rectValue.Min.Y, rectValue.Max.X, rectValue.Max.Y }
    local want = { wantMinX, wantMinY, wantMaxX, wantMaxY }
    local names = { "Min.X", "Min.Y", "Max.X", "Max.Y" }
    local exactHere = 0
    for i = 1, 4 do
        local g, w = got[i], want[i]
        if g == w then
            exactHere = exactHere + 1
        else
            local ulp = 2 ^ (math.floor(math.log(math.abs(w), 2)) - 23)
            if math.abs(g - w) > ulp * 5.5 then
                failures = failures + 1
                print(string.format("FAIL %s %s drifted: got %.17g want %.17g (%.2f ULP)",
                    label, names[i], g, w, (g - w) / ulp))
            end
        end
    end
    return exactHere
end

local sample5 = Instance.new("Path2D")
sample5.Parent = frame
sample5:SetControlPoints({
    Path2DControlPoint.new(UDim2.new(0.25, 0, 0, 7), UDim2.new(0, 0, 0, 0), UDim2.new(0, 3, 0, 5)),
    Path2DControlPoint.new(UDim2.new(0, -9, 0, 4), UDim2.new(-0.0625, -8, -0.0625, -2), UDim2.new(0, 0, 0, 0)),
    Path2DControlPoint.new(UDim2.new(0, -3, 0.1875, -9), UDim2.new(0, -1, -0.125, 3), UDim2.new(0, 2, -0.125, 0)),
    Path2DControlPoint.new(UDim2.new(0.25, -3, 0.375, 0), UDim2.new(0, 0, 0, 0), UDim2.new(-0.0625, 5, 0, 6)),
    Path2DControlPoint.new(UDim2.new(0.5, 1, 0.125, 7), UDim2.new(0, -7, 0, -6), UDim2.new(0, -4, 0, -8)),
    Path2DControlPoint.new(UDim2.new(0.5, -5, 0, 2), UDim2.new(-0.125, -3, -0.0625, -7), UDim2.new(0, 1, -0.0625, 3)),
})

local rectExact = 0
rectExact = rectExact + rectCheck("S1", path:GetBoundingRect(),
    -1, -17.79228401184082, 174.00003051757812, 101.35707855224609)
rectExact = rectExact + rectCheck("offsets", offsets:GetBoundingRect(),
    23.30000114440918, 52.022968292236328, 126.39997863769531, 212.66270446777344)
rectExact = rectExact + rectCheck("2seg", twoSeg:GetBoundingRect(),
    -1, -1, 173.99996948242188, 267.94265747070312)
rectExact = rectExact + rectCheck("sample5", sample5:GetBoundingRect(),
    -13.064878463745117, -5.2731289863586426, 88.5, 111.20352172851562)
if rectExact < 8 then
    failures = failures + 1
    print(string.format("FAIL GetBoundingRect bit-exact count regressed: %d of 16, was 8", rectExact))
end

-- The sample path's own GetLength, from the same capture -- now bit-exact via
-- the float32 length accumulation (was one ULP low; see the 5-segment check above).
exact("sample path GetLength (sample5)", sample5:GetLength(), "349.68853759765625")

-- THE ARC-LENGTH WALK IS AN ARC-LENGTH WALK -- WHERE A CLIENT'S IS.
--
-- On a WELL-CONDITIONED shape, successive samples of GetPositionOnCurveArcLength
-- at equal steps are near-equally spaced along the curve, and a walk that
-- silently degenerated to uniform PARAMETER stepping (cv about 0.45) would still
-- return finite on-curve points and pass every other check here -- so the
-- coefficient of variation of successive chord lengths is the guard against that.
-- Measured against real clients (RBX142 capture):
--     a real client, gentle curve            0.008
--     a real client, rx=-0.0625              0.130
--     a uniform-parameter walk               about 0.45
-- so 0.15 separates a correct walk from a degenerate one on these shapes.
--
-- BUT NEAR A CUSP THE WALK IS NOT ARC-LENGTH, AND REPRODUCING THAT IS THE POINT.
-- A client's fixed 32-step RK4 loses accuracy where |C'| collapses and OVERSHOOTS
-- the end of the curve; its own chord cv there runs to 3.85 (rx=-0.0483184,
-- RBX142), so cv<0.15 is simply the wrong assertion at a cusp -- a bit-exact host
-- fails it too. The cusp is guarded instead by pinning POCa(1) to the client's
-- measured overshoot just below, which this host now reproduces bit-for-bit
-- (marchArcRK4 + the arc-length overshoot in locate(), src/RobloxEnvironment.cpp).
for _, rx in ipairs({ -0.0625, -0.078125, 0.7455455, -0.25, 0.25 }) do
    local walk = Instance.new("Path2D")
    walk.Parent = frame
    walk:SetControlPoints({
        Path2DControlPoint.new(UDim2.new(0.25, -3, 0.375, 0), UDim2.new(0, 0, 0, 0), UDim2.new(rx, 5, 0, 6)),
        Path2DControlPoint.new(UDim2.new(0.5, 1, 0.125, 7), UDim2.new(0, -7, 0, -6), UDim2.new(0, 0, 0, 0)),
    })
    local steps = 32
    local prevX, prevY, chords, total = nil, nil, {}, 0
    for i = 0, steps do
        local at = walk:GetPositionOnCurveArcLength(i / steps)
        local x, y = at.X.Scale * 173, at.Y.Scale * 293
        if prevX then
            local d = math.sqrt((x - prevX) ^ 2 + (y - prevY) ^ 2)
            chords[#chords + 1] = d
            total = total + d
        end
        prevX, prevY = x, y
    end
    local mean = total / #chords
    local variance = 0
    for _, d in ipairs(chords) do variance = variance + (d - mean) ^ 2 end
    local cv = math.sqrt(variance / #chords) / mean
    if cv > 0.15 then
        failures = failures + 1
        print(string.format("FAIL arc spacing rx=%g is not arc-length: cv %.5f exceeds 0.15", rx, cv))
    end
end

-- THE CUSP OVERSHOOT, PINNED BIT-EXACT TO A REAL CLIENT (RBX142). Near a cusp a
-- client's arc-length walk runs PAST the curve's endpoint
-- POC1 = (0.50578033924102783, 0.14889077842235565) and evaluates the cubic
-- there: the mild cusp rx=-0.0625 lands 6.28 px beyond it, the exact cusp
-- rx=-0.0483184 a hair short of it. A host that clamped the arc-length parameter
-- to t <= 1 -- as this one did before locate() was taught to pass the overshoot
-- through -- answers POC1 for both and fails here. This is the discriminating
-- guard for that regression.
for _, case in ipairs({
    { rx = -0.0625,    x = "0.50956851243972778", y = "0.17019999027252197" },
    { rx = -0.0483184, x = "0.50537145137786865", y = "0.14869676530361176" },
}) do
    local walk = Instance.new("Path2D")
    walk.Parent = frame
    walk:SetControlPoints({
        Path2DControlPoint.new(UDim2.new(0.25, -3, 0.375, 0), UDim2.new(0, 0, 0, 0), UDim2.new(case.rx, 5, 0, 6)),
        Path2DControlPoint.new(UDim2.new(0.5, 1, 0.125, 7), UDim2.new(0, -7, 0, -6), UDim2.new(0, 0, 0, 0)),
    })
    local a = walk:GetPositionOnCurveArcLength(1)
    exact(string.format("cusp overshoot rx=%g POCa(1).X", case.rx), a.X.Scale, case.x)
    exact(string.format("cusp overshoot rx=%g POCa(1).Y", case.rx), a.Y.Scale, case.y)
end

-- THE t = 1 CASES THAT MUST *NOT* WRAP (RBX_18). The wrap above fires only when a
-- client's piece-by-piece float32 walk runs off the END of a path, which cannot
-- happen on a single segment (the first `rem > pieceLength` test fails) and does
-- not happen on an n-piece straight (160+160 and 80+80+80+80 subtract exactly).
-- These three are the discriminating guard: make the wrap any greedier and they
-- turn into the start instead, which a client does not do.
do
    local zero = UDim2.new(0, 0, 0, 0)
    local function mk(w, h, cps)
        local f = Instance.new("Frame"); f.Size = UDim2.new(0, w, 0, h); f.Parent = gui
        local p = Instance.new("Path2D"); p.Parent = f; p:SetControlPoints(cps); return p
    end
    -- a straight LANDS on its endpoint
    local straightT1 = mk(320, 240, {
        Path2DControlPoint.new(UDim2.new(0, 0, 0, 0), zero, zero),
        Path2DControlPoint.new(UDim2.new(1, 0, 0, 0), zero, zero),
    }):GetPositionOnCurveArcLength(1)
    exact("straight t=1 lands .X", straightT1.X.Scale, "1")
    exact("straight t=1 lands .Y", straightT1.Y.Scale, "0")
    -- a 4-piece straight lands too: the subtraction is exact
    local pieces = {}
    for i = 1, 5 do
        pieces[i] = Path2DControlPoint.new(UDim2.new((i - 1) / 4, 0, 0, 0), zero, zero)
    end
    local segT1 = mk(320, 240, pieces):GetPositionOnCurveArcLength(1)
    exact("n=5 straight t=1 lands .X", segT1.X.Scale, "1")
    -- the scale shape STOPS SHORT: its reported length is inside its true arc
    local scaleT1 = mk(32, 24, {
        Path2DControlPoint.new(UDim2.new(0, 0, 0, 0), zero, UDim2.new(0.5, 0, 0, 0)),
        Path2DControlPoint.new(UDim2.new(1, 0, 1, 0), UDim2.new(-0.5, 0, 0, 0), zero),
    }):GetPositionOnCurveArcLength(1)
    exact("scale 32x24 t=1 stops short .X", scaleT1.X.Scale, "0.93793445825576782")
    exact("scale 32x24 t=1 stops short .Y", scaleT1.Y.Scale, "0.99456530809402466")
end

-- THE ROOT FLATNESS THRESHOLD, PINNED AGAINST STUDIO.
--
-- A near-S curve has its midpoint on its chord, so its root excess is near zero
-- and the whole curve passes the flatness test at once -- both hosts then answer
-- the bare chord. Walk that excess upward and there is a point where a client
-- starts subdividing instead. That point is a client's ROOT threshold, and it was
-- measured directly: still 512 at root excess 4.577756e-05, subdivided at
-- 4.582398e-05.
--
-- Every row below sits inside that band, where a client answers exactly 512. This
-- host used to answer up to 541.39 on them -- 29 px, 5.7% -- because it applied
-- its much tighter deep threshold at the root as well. These five rows are what
-- that fix is worth, and they fail loudly if the root threshold drifts back down.
--
-- Row 0 and row 8 are BELOW the old threshold too, so they passed before the fix
-- and are here as controls: if all five ever read 512 for the wrong reason -- a
-- subdivision that stopped working at all -- the sweep and cusp blocks above would
-- catch it, and these would not.
local ladderRows = {
    { 0, 0.250026352316799 },  { 8, 0.250083333335637 },  { 9, 0.250096231831856 },
    { 16, 0.250263523140050 }, { 19, 0.250405806276104 },
}
local ladderFrame = Instance.new("Frame")
ladderFrame.Size = UDim2.new(0, 512, 0, 512)
ladderFrame.Parent = gui
for _, row in ipairs(ladderRows) do
    local near = Instance.new("Path2D")
    near.Parent = ladderFrame
    near:SetControlPoints({
        Path2DControlPoint.new(UDim2.new(0, 0, 0, 0), UDim2.new(0, 0, 0, 0), UDim2.new(0.25, 0, row[2], 0)),
        Path2DControlPoint.new(UDim2.new(1, 0, 0, 0), UDim2.new(-0.25, 0, -0.25, 0), UDim2.new(0, 0, 0, 0)),
    })
    exact(string.format("near-S ladder row %d is the bare chord", row[1]), near:GetLength(), "512")
end

-- ARC LENGTH ON A CHORD-ONLY SHAPE, AGAINST STUDIO (RBX_79 S_MILD).
--
-- An exact S-curve never subdivides, so GetLength reports the bare chord (512)
-- while the real arc is about 541. The arc-length walk then travels a distance
-- taken from the REPORTED length along the REAL curve, so it runs out early and
-- POCarc(1) lands at x = 0.955 rather than the endpoint -- a client agrees and
-- its own capture records "POCarc(1) REACHES END? false".
--
-- That whole class was untested. It matters more since the root-threshold fix,
-- because near-S curves now behave this way too rather than subdividing.
--
-- Interior samples agree with a client to one or two ULP. The u=1 row is
-- deliberately excluded: its Y is 44 ULP out (1.6e-07 in scale, 8e-05 px), and
-- endpoint behaviour is unsettled for the reasons in the note above.
local sMild = Instance.new("Path2D")
sMild.Parent = ladderFrame
sMild:SetControlPoints({
    Path2DControlPoint.new(UDim2.new(0, 0, 0, 0), UDim2.new(0, 0, 0, 0), UDim2.new(0.25, 0, 0.25, 0)),
    Path2DControlPoint.new(UDim2.new(1, 0, 0, 0), UDim2.new(-0.25, 0, -0.25, 0), UDim2.new(0, 0, 0, 0)),
})
local studioArc = {
    { 0.125, 0.10677867382764816,  0.062156856060028076 },
    { 0.25,  0.23084183037281036,  0.069904841482639313 },
    { 0.5,   0.47280335426330566,  0.0090467110276222229 },
    { 0.75,  0.71249163150787354, -0.061389118432998657 },
}
for _, row in ipairs(studioArc) do
    local at = sMild:GetPositionOnCurveArcLength(row[1])
    for axis, got in ipairs({ at.X.Scale, at.Y.Scale }) do
        local want = row[axis + 1]
        local ulp = 2 ^ (math.floor(math.log(math.abs(want), 2)) - 23)
        if math.abs(got - want) > ulp * 4.5 then
            failures = failures + 1
            print(string.format("FAIL S_MILD POCarc(%g) axis %d: got %.17g want %.17g (%.1f ULP)",
                row[1], axis, got, want, (got - want) / ulp))
        end
    end
end

if failures == 0 then
    print("path2d-curve-ok")
else
    error(string.format("path2d curve: %d check(s) failed", failures))
end
