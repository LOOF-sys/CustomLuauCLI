--!nolint
-- Instance property fidelity: defaults, storage width, clamping, and members
-- that must exist at all. Every expected value here was measured in Studio
-- (RBX_64 / RBX_65 / RBX_66).
--
-- These matter beyond tidiness: a Luraph v15 sample reads defaults it never set
-- and folds them into its environment fingerprint, so a default that is right to
-- three decimal places and wrong after is a divergence.

local failures = 0
local function exact(label, got, want)
    local text = string.format("%.17g", got)
    if text ~= want then
        failures = failures + 1
        print(string.format("FAIL %s: got %s want %s", label, text, want))
    end
end
local function ok(label, condition)
    if not condition then
        failures = failures + 1
        print("FAIL " .. label)
    end
end
local function settable(label, fn)
    local succeeded, err = pcall(fn)
    if not succeeded then
        failures = failures + 1
        print("FAIL " .. label .. " not settable: " .. tostring(err))
    end
end

-- Defaults. Part.Size.Y is 1.2, not 1 -- and Mass follows from it, which is the
-- check that Mass is computed rather than a constant.
local part = Instance.new("Part")
exact("Part.Size.Y default",  part.Size.Y,  "1.2000000476837158")
exact("Part.Mass default",    part.Mass,    "6.7200002670288086")
exact("Part.Color.R default", part.Color.R, "0.63921570777893066")
exact("Part.Color.G default", part.Color.G, "0.63529413938522339")
exact("Part.Color.B default", part.Color.B, "0.64705884456634521")

local frame = Instance.new("Frame")
ok("Frame.Size default is zero", frame.Size.X.Offset == 0 and frame.Size.Y.Offset == 0)
exact("Frame.BackgroundColor3.R default", frame.BackgroundColor3.R, "0.63921570777893066")
exact("TextLabel.TextSize default", Instance.new("TextLabel").TextSize, "8")

-- Mass tracks Size and Material rather than being fixed.
local sized = Instance.new("Part")
sized.Size = Vector3.new(1.1, 2.2, 3.3)
exact("Part.Mass follows Size", sized.Mass, "5.5901999473571777")

-- Storage width. Each is set to a value NOT exactly representable in float32,
-- because a value like 0.5 is exact in both widths and cannot show a difference.
local widths = {
    {"Frame.BackgroundTransparency", function(v) frame.BackgroundTransparency = v return frame.BackgroundTransparency end, 0.3, "0.30000001192092896"},
    {"Frame.Rotation",               function(v) frame.Rotation = v return frame.Rotation end, 1.1, "1.1000000238418579"},
    {"Part.Transparency",            function(v) part.Transparency = v return part.Transparency end, 0.3, "0.30000001192092896"},
    {"Part.Reflectance",             function(v) part.Reflectance = v return part.Reflectance end, 0.3, "0.30000001192092896"},
}
for _, case in ipairs(widths) do
    exact(case[1], case[2](case[3]), case[4])
end

local light = Instance.new("PointLight")
light.Brightness = 1.1
light.Range = 1.1
exact("PointLight.Brightness", light.Brightness, "1.1000000238418579")
exact("PointLight.Range",      light.Range,      "1.1000000238418579")
ok("PointLight:IsA(Light)", light:IsA("Light"))
ok("SpotLight:IsA(Light)",  Instance.new("SpotLight"):IsA("Light"))

local lighting = game:GetService("Lighting")
lighting.Brightness = 1.1
lighting.ClockTime = 1.1
exact("Lighting.Brightness", lighting.Brightness, "1.1000000238418579")
exact("Lighting.ClockTime",  lighting.ClockTime,  "1.1000000238418579")

local scale = Instance.new("UIScale")
scale.Scale = 1.1
exact("UIScale.Scale", scale.Scale, "1.1000000238418579")

local label = Instance.new("TextLabel")
label.TextTransparency = 0.3
exact("TextLabel.TextTransparency", label.TextTransparency, "0.30000001192092896")

-- AnchorPoint is CLAMPED to [0,1], not merely stored.
frame.AnchorPoint = Vector2.new(1.1, -0.5)
exact("AnchorPoint.X clamped", frame.AnchorPoint.X, "1")
exact("AnchorPoint.Y clamped", frame.AnchorPoint.Y, "0")

-- TextSize is an integer on write.
label.TextSize = 17.7
exact("TextSize truncates", label.TextSize, "17")

-- Members that must simply EXIST -- these raised "not a valid member" before.
settable("Frame.Transparency",     function() frame.Transparency = 0.5 end)
settable("TextStrokeTransparency", function() label.TextStrokeTransparency = 0.5 end)
settable("LineHeight",             function() label.LineHeight = 1.5 end)
settable("Part.Friction",          function() part.Friction = 0.4 end)
settable("Part.Elasticity",        function() part.Elasticity = 0.6 end)
settable("UICorner.CornerRadius",  function() Instance.new("UICorner").CornerRadius = UDim.new(0, 4) end)
settable("UIGradient.Rotation",    function() Instance.new("UIGradient").Rotation = 45 end)
settable("UIGradient.Offset",      function() Instance.new("UIGradient").Offset = Vector2.new(0.1, 0.1) end)
settable("UIStroke.Thickness",     function() Instance.new("UIStroke").Thickness = 2 end)
settable("UIStroke.Transparency",  function() Instance.new("UIStroke").Transparency = 0.5 end)
settable("TextBounds read",        function() return label.TextBounds.X end)
settable("Camera.ViewportSize",    function() return workspace.CurrentCamera.ViewportSize.X end)

