--!nolint
-- The Luraph sample's OWN Path2D, reconstructed from its envdump, pinned value
-- by value.
--
-- WHY THIS FILE MATTERS MORE THAN AN ORDINARY CURVE TEST. The sample packs
-- thirty-three float32s through string.pack into the key of an RC4 instance that
-- decrypts its next stage. Every one has to be bit-exact or the derived key is
-- wrong and the sample refuses to run, so these are not cosmetic values -- they
-- are the anti-tamper check itself.
--
-- The thirty-three split TWO ways, which is easy to get wrong and which I did get
-- wrong at first: TWENTY-FIVE come from twelve Path2D queries plus GetLength, and
-- EIGHT come from the RNG. Both surfaces are pinned in this file, because the key
-- does not care which is which -- a wrong NextNumber breaks it exactly as a wrong
-- tangent does.
--
-- Reconstructed from the envdump's own calls: three Path2DControlPoint.new calls
-- and the UDim2.new calls feeding them, with a 104 x 267 parent frame, which is
-- what makes the scale components resolve. All thirty-three packed values
-- reproduce exactly, which is what confirms the reconstruction.
--
-- Control point 2 has a ZERO left tangent, so segment 1 is the degree-reduction
-- case: degree 2 with the RIGHT handle, NOT a cubic with a doubled control point.
-- Modelling it as the latter puts two of four control rows 18 px out.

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
frame.Size = UDim2.new(0, 104, 0, 267)
frame.Parent = gui

local path = Instance.new("Path2D")
path.Parent = frame
path:SetControlPoints({
    Path2DControlPoint.new(UDim2.new(0.5, 1, 0, -1),      UDim2.new(0, 6, 0, 4),      UDim2.new(0, 4, 0, -7)),
    Path2DControlPoint.new(UDim2.new(0.25, -2, 0.25, -7), UDim2.new(0, 0, 0, 0),      UDim2.new(0, 3, 0, 4)),
    Path2DControlPoint.new(UDim2.new(0, -2, 0.125, -4),   UDim2.new(0.0625, 0, 0, 2), UDim2.new(-0.125, -2, 0, 6)),
})

-- The t values are written as ratios, NOT as the float32 literals the envdump
-- shows (0.66666668653488 and friends). The sample passes float32; this host
-- narrows t before using it. Passing the ratio therefore exercises that
-- narrowing, and a regression that dropped it would change these answers. Passing
-- the pre-narrowed literal would hide exactly that.

-- ---------------------------------------------------------------------------
-- CONFIRMED IDENTICAL TO A REAL CLIENT.
--
-- These are not "our current output". A client's copy of this key block was
-- compared byte for byte and bytes 0..156 match, which covers GetLength and every
-- plain-t query below. Changing any of these breaks agreement with a measured
-- client, not merely with a previous build.
-- ---------------------------------------------------------------------------
exact("GetLength", path:GetLength(), "109.99821472167969")

local function poc(t) return path:GetPositionOnCurve(t) end
exact("POC(2/3).X",   poc(2 / 3).X.Scale,   "0.19266380369663239")
exact("POC(2/3).Y",   poc(2 / 3).Y.Scale,   "0.20261131227016449")
exact("POC(2/7).X",   poc(2 / 7).X.Scale,   "0.43740189075469971")
exact("POC(2/7).Y",   poc(2 / 7).Y.Scale,   "0.057708483189344406")
exact("POC(7/15).X",  poc(7 / 15).X.Scale,  "0.27149572968482971")
exact("POC(7/15).Y",  poc(7 / 15).Y.Scale,  "0.19119435548782349")
exact("POC(0.8).X",   poc(0.8).X.Scale,     "0.10407690703868866")
exact("POC(0.8).Y",   poc(0.8).Y.Scale,     "0.15761423110961914")

local function toc(t) return path:GetTangentOnCurve(t) end
exact("TOC(0.5).X",   toc(0.5).X,   "9")
exact("TOC(0.5).Y",   toc(0.5).Y,   "12")
exact("TOC(0.125).X", toc(0.125).X, "-10.5")
exact("TOC(0.125).Y", toc(0.125).Y, "23.375")
exact("TOC(0.375).X", toc(0.375).X, "-47.5")
exact("TOC(0.375).Y", toc(0.375).Y, "98.125")

