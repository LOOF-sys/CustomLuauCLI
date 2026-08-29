--!nolint
-- ARC-LENGTH ON A FIVE-PIECE PATH, PINNED BIT-EXACT AGAINST A REAL CLIENT.
--
-- Curve 118: the six-control-point path an obfuscated sample actually builds, in
-- a 173x293 frame. Every value below is a real Play-mode client answer
-- (luraph-deob/repro/RBX_roblox_118_samplequeries.txt).
--
-- WHY A FIVE-PIECE PATH SPECIFICALLY. The arc-length walk resolves a query to a
-- (piece, t-within-piece) pair, and that pair used to be packed into one global
-- parameter as (index + local)/n and recovered with f32(f32(t) * n). That round
-- trip is LOSSLESS ONLY WHEN n IS A POWER OF TWO. Every other Path2D fixture
-- here uses 1, 2 or 6 pieces, so all of them were bit-exact while a five-piece
-- path was quietly wrong -- POCarc by ~3e-7 and TOCarc by up to 6.8e-4, enough to
-- flip a float32 and with it the RC4 key an obfuscated sample derives from these
-- answers. n = 5 is the whole point of this fixture: it is the smallest shape
-- that can see the defect.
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

local function CP(a, b, c, d, e, f, g, h, i, j, k, l)
    return Path2DControlPoint.new(UDim2.new(a, b, c, d), UDim2.new(e, f, g, h), UDim2.new(i, j, k, l))
end
local path = Instance.new("Path2D")
path.Parent = frame
path:SetControlPoints({
    CP(0.25, 0, 0, 7,       0, 0, 0, 0,                 0, 3, 0, 5),
    CP(0, -9, 0, 4,        -0.0625, -8, -0.0625, -2,    0, 0, 0, 0),
    CP(0, -3, 0.1875, -9,   0, -1, -0.125, 3,           0, 2, -0.125, 0),
    CP(0.25, -3, 0.375, 0,  0, 0, 0, 0,                -0.0625, 5, 0, 6),
    CP(0.5, 1, 0.125, 7,    0, -7, 0, -6,               0, -4, 0, -8),
    CP(0.5, -5, 0, 2,      -0.125, -3, -0.0625, -7,     0, 1, -0.0625, 3),
})

exact("118 GetLength", path:GetLength(), "349.68853759765625")

-- The two arc-length families. These are the ones the packing broke; the plain
-- POC/TOC answers on this path were already exact and are covered elsewhere.
local pa = path:GetPositionOnCurveArcLength(0.20000000298022999)
exact("118 POCarc(0.2).X", pa.X.Scale, "-0.039918683469295502")
exact("118 POCarc(0.2).Y", pa.Y.Scale, "0.0313393734395504")
local pb = path:GetPositionOnCurveArcLength(0.25)
exact("118 POCarc(0.25).X", pb.X.Scale, "-0.023718925192952156")
exact("118 POCarc(0.25).Y", pb.Y.Scale, "0.090160548686981201")

-- TOCarc was the last family to close: the derivative was already the right
-- formula at the right parameter, and only the repacked parameter was wrong.
local ta = path:GetTangentOnCurveArcLength(0.5)
exact("118 TOCarc(0.5).X", ta.X, "71.333564758300781")
exact("118 TOCarc(0.5).Y", ta.Y, "162.09580993652344")
local tb = path:GetTangentOnCurveArcLength(0.33333334326744002)
exact("118 TOCarc(1/3).X", tb.X, "19.556612014770508")
exact("118 TOCarc(1/3).Y", tb.Y, "-18.876171112060547")

if failures == 0 then
    print("path2d-multiseg-arc-ok")
else
    error(string.format("path2d multiseg arc: %d check(s) failed", failures))
end