-- A BasePart's Color is 8 BITS PER CHANNEL and does not read back what was
-- written. Measured against Studio (RBX_64): setting 0.3 gives 76/255.
--
-- The rule is TRUNCATION and that value settles it rather than leaving a tie --
-- 0.3 stores as 0.30000001192092896, times 255 is 76.500003, just ABOVE the
-- halfway point, so rounding to nearest would give 77 and read back
-- 0.30196079611778259. A client gives 76.
--
-- The quantisation belongs to the PART, not to Color3: a Frame's
-- BackgroundColor3 keeps full float32 precision in the same capture, and that
-- contrast is asserted here so the rule cannot leak onto GUI colours.
do
    local part = Instance.new("Part")
    part.Color = Color3.new(0.3, 0, 0)
    exact("BasePart.Color quantises to 8 bits", part.Color.R, "0.29803922772407532")

    local panel = Instance.new("Frame")
    panel.BackgroundColor3 = Color3.new(0.3, 0, 0)
    exact("Frame.BackgroundColor3 does NOT", panel.BackgroundColor3.R, "0.30000001192092896")

    -- *** THE SAME 8-BIT LEVEL RESOLVES DIFFERENTLY ON DIFFERENT PROPERTIES. ***
    --
    -- k/255 falls between two float32 neighbours on 126 of the 256 levels, and
    -- a client does not pick one consistently. k = 27 and k = 53 appear in both
    -- rows below and come back DIFFERENT. These are stored constants, not
    -- computed ones, so each is pinned from its own capture (RBX_67).
    --
    -- This pair is the regression test: a rule derived from either row alone
    -- reproduces that row and breaks the other, which is exactly what happened
    -- when a reciprocal-multiply rule was briefly shipped here.
    local border = Instance.new("Frame").BorderColor3
    exact("Frame.BorderColor3 R  k=27", border.R, "0.10588235408067703")
    exact("Frame.BorderColor3 B  k=53", border.B, "0.20784313976764679")
    local textColour = Instance.new("TextButton").TextColor3
    exact("TextButton.TextColor3 R  k=27 -- the OTHER neighbour", textColour.R,
        "0.10588236153125763")
    exact("TextButton.TextColor3 B  k=53 -- likewise", textColour.B,
        "0.20784315466880798")
    exact("Fire.SecondaryColor B  k=55", Instance.new("Fire").SecondaryColor.B,
        "0.21568629145622253")

    -- The quantiser is measured only at level 76, where the two neighbours
    -- agree, so its form is NOT pinned. Asserting a discriminating level here
    -- would be pinning a guess -- the palette capture cannot stand in for it,
    -- because the whole point above is that one property does not predict
    -- another. Level 1 is asserted because it agrees under both forms.
    local exactPart = Instance.new("Part")
    exactPart.Color = Color3.new(1, 254 / 255, 1 / 255)
    exact("8-bit value round-trips R", exactPart.Color.R, "1")
    exact("8-bit value round-trips B", exactPart.Color.B, "0.0039215688593685627")
end

-- Camera scalars, measured against Studio (RBX_65). Both of these were wrong:
-- FieldOfView was stored at double width, so 70.7 read back 70.700000000000003
-- against a client's 70.699996948242188; and HeadScale did not exist at all, so
-- writing it raised "HeadScale is not a valid member of Camera".
do
    local cam = workspace.CurrentCamera
    cam.FieldOfView = 70.7
    exact("Camera.FieldOfView is float32", cam.FieldOfView, "70.699996948242188")
    cam.HeadScale = 1.1
    exact("Camera.HeadScale is float32", cam.HeadScale, "1.1000000238418579")
    exact("Camera.HeadScale default", Instance.new("Camera").HeadScale, "1")
end