-- ---------------------------------------------------------------------------
-- CONFIRMED IDENTICAL TO A REAL CLIENT -- arc-length reparameterisation.
--
-- These were the project's longest-standing divergence and are now bit-exact.
-- The map is classical RK4 on dt/ds = 1/|C'(t)| with h = S/32, 32 steps, entirely
-- single precision -- read from RobloxStudioBeta.exe, implemented as marchArcRK4
-- in src/RobloxEnvironment.cpp. All eight values below are the MEASURED client
-- answers, confirmed against TWO independent client captures of this exact curve:
-- repro/_e126_rbx.txt and studio-harness GT_126 (RBX_126 is this 104x267
-- three-control-point shape; the CLI twin probe matches all 23 of its scalars).
--
--     query            a client (now also this host)
--     POCa(0.2).X      0.42766731977462769
--     POCa(0.2).Y      0.065600760281085968
--     POCa(0.25).X     0.40406739711761475
--     POCa(0.25).Y     0.084684990346431732
--     TOCa(0.5).X      -59.42242431640625
--     TOCa(0.5).Y      122.21151733398438
--     TOCa(1/3).X      -47.759552001953125
--     TOCa(1/3).Y      98.649360656738281
--
-- WHY THIS TOOK SO LONG, recorded so it is not re-litigated. The client's map is
-- NOT a mathematically exact arc-length parameterisation: inverting these four
-- answers gives arc/L off by up to 1.05% (u=0.5 -> 0.510490), where an exact
-- integrator returns arc/L = u to six digits. The OLD host WAS that exact
-- integrator and therefore disagreed with the client; the fix was to reproduce
-- the client's low-order RK4 defect, not to integrate more accurately. So do NOT
-- "improve" marchArcRK4 to double precision or an exact quadrature -- that moves
-- every value here back OFF the client. (A dozen families -- length scaling,
-- panel/chord tables at every N, fixed-iteration Newton, non-pixel metrics -- were
-- eliminated before RK4 was found; see git history, and do not re-derive floats
-- from RC4 key bytes: an earlier POCa(0.2).X carried as 0.42766952514648438 from
-- byte 157 was wrong in its last digits. Ask for a capture.)
-- ---------------------------------------------------------------------------
local function pocarc(t) return path:GetPositionOnCurveArcLength(t) end
exact("POCarc(0.2).X",   pocarc(0.2).X.Scale,   "0.42766731977462769")
exact("POCarc(0.2).Y",   pocarc(0.2).Y.Scale,   "0.065600760281085968")
exact("POCarc(0.25).X",  pocarc(0.25).X.Scale,  "0.40406739711761475")
exact("POCarc(0.25).Y",  pocarc(0.25).Y.Scale,  "0.084684990346431732")

local function tocarc(t) return path:GetTangentOnCurveArcLength(t) end
exact("TOCarc(0.5).X",   tocarc(0.5).X,   "-59.42242431640625")
exact("TOCarc(0.5).Y",   tocarc(0.5).Y,   "122.21151733398438")
exact("TOCarc(1/3).X",   tocarc(1 / 3).X, "-47.759552001953125")
exact("TOCarc(1/3).Y",   tocarc(1 / 3).Y, "98.649360656738281")

-- ---------------------------------------------------------------------------
-- THE OTHER EIGHT PACKS: THE RNG. UNVERIFIED AGAINST A CLIENT.
--
-- Easy to miss, and I did miss it: eight of the thirty-three packed values are
-- not geometry at all. They are Random.new(1848853924) draws, and they occupy the
-- tail of the key block (+232, +236, +248, +252, plus two int32s at +240/+244
-- from NextInteger). A wrong draw breaks the key exactly as a wrong tangent does.
--
-- *** THE VERIFICATION GAP. *** The host's PCG32 is Luau's verbatim and the source
-- records it confirmed against 100 live-client outputs -- but all 100 were
-- NextInteger, which scales ONE draw by the span width. NextNumber takes a
-- different path: two 32-bit draws combined and scaled by 2^-64. Five of the eight
-- values here come through that unverified path.
--
-- So these are pinned as REGRESSION anchors, not as client-confirmed values. Do
-- not read a pass here as agreement with Roblox. The measurement that would
-- settle it is five lines on a client:
--     local r = Random.new(1848853924)
--     for i = 1, 5 do print(string.format("%.17g", r:NextNumber())) end
-- ---------------------------------------------------------------------------
local rng = Random.new(1848853924)
exact("NextNumber #1", rng:NextNumber(), "0.079529234698870799")
exact("NextNumber #2", rng:NextNumber(), "0.46002422869871995")
exact("NextNumber #3", rng:NextNumber(), "0.16164135303688829")
exact("NextNumber #4", rng:NextNumber(), "0.89274341716492445")
exact("NextNumber #5", rng:NextNumber(), "0.88456163784057673")

-- The seed schedule matters as much as the draw: a fresh Random must restart the
-- stream, so a shared-state regression would show here rather than silently
-- shifting every value downstream.
exact("reseed #1", Random.new(1848853924):NextNumber(), "0.079529234698870799")


if failures == 0 then
    print("path2d-sample-curve-ok")
else
    print(string.format("%d failing value(s)", failures))
end
