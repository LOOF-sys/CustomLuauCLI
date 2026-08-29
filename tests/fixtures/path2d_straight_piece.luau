--!nonstrict
-- A STRAIGHT PIECE IS NOT MARCHED. Regression guard for a structural difference
-- read out of the Studio binary (dispatcher RVA 0x5129f50, which
-- GetPositionOnCurveArcLength calls with the piece and the remaining arc).
--
-- When a piece is degenerate -- both handles zero, so the stored c1 is the
-- ENDPOINT rather than a coefficient -- a client takes the chord length and
-- returns arc/chord with a SINGLE divss. It only calls the RK4 march (0x5129070)
-- when the piece actually curves. This host used to march straight pieces too.
--
-- *** WHY THIS NEEDS ITS OWN FIXTURE. *** At constant speed the 32-step march
-- converges to the same value MATHEMATICALLY, so the difference is invisible to
-- any tolerance-based check and to every other Path2D fixture -- none of which
-- contains a straight piece (checked). It shows up only as 4-5 float32 ULP, and
-- only when the arc target lands INSIDE the straight piece. It cost three
-- samples their decryption key.
--
-- Values are a real client's (studio-harness/V15GT1.txt, curve v15_inf2). Its
-- piece 2 runs between two control points whose facing handles are both zero,
-- and GetPositionOnCurveArcLength(2/3) lands in exactly that piece.
local failures = 0
local function exact(label, got, want)
    if got ~= want then
        failures = failures + 1
        print(string.format("FAIL %s: got %.17g want %.17g", label, got, want))
    end
end

local gui = Instance.new("ScreenGui")
gui.Parent = game:GetService("Players").LocalPlayer:WaitForChild("PlayerGui")
local fr = Instance.new("Frame")
fr.Position = UDim2.new(0, 0, 0, 0)
fr.Size = UDim2.new(0, 120, 0, 121)
fr.Parent = gui
local path = Instance.new("Path2D"); path.Parent = fr
path:SetControlPoints({
    Path2DControlPoint.new(UDim2.new(0.125,-1,0,7), UDim2.new(0,0,0,3), UDim2.new(0.0625,7,0,1)),
    -- both handles zero: the piece to the next point is the straight one
    Path2DControlPoint.new(UDim2.new(0.3125,-4,0,-10), UDim2.new(0,0,0,0), UDim2.new(0,0,0,0)),
    Path2DControlPoint.new(UDim2.new(0,6,0.25,-8), UDim2.new(0,0,0,0), UDim2.new(0,-8,-0.125,0)),
    Path2DControlPoint.new(UDim2.new(0,5,0,7), UDim2.new(0,0,0,0), UDim2.new(0,-7,0.125,-8)),
    Path2DControlPoint.new(UDim2.new(0,3,0.125,-10), UDim2.new(-0.0625,6,0,-4), UDim2.new(0,6,0,-3)),
})

exact("AbsoluteSize.X", fr.AbsoluteSize.X, 120)
exact("GetLength", path:GetLength(), 99.8594970703125)

-- THE ONE THAT CATCHES IT: this arc target lands inside the straight piece.
-- Marching it instead of dividing puts both components 3-5 ULP out.
local a = path:GetPositionOnCurveArcLength(0.66666668653488)
exact("POCa(2/3).X", a.X.Scale, 0.072881415486335754)
exact("POCa(2/3).Y", a.Y.Scale, 0.15727239847183228)

-- A target in a CURVED piece on the same path, so a change that swapped the two
-- branches the wrong way round cannot pass by accident.
local b = path:GetPositionOnCurveArcLength(0.25)
exact("POCa(0.25).X", b.X.Scale, 0.27040237188339233)
exact("POCa(0.25).Y", b.Y.Scale, -0.055435676127672195)

-- Tangents at arc length, including two that fall in the straight piece and so
-- must report its constant direction.
local c = path:GetTangentOnCurveArcLength(0.45454546809196)
exact("TOCa(5/11).X", c.X, -27.5)
exact("TOCa(5/11).Y", c.Y, 32.25)
local d = path:GetTangentOnCurveArcLength(0.75)
exact("TOCa(0.75).X", d.X, -12.11875057220459)
exact("TOCa(0.75).Y", d.Y, -26.368751525878906)

-- Plain queries on the same curve, so a regression in the shared evaluator is
-- distinguishable from one in the arc-length path.
local e = path:GetPositionOnCurve(0.375)
exact("POC(0.375).X", e.X.Scale, 0.16458334028720856)
exact("POC(0.375).Y", e.Y.Scale, 0.050619833171367645)
local f = path:GetTangentOnCurve(0.5)
exact("TOC(0.5).X", f.X, -16)
exact("TOC(0.5).Y", f.Y, -30.25)

if failures == 0 then
    print("path2d-straight-piece-ok")
else
    print(string.format("path2d-straight-piece FAILURES %d", failures))
end