-- ENUM-TYPED PROPERTY DEFAULTS, against Studio (RBX_68).
--
-- This surface was badly wrong and nothing was checking it: of 43 captured rows,
-- 24 were either MISSING -- reading them raised, so a script comparing one got an
-- error instead of an EnumItem -- or carried the wrong default. All 43 match now.
--
-- The two that were merely wrong are the interesting ones, because a wrong value
-- is harder to notice than a missing property:
--   * Part.TopSurface is Studs where the other five faces are Smooth
--   * UIGridLayout fills Horizontally where the other layout classes fill Vertically
--   * a fresh Camera is Fixed, not Custom (Custom is what a running client puts on
--     CurrentCamera, which this host still does -- asserted below so the class
--     default and the live camera cannot be conflated again)
local enumDefaults = {
    { "Part", "TopSurface", "Enum.SurfaceType.Studs" },
    { "Part", "FrontSurface", "Enum.SurfaceType.Smooth" },
    { "Frame", "AutomaticSize", "Enum.AutomaticSize.None" },
    { "Frame", "SizeConstraint", "Enum.SizeConstraint.RelativeXY" },
    { "Frame", "BorderMode", "Enum.BorderMode.Outline" },
    { "Frame", "SelectionBehaviorUp", "Enum.SelectionBehavior.Escape" },
    { "TextLabel", "TextXAlignment", "Enum.TextXAlignment.Center" },
    { "TextLabel", "TextYAlignment", "Enum.TextYAlignment.Center" },
    { "TextLabel", "TextTruncate", "Enum.TextTruncate.None" },
    { "ImageLabel", "ResampleMode", "Enum.ResamplerMode.Default" },
    { "ScrollingFrame", "VerticalScrollBarInset", "Enum.ScrollBarInset.None" },
    { "UIListLayout", "FillDirection", "Enum.FillDirection.Vertical" },
    { "UIGridLayout", "FillDirection", "Enum.FillDirection.Horizontal" },
    { "UIPageLayout", "EasingStyle", "Enum.EasingStyle.Back" },
    { "UIAspectRatioConstraint", "DominantAxis", "Enum.DominantAxis.Width" },
    { "Sound", "RollOffMode", "Enum.RollOffMode.Inverse" },
    { "ParticleEmitter", "Shape", "Enum.ParticleEmitterShape.Box" },
    { "ParticleEmitter", "Orientation", "Enum.ParticleOrientation.FacingCamera" },
    { "Humanoid", "RigType", "Enum.HumanoidRigType.R6" },
    { "Humanoid", "DisplayDistanceType", "Enum.HumanoidDisplayDistanceType.Viewer" },
    { "SurfaceGui", "Face", "Enum.NormalId.Front" },
    { "ScreenGui", "ZIndexBehavior", "Enum.ZIndexBehavior.Global" },
    { "Camera", "CameraType", "Enum.CameraType.Fixed" },
}
for _, row in ipairs(enumDefaults) do
    local instance = Instance.new(row[1])
    local ok, value = pcall(function() return instance[row[2]] end)
    if not ok then
        failures = failures + 1
        print(string.format("FAIL %s.%s is missing entirely", row[1], row[2]))
    elseif typeof(value) ~= "EnumItem" then
        failures = failures + 1
        print(string.format("FAIL %s.%s is %s, not an EnumItem", row[1], row[2], typeof(value)))
    elseif tostring(value) ~= row[3] then
        failures = failures + 1
        print(string.format("FAIL %s.%s: got %s want %s", row[1], row[2], tostring(value), row[3]))
    end
end
-- Beam.FaceCamera and BillboardGui.SizeOffset were missing too, and are not enums.
do
    local beam = Instance.new("Beam")
    if beam.FaceCamera ~= false then
        failures = failures + 1
        print("FAIL Beam.FaceCamera default")
    end
    local billboard = Instance.new("BillboardGui")
    if billboard.SizeOffset.X ~= 0 or billboard.SizeOffset.Y ~= 0 then
        failures = failures + 1
        print("FAIL BillboardGui.SizeOffset default")
    end
end
-- The live camera keeps Custom even though the class default is Fixed.
if tostring(workspace.CurrentCamera.CameraType) ~= "Enum.CameraType.Custom" then
    failures = failures + 1
    print(string.format("FAIL CurrentCamera.CameraType: got %s want Enum.CameraType.Custom",
        tostring(workspace.CurrentCamera.CameraType)))
end

-- CFrame ARITHMETIC IS FLOAT32 THROUGHOUT, in width AND in order.
-- Measured against Studio (RBX_60, RBX_62).
--
-- Three separate defects sat here, and each was invisible while the others were
-- present:
--   * a CFrame built by a CONSTRUCTOR had float32 rotation components; one
--     produced by MULTIPLICATION did not -- 0.26405199980053373 is not even a
--     float32 value;
--   * the rotation product accumulated in double and rounded once, which is one
--     ULP out even after the storage is narrowed;
--   * the matrix-VECTOR product folded the position in FIRST, which agrees with
--     a client on cf * cf2 and disagrees on PointToWorldSpace.
--
-- The last is why all three are asserted together: fixing the width alone leaves
-- the order wrong, and the order is only visible on some inputs.
do
    local cf = CFrame.new(1.1, 2.2, 3.3) * CFrame.Angles(0.3, 0.4, 0.5)
    local cf2 = CFrame.new(0.5, -1.5, 2.5) * CFrame.Angles(-0.2, 0.1, 0.7)
    local product = { (cf * cf2):GetComponents() }
    exact("CFrame product position X", product[1], "3.1400694847106934")
    exact("CFrame product rotation[0]", product[4], "0.26405203342437744")

    local a3 = Vector3.new(1.1, 2.2, 3.3)
    exact("CFrame PointToWorldSpace Z", cf:PointToWorldSpace(a3).Z, "6.963407039642334")
    exact("CFrame times Vector3 Y", (cf * a3).Y, "3.6397428512573242")

    -- every rotation component of an arithmetic result must be storable as float32
    local function isFloat32(v) return string.unpack("<f", string.pack("<f", v)) == v end
    for index = 4, 12 do
        if not isFloat32(product[index]) then
            failures = failures + 1
            print(string.format("FAIL CFrame product rotation[%d] is not float32: %.17g",
                index - 4, product[index]))
        end
    end
end

-- Vector3:Cross IS A FLOAT32 COMPUTATION, and Angle follows from it.
-- Measured against Studio (RBX_59, RBX_62).
--
-- The near-parallel row discriminates, and the cause is CROSS rather than Angle.
-- Computing the cross in double from float32 inputs leaves a residual of
-- (1.49e-08, -7.45e-09, 0); computing it in float32 gives exactly (0, 0, 0),
-- because 2*f32(0.3) and 3*f32(0.2) round to the SAME float32 so the subtraction
-- cancels exactly. A client answers zero for both the cross and the angle.
--
-- An acos form dividing by a single sqrt(l2a * l2b) also reproduces all four
-- Angle rows, and was briefly shipped -- but it fits the symptom and says nothing
-- about Cross, which is wrong on its own and feeds everything downstream. The
-- cross assertions below are what make the difference between the two testable.
--
-- There are TWO Angle implementations and only the native-vector one is live;
-- Vector3 is a native Luau vector, so the boxed-userdata path is never reached
-- for it and edits there change nothing.
exact("Vector3:Cross near-parallel X", Vector3.new(1, 2, 3):Cross(Vector3.new(0.1, 0.2, 0.3)).X, "0")
exact("Vector3:Cross near-parallel Y", Vector3.new(1, 2, 3):Cross(Vector3.new(0.1, 0.2, 0.3)).Y, "0")
exact("Vector3:Cross perpendicular Z", Vector3.new(1, 0, 0):Cross(Vector3.new(0, 1, 0)).Z, "1")
exact("Vector3:Angle near-parallel",  Vector3.new(1, 2, 3):Angle(Vector3.new(0.1, 0.2, 0.3)), "0")
exact("Vector3:Angle proportional",   Vector3.new(1, 2, 3):Angle(Vector3.new(2, 4, 6)), "0")
exact("Vector3:Angle self",           Vector3.new(1, 2, 3):Angle(Vector3.new(1, 2, 3)), "0")
exact("Vector3:Angle perpendicular",  Vector3.new(1, 0, 0):Angle(Vector3.new(0, 1, 0)),
    "1.5707963705062866")
-- THE DISCRIMINATOR. The four rows above do NOT distinguish atan2 of the float32
-- cross from acos of a cosine divided by a single sqrt(l2a * l2b) -- both forms
-- reproduce all four, and both were shipped while that was believed to settle it.
-- This pair separates them by 109,744 ULP on the worst case and 20 here; without
-- it, changing the formula passes every other assertion in this file.
exact("Vector3:Angle discriminator", Vector3.new(-2, -2, -0.25):Angle(Vector3.new(1, 1, 0.1)),
    "3.1240265369415283")

-- MAGNITUDE IS FLOAT32 AT EVERY STEP, not a double narrowed once at the end.
--
-- The components below are what GetTangentOnCurve returns on the sample path,
-- identical on both hosts to the last digit; only the magnitude differed.
--
--     f32(sqrt(double x*x + y*y))           37.297737121582031   narrowed once
--     f32(sqrt(f32(f32(x*x) + f32(y*y))))   37.297740936279297   a client
--
-- *** THE PREVIOUS PROBE FOR THIS COULD NOT FAIL. *** It used (3,4), (5,12),
-- (8,15), (0,0) and (1,0) -- Pythagorean triples and trivial vectors, where the
-- two models agree by construction. The models differ on 17.1% of random Vector2
-- and 19.0% of random Vector3 magnitudes, so a green result there meant nothing.
-- Same failure as the Angle controls above. Both now carry a row that can fail.
do
    local x, y = 15.214280128479004, -34.0535888671875
    exact("Vector2.Magnitude float32 throughout", Vector2.new(x, y).Magnitude,
        "37.297740936279297")
    exact("Vector3.Magnitude, same components", Vector3.new(x, y, 0).Magnitude,
        "37.297740936279297")
    -- the property and the native library must agree on ONE vector: they are the
    -- same object on a client, and they answered differently here once before.
    ok("vector.magnitude agrees with the property",
        vector.magnitude(vector.create(x, y, 0)) == Vector3.new(x, y, 0).Magnitude)
    exact("Vector3(1,1,1) magnitude", Vector3.new(1, 1, 1).Magnitude,
        "1.7320507764816284")
end

-- FIVE PROPERTIES THAT RAISED ON ACCESS. A member absent from the model is
-- rejected on BOTH read and write, so an ordinary access aborted a script that
-- runs on a client. Measured, fu194.
do
    local emitter = Instance.new("ParticleEmitter")
    ok("ParticleEmitter.Lifetime", emitter.Lifetime.Min == 5 and emitter.Lifetime.Max == 10)
    ok("ParticleEmitter.Speed", emitter.Speed.Min == 5 and emitter.Speed.Max == 5)
    ok("ParticleEmitter.SpreadAngle", emitter.SpreadAngle.X == 0 and emitter.SpreadAngle.Y == 0)

    -- A NumberSequence is a RECORD, and the model could not store one at all;
    -- that is what made this property unfixable rather than merely absent.
    local widths = Instance.new("Trail").WidthScale
    ok("Trail.WidthScale is a NumberSequence", typeof(widths) == "NumberSequence")
    ok("Trail.WidthScale keypoints", #widths.Keypoints == 2
        and widths.Keypoints[1].Time == 0 and widths.Keypoints[1].Value == 1
        and widths.Keypoints[1].Envelope == 0
        and widths.Keypoints[2].Time == 1 and widths.Keypoints[2].Value == 1
        and widths.Keypoints[2].Envelope == 0)

    -- *** The one that was a WRITE failure, which is why it ranked first. ***
    local part = Instance.new("Part")
    -- NOT MEASURED: the capture covers the value read back after a SET, not the
    -- default. nil is the documented default and is what keeps the property
    -- optional; labelled unverified rather than presented as measured.
    ok("Part.CustomPhysicalProperties defaults to nil (UNVERIFIED)",
        part.CustomPhysicalProperties == nil)
    part.CustomPhysicalProperties = PhysicalProperties.new(1.1, 0.3, 0.5)
    exact("CustomPhysicalProperties Density after a set",
        part.CustomPhysicalProperties.Density, "1.1000000238418579")

    -- A record survives a round trip through a property generally, not just for
    -- the two properties that needed it.
    local trail = Instance.new("Trail")
    trail.WidthScale = NumberSequence.new(0.25, 0.75)
    ok("a record round-trips through a property",
        trail.WidthScale.Keypoints[1].Value == 0.25
        and trail.WidthScale.Keypoints[2].Value == 0.75)
end

-- DATATYPE tostring FORMATS. All measured, RBX_116.
--
-- *** THE SEQUENCE FORMS END WITH A TRAILING SPACE *** -- each keypoint emits its
-- fields each followed by one, including the last. The probe that captured these
-- pads only its LABEL, so the trailing space is real output, not column padding.
-- NumberRange has one too, which is easy to miss because it looks like padding.
do
    local function form(label, value, want)
        local got = tostring(value)
        if got ~= want then
            failures = failures + 1
            print(string.format("FAIL tostring %s: got [%s] want [%s]", label, got, want))
        end
    end
    form("NumberSequence", NumberSequence.new(0.1, 0.9), "0 0.1 0 1 0.9 0 ")
    form("NumberSequenceKeypoint", NumberSequenceKeypoint.new(0.5, 0.75, 0.125), "0.5 0.75 0.125 ")
    form("ColorSequence", ColorSequence.new(Color3.new(1, 0, 0)), "0 1 0 0 0 1 1 0 0 0 ")
    form("ColorSequence 2 stops", ColorSequence.new(Color3.new(1, 0, 0), Color3.new(0, 0, 1)),
        "0 1 0 0 0 1 0 0 1 0 ")
    form("ColorSequenceKeypoint", ColorSequenceKeypoint.new(0.5, Color3.new(0, 1, 0)), "0.5 0 1 0 0 ")
    form("NumberRange trailing space", NumberRange.new(5, 10), "5 10 ")
    form("Faces prints its members", Faces.new(Enum.NormalId.Top), "Top")
    -- Axes.new(Enum.Axis.X) ALSO sets Left and Right -- an axis spans two faces --
    -- so a member dump that does not filter to X/Y/Z answers "X, Left, Right".
    form("Axes filters to X/Y/Z", Axes.new(Enum.Axis.X), "X")

    -- *** ONE FORMATTER, NINE SIGNIFICANT DIGITS, VALUE PRINTED AS STORED. ***
    --
    -- These two look like they disagree and do not:
    --     PhysicalProperties  1.1 -> "1.10000002"
    --     NumberSequence      0.1 -> "0.1", not "0.100000001"
    -- PhysicalProperties holds float32s and a sequence keypoint holds the double,
    -- so ONE %.9g formatter reproduces both. That was briefly modelled as a
    -- per-datatype split and it is not one -- the difference is STORAGE width.
    --
    -- Which is why these two are asserted together: narrowing to float32 inside
    -- the formatter fixes nothing and breaks the sequence rows above.
    form("PhysicalProperties is 9 significant digits",
        PhysicalProperties.new(1.1, 0.3, 0.5), "1.10000002, 0.300000012, 0.5, 1, 1, 1")
    -- The sixth column is a value this host has no member for; a client shows 1.
    -- Emitted as that constant rather than invented as a named property.
end

-- ATTACHMENT: two absent members and a NEGATIVE ZERO that survives assignment.
do
    local at = Instance.new("Attachment")
    ok("Attachment.Axis", at.Axis == Vector3.new(1, 0, 0))
    ok("Attachment.SecondaryAxis", at.SecondaryAxis == Vector3.new(0, 1, 0))
    -- 1/x is the only way to see it: -0 == 0 is true, so an equality check passes
    -- either way and cannot detect this.
    ok("Orientation.X is negative zero", 1 / at.Orientation.X == -math.huge)
    ok("Orientation.Y is POSITIVE zero", 1 / at.Orientation.Y == math.huge)
    at.Orientation = Vector3.new(0, 0, 0)
    -- *** The write side, not just the default. *** Reproducing the default alone
    -- passes a probe that only reads a fresh instance and is still wrong the
    -- moment anything assigns (0, 0, 0).
    ok("still negative zero after assigning (0,0,0)", 1 / at.Orientation.X == -math.huge)
    at.Orientation = Vector3.new(5, 0, 0)
    ok("a real value is stored unchanged", at.Orientation.X == 5)
    ok("Position prints positive zeros", 1 / at.Position.X == math.huge)
end
-- CAPABILITY ERRORS CARRY NO "chunk:line:" PREFIX. These samples harvest error
-- strings as fingerprint material, so a prefix a client omits is itself a
-- mismatch. Measured on all three modelled methods, across two capabilities.
do
    local function bare(label, fn, want)
        local okCall, message = pcall(fn)
        if okCall then
            failures = failures + 1
            print(string.format("FAIL %s: did not raise", label))
        elseif message ~= want then
            failures = failures + 1
            print(string.format("FAIL %s: got [%s] want [%s]", label, message, want))
        end
    end
    local screen = Instance.new("ScreenGui")
    local box = Instance.new("Frame")
    box.Size = UDim2.new(0, 173, 0, 293)
    box.Parent = screen
    local curve = Instance.new("Path2D")
    curve.Parent = box
    bare("Path2D:GetSegmentCount", function() return curve:GetSegmentCount() end,
        "The current thread cannot call 'GetSegmentCount' (lacking capability RobloxScript)")
    bare("RunService:IsEdit", function() return game:GetService("RunService"):IsEdit() end,
        "The current thread cannot call 'IsEdit' (lacking capability Plugin)")
    bare("DataModel:GetJobsInfo", function() return game:GetJobsInfo() end,
        "The current thread cannot call 'GetJobsInfo' (lacking capability Plugin)")
end

-- GetBoundingRect RENDERS AT NINE DIGITS TOO, and six-digit output was hiding a
-- real numeric difference in the values themselves.
--
--     a client   -13.0648785, -5.27312899, 88.5, 111.203522
--     six-digit  -13.0649, -5.27313, 88.5, 111.204        <- both sides looked equal
--
-- The empty-path corner is the clean row: every component is exactly +/-FLT_MAX,
-- so it tests the FORMAT alone with no arithmetic in the way.
do
    local screen = Instance.new("ScreenGui")
    local box = Instance.new("Frame")
    box.Size = UDim2.new(0, 173, 0, 293)
    box.Parent = screen
    local empty = Instance.new("Path2D")
    empty.Parent = box
    local bounds = tostring(empty:GetBoundingRect())
    ok("empty GetBoundingRect renders FLT_MAX at nine digits",
        bounds == "-3.40282347e+38, -3.40282347e+38, 3.40282347e+38, 3.40282347e+38")

    -- Two Path2D argument errors, both measured BARE -- no "chunk:line:" prefix.
    local curve = Instance.new("Path2D")
    curve.Parent = box
    curve:SetControlPoints({
        Path2DControlPoint.new(UDim2.new(0, 0, 0, 0), UDim2.new(0, 0, 0, 0), UDim2.new(0.5, 0, 0, 0)),
        Path2DControlPoint.new(UDim2.new(1, 0, 1, 0), UDim2.new(-0.5, 0, 0, 0), UDim2.new(0, 0, 0, 0)),
    })
    local _, missing = pcall(function() return curve:GetPositionOnCurve() end)
    ok("GetPositionOnCurve no argument is bare", missing == "Argument 1 missing or nil")
    local _, cast = pcall(function() return curve:GetPositionOnCurve("z") end)
    ok("GetPositionOnCurve wrong type is bare", cast == "Unable to cast string to float")
end
-- RANDOM METHODS CALLED WITHOUT THEIR SELF. These raise the ORDINARY
-- missing-argument message, not "Expected ':' not '.'" -- entirely different
-- sentences. All four were the odd ones out: Connect, Disconnect, FromName and
-- FromValue already took the right path. Measured, RBX_120, where 57 of 61
-- fingerprinted functions matched and these four were the whole difference.
--
-- The Luraph sample calls each of the 61 bare inside xpcall and packs the
-- message, so the text is a key input rather than cosmetic.
--
-- *** The calling context matters: *** pcall on the raw function has no Lua
-- frame above it, so a level-1 message comes out BARE. Wrapping it in a closure
-- adds a chunk:line prefix and would not match the probe.
do
    local rng = Random.new(1)
    local expected = {
        NextInteger = "missing argument #1 to 'NextInteger' (Random expected)",
        NextNumber = "missing argument #1 to 'NextNumber' (Random expected)",
        NextUnitVector = "missing argument #1 to 'NextUnitVector' (Random expected)",
        Shuffle = "missing argument #1 to 'Shuffle' (Random expected)",
    }
    for _, name in ipairs({"NextInteger", "NextNumber", "NextUnitVector", "Shuffle"}) do
        local raised, message
        local thread = coroutine.create(function() raised, message = pcall(rng[name]) end)
        coroutine.resume(thread)
        ok("Random." .. name .. " bare call message", message == expected[name])
    end
    -- the methods must still work, and a wrong-type self takes the invalid form
    ok("Random methods still function", rng:NextInteger(1, 10) >= 1)
    local _, wrongType = pcall(function() return rng.NextNumber(5) end)
    ok("wrong-type self is the invalid form",
        string.find(tostring(wrongType),
            "invalid argument #1 to 'NextNumber' (Random expected, got number)", 1, true) ~= nil)
end

-- SEVEN GLOBALS A CLIENT HAS THAT THIS HOST DID NOT. Measured as their TYPES
-- only, RBX_123, so the contents are unverified -- what is asserted is that they
-- exist and are the right kind of thing.
--
-- *** collectgarbage is the one that matters. *** It is a base Lua global that
-- LUAU'S SANDBOX REMOVES and Roblox puts back, so it is present in every other
-- Lua environment and its absence is a cheap early tell.
do
    ok("collectgarbage exists", type(collectgarbage) == "function")
    ok("collectgarbage('count') answers kilobytes", type(collectgarbage("count")) == "number"
        and collectgarbage("count") > 0)
    for _, name in ipairs({"CatalogSearchParams", "Content", "DockWidgetPluginGuiInfo",
                           "RotationCurveKey", "SecurityCapabilities", "SharedTable"}) do
        ok(name .. " exists as a table", type(getfenv()[name]) == "table")
    end
end

-- FOUR BASE-INSTANCE MEMBERS THE API DUMP LISTS AS REACHABLE (Security=None)
-- AND THIS HOST DID NOT HAVE. Found by enumerating Instance from the dump and
-- probing every non-security member, not from a capture.
--
-- *** childAdded is the one that could have gone in WRONG. *** Registering it as
-- its own signal made it exist and never fire, which is worse than absent -- a
-- script connecting to it silently never runs. It must resolve to ChildAdded and
-- share one connection list, which is what this asserts rather than mere
-- existence.
do
    local parent = Instance.new("Folder")
    local upper, lower
    parent.ChildAdded:Connect(function(child) upper = child end)
    parent.childAdded:Connect(function(child) lower = child end)
    local kid = Instance.new("Folder")
    kid.Parent = parent
    task.wait()
    ok("ChildAdded fires", upper == kid)
    ok("childAdded is the SAME signal, and fires", lower == kid)

    -- The StyleSheet accessors. These returns are now MEASURED (2026-08-30,
    -- probes STYLED1/RESIM1) rather than taken from the API dump. The previous
    -- expectations here were a documented guess and all three were wrong:
    --
    --   GetStyled answers the property's REAL VALUE, not nil -- a Frame answers
    --   its BackgroundColor3 and a Part answers Transparency 0.
    --   A property the class does NOT have RAISES, with backticks round the name.
    --   The changed-signal is named "<Property>Changed", not
    --   "StyledPropertyChanged:<Property>", and an unknown name raises with a
    --   trailing full stop.
    --
    -- `parent` is a Folder, which has no BackgroundColor3 -- hence the raise.
    ok("GetStyled answers the real value for a property the class has",
        parent:GetStyled("Archivable") == parent.Archivable)
    ok("GetStyled RAISES for a property the class lacks",
        not pcall(function() return parent:GetStyled("BackgroundColor3") end))
    ok("GetStyled requires its name", not pcall(function() return parent:GetStyled() end))
    ok("GetStyledPropertyChangedSignal is a signal",
        typeof(parent:GetStyledPropertyChangedSignal("Archivable")) == "RBXScriptSignal")
    ok("GetStyledPropertyChangedSignal RAISES for an unknown name",
        not pcall(function() return parent:GetStyledPropertyChangedSignal("BackgroundColor3") end))
    ok("StyledPropertiesChanged is a signal",
        typeof(parent.StyledPropertiesChanged) == "RBXScriptSignal")
end

-- THE CLASS SWEEP: 410 reachable members across the five classes the sample
-- touches (ScreenGui, Frame, Folder, HttpService, RunService), enumerated from
-- the API dump. 46 were absent and raised on access.
--
-- *** THE VALUES BELOW ARE DOCUMENTED DEFAULTS, NOT MEASURED. *** The dump gives
-- the TYPE, which is what the type assertions rest on; nothing has captured a
-- client for the values. Present-with-a-plausible-default beats raising, because
-- raising aborts a script that runs on a client -- but these should not be
-- treated as measured. Same standing as HttpService.HttpEnabled.
do
    local frame = Instance.new("Frame")
    ok("Interactable defaults true", frame.Interactable == true)
    ok("Draggable defaults false", frame.Draggable == false)
    ok("SelectionOrder is a number", type(frame.SelectionOrder) == "number")
    ok("NextSelectionUp is nil", frame.NextSelectionUp == nil)
    ok("GuiState is an EnumItem", typeof(frame.GuiState) == "EnumItem")
    ok("InputSink is an EnumItem", typeof(frame.InputSink) == "EnumItem")
    ok("Style is an EnumItem", typeof(frame.Style) == "EnumItem")
    ok("MouseMoved is a signal", typeof(frame.MouseMoved) == "RBXScriptSignal")
    ok("TouchSwipe is a signal", typeof(frame.TouchSwipe) == "RBXScriptSignal")

    -- *** BackgroundColor and BorderColor are the deprecated BrickColor VIEWS,
    -- and they must be COMPUTED. *** A stored copy desyncs the moment a script
    -- assigns the Color3, which is the ordinary way these are set -- so the
    -- assertion is that it FOLLOWS, not merely that it exists.
    ok("BackgroundColor is a BrickColor", typeof(frame.BackgroundColor) == "BrickColor")
    frame.BackgroundColor3 = Color3.new(1, 0, 0)
    ok("the BrickColor view follows the Color3", frame.BackgroundColor.Name == "Really red")

    local screen = Instance.new("ScreenGui")
    ok("ScreenGui.ScreenInsets is an EnumItem", typeof(screen.ScreenInsets) == "EnumItem")
    ok("ScreenGui.SelectionBehaviorUp is an EnumItem",
        typeof(screen.SelectionBehaviorUp) == "EnumItem")
    ok("RunService.FrameNumber is a number",
        type(game:GetService("RunService").FrameNumber) == "number")
    ok("RunService:IsResimulating is false",
        game:GetService("RunService"):IsResimulating() == false)
end

-- BasePart members that were absent. The ones here invent nothing: BrickColor is
-- a computed view of Color, GetMass and GetRenderCFrame answer properties this
-- host already holds, and the joint/touch queries answer empty because no joint
-- system or simulation runs here.
do
    local part = Instance.new("Part")
    ok("BrickColor is a BrickColor", typeof(part.BrickColor) == "BrickColor")
    part.Color = Color3.new(1, 0, 0)
    -- *** COMPUTED, not stored: *** a stored copy would still say the old colour.
    ok("BrickColor follows Color", part.BrickColor.Name == "Really red")
    ok("brickColor alias agrees", part.brickColor.Name == part.BrickColor.Name)
    ok("GetMass agrees with Mass", part:GetMass() == part.Mass)
    ok("GetRenderCFrame is a CFrame", typeof(part:GetRenderCFrame()) == "CFrame")
    ok("nothing is connected", #part:GetConnectedParts() == 0 and #part:GetJoints() == 0)
    ok("nothing is touching", #part:GetTouchingParts() == 0)
    ok("IsGrounded is false", part:IsGrounded() == false)
    ok("Velocity is zero", part.Velocity == Vector3.new(0, 0, 0))
end

-- EVERY DATATYPE SCALAR IS STORED AS float32. Confirmed by capture (RBX_63) for
-- UDim, UDim2, Rect, Color3 and CFrame; the rule is general and this asserts it
-- across the whole surface, because TweenInfo was the one that had been missed.
--
-- *** TweenInfo is UNVERIFIED: *** every measured TweenInfo row uses Time = 1,
-- which cannot tell a float32 from a double. It follows the general rule and the
-- other records rather than a measurement of its own.
do
    local function narrowed(x)
        return (buffer.readf32(buffer.fromstring(string.pack("<f", x)), 0))
    end
    local cases = {
        {"Vector2.X", Vector2.new(0.1, 0.2).X},
        {"Vector3.X", Vector3.new(0.1, 0.2, 0.3).X},
        {"Color3.R", Color3.new(0.1, 0.2, 0.3).R},
        {"UDim.Scale", UDim.new(0.1, 5).Scale},
        {"UDim2.X.Scale", UDim2.new(0.1, 5, 0.2, 6).X.Scale},
        {"CFrame.X", CFrame.new(0.1, 0.2, 0.3).X},
        {"Rect.Min.X", Rect.new(0.1, 0.2, 0.3, 0.4).Min.X},
        {"NumberRange.Min", NumberRange.new(0.1, 0.2).Min},
        {"PhysicalProperties.Density", PhysicalProperties.new(0.1, 0.2, 0.3).Density},
        {"NumberSequenceKeypoint.Value", NumberSequenceKeypoint.new(0.5, 0.1).Value},
        {"TweenInfo.Time (UNVERIFIED)", TweenInfo.new(0.1).Time},
        {"TweenInfo.DelayTime (UNVERIFIED)",
            TweenInfo.new(1, Enum.EasingStyle.Quad, Enum.EasingDirection.Out, 0, false, 0.1).DelayTime},
    }
    for _, case in ipairs(cases) do
        ok(case[1] .. " is float32", case[2] == narrowed(case[2]))
    end
end

if failures == 0 then
    print("instance-properties-ok")
else
    error(string.format("instance properties: %d check(s) failed", failures))
end
