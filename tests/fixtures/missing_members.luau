--!nolint
-- Camera:WorldToViewportPoint and TextChatService.ChatVersion.
--
-- Both were reported as the blocker for a real sample once its decryption was
-- correct, and both are Security "None" in the API dump, so a client answers
-- them and this host raising "not a valid member" was the defect.
--
-- These assertions check the members WORK, not merely that they exist: a
-- present-but-dead member is worse than an absent one, because the caller stops
-- getting an error and starts getting a wrong answer. Single-token print lines
-- (Luau's print separates multiple arguments with a TAB).
local cam = workspace.CurrentCamera
assert(cam, "no CurrentCamera")

local vp = cam.ViewportSize
local fov = cam.FieldOfView
local origin = cam.CFrame.Position

-- Straight down the camera's own -Z must land dead centre at the true depth.
local ahead = Vector3.new(origin.X, origin.Y, origin.Z - 10)
local p, on = cam:WorldToViewportPoint(ahead)
print("centre-x " .. tostring(math.abs(p.X - vp.X / 2) < 1e-6))
print("centre-y " .. tostring(math.abs(p.Y - vp.Y / 2) < 1e-6))
print("centre-depth " .. tostring(math.abs(p.Z - 10) < 1e-6))
print("centre-onscreen " .. tostring(on))

-- Behind the camera keeps a NEGATIVE depth and is not on screen. Callers test
-- the sign, so collapsing it to a positive distance would silently draw ESP
-- boxes for things behind the player.
local q, on2 = cam:WorldToViewportPoint(Vector3.new(origin.X, origin.Y, origin.Z + 10))
print("behind-depth " .. tostring(q.Z < 0))
print("behind-onscreen " .. tostring(on2))

-- World +X goes right (larger X), world +Y goes UP the screen (smaller Y).
local r = cam:WorldToViewportPoint(Vector3.new(origin.X + 2, origin.Y, origin.Z - 10))
print("right-larger-x " .. tostring(r.X > vp.X / 2))
local u = cam:WorldToViewportPoint(Vector3.new(origin.X, origin.Y + 2, origin.Z - 10))
print("up-smaller-y " .. tostring(u.Y < vp.Y / 2))

-- FieldOfView is the VERTICAL angle: a point exactly on the top of the frustum
-- lands on the top edge. This is what pins the aspect handling -- if the fov
-- were treated as horizontal, this lands somewhere else entirely.
local halfH = math.tan(math.rad(fov) / 2) * 10
local edge = cam:WorldToViewportPoint(Vector3.new(origin.X, origin.Y + halfH, origin.Z - 10))
-- 1e-3 px, not 0: FieldOfView round-trips through float32, so the residual here
-- is ~9.6e-06 px of pure rounding. The tolerance still discriminates completely
-- -- treating FieldOfView as the HORIZONTAL angle, the mistake this pins, puts
-- this point at Y = -280, seven orders of magnitude away.
print("top-edge " .. tostring(math.abs(edge.Y) < 1e-3))

-- Far off to the side is still projected, but reports off-screen.
local far, on3 = cam:WorldToViewportPoint(Vector3.new(origin.X + 200, origin.Y, origin.Z - 10))
print("far-offscreen " .. tostring(on3 == false and far.X > vp.X))

local tcs = game:GetService("TextChatService")
print("chatversion-enum " .. tostring(tcs.ChatVersion == Enum.ChatVersion.TextChatService))
print("chatversion-name " .. tostring(tcs.ChatVersion.Name))
print("chatversion-value " .. tostring(tcs.ChatVersion.Value))

-- ScrollingFrame. A sample stopped on ScrollBarImageColor3; probing the class
-- showed 16 scriptable properties missing rather than one, so adding only the
-- reported name would have moved the same error one line down.
local gui = Instance.new("ScreenGui"); gui.Parent = game:GetService("CoreGui")
local sf = Instance.new("ScrollingFrame"); sf.Size = UDim2.new(0, 400, 0, 300); sf.Parent = gui
print("sf-barcolor " .. tostring(sf.ScrollBarImageColor3 == Color3.new(0, 0, 0)))
print("sf-bartransparency " .. tostring(sf.ScrollBarImageTransparency == 0))
print("sf-scrollingenabled " .. tostring(sf.ScrollingEnabled == true))
print("sf-canvasposition " .. tostring(sf.CanvasPosition == Vector2.new(0, 0)))
print("sf-autocanvas " .. tostring(sf.AutomaticCanvasSize == Enum.AutomaticSize.None))
print("sf-hinset " .. tostring(sf.HorizontalScrollBarInset == Enum.ScrollBarInset.None))
print("sf-vbarpos " .. tostring(sf.VerticalScrollBarPosition == Enum.VerticalScrollBarPosition.Right))
print("sf-topimage " .. tostring(sf.TopImage ~= "" and sf.TopImage ~= nil))
-- Writable, as the API dump says (Read None / Write None).
sf.ScrollBarImageColor3 = Color3.new(1, 0, 0)
print("sf-writable " .. tostring(sf.ScrollBarImageColor3 == Color3.new(1, 0, 0)))
-- AbsoluteWindowSize/AbsoluteCanvasSize are DERIVED. Pinning that they TRACK
-- their inputs is the whole point: a stored constant would pass a spot check
-- and then go stale the moment CanvasSize or the frame changes.
print("sf-window " .. tostring(sf.AbsoluteWindowSize == Vector2.new(400, 300)))
print("sf-canvas-default " .. tostring(sf.AbsoluteCanvasSize == Vector2.new(0, 600)))
sf.CanvasSize = UDim2.new(0, 1000, 0, 750)
print("sf-canvas-tracks " .. tostring(sf.AbsoluteCanvasSize == Vector2.new(1000, 750)))
sf.Size = UDim2.new(0, 200, 0, 100)
print("sf-window-tracks " .. tostring(sf.AbsoluteWindowSize == Vector2.new(200, 100)))

-- Enum-name STRING coercion on property assignment. A client accepts
-- `sf.VerticalScrollBarInset = "Always"`; this host raised "EnumItem expected,
-- got string" on every enum property, which stopped a sample on its first such
-- assignment. GUI code assigns enums by name constantly.
local sf2 = Instance.new("ScrollingFrame")
local fr2 = Instance.new("Frame")
print("coerce-inset " .. tostring(pcall(function() sf2.VerticalScrollBarInset = "Always" end)))
print("coerce-readback " .. tostring(sf2.VerticalScrollBarInset == Enum.ScrollBarInset.Always))
print("coerce-bordermode " .. tostring(pcall(function() fr2.BorderMode = "Inset" end)))
-- The EnumItem form must keep working...
print("coerce-enumitem " .. tostring(pcall(function() sf2.ScrollingDirection = Enum.ScrollingDirection.Y end)))
-- ...and a name the enum does NOT have must still RAISE. Accepting "Nope" where
-- a client refuses would be a tamper tell -- the reverse of the fix.
print("coerce-rejects-bogus " .. tostring(not pcall(function() sf2.VerticalScrollBarInset = "Nope" end)))

-- GUI surface a command-hub sample walks.
local tbx = Instance.new("TextBox")
local tbn = Instance.new("TextButton")
local uil = Instance.new("UIListLayout")
local imb = Instance.new("ImageButton")
print("gui-isfocused " .. tostring(tbx:IsFocused() == false))
print("gui-applylayout " .. tostring(pcall(function() uil:ApplyLayout() end)))
print("gui-sortfn " .. tostring(pcall(function() uil:SetCustomSortFunction(function() return true end) end)))
print("gui-mb2 " .. tostring(pcall(function() tbn.MouseButton2Down:Connect(function() end) end)))
print("gui-secondary " .. tostring(pcall(function() imb.SecondaryActivated:Connect(function() end) end)))
print("gui-style " .. tostring(tbn.Style == Enum.ButtonStyle.Custom))
print("gui-tilesize " .. tostring(imb.TileSize == UDim2.new(1, 0, 1, 0)))
print("gui-flex " .. tostring(uil.HorizontalFlex == Enum.UIFlexAlignment.None))
print("gui-strokecolor " .. tostring(tbx.TextStrokeColor3 == Color3.new(0, 0, 0)))
print("gui-graphemes " .. tostring(tbx.MaxVisibleGraphemes == -1))
print("gui-scrollvel " .. tostring(sf2:GetScrollVelocity() == Vector2.new(0, 0)))
-- FontSize is the deprecated enum mirror of TextSize, so Size8 is pinned by
-- this host's own measured TextSize of 8 rather than guessed.
print("gui-fontsize " .. tostring(tbn.FontSize == Enum.FontSize.Size8))
print("gui-fontsize-matches-textsize " .. tostring(tbn.TextSize == 8))
-- ENUM ASSIGNMENT, pinned against a real client (studio-harness/ENUMCOERCE1.txt
-- and ENUMCOERCE2.txt). A client accepts an EnumItem, a number by VALUE, and a
-- string by NAME or by value; it rejects the rest with specific texts. Accepting
-- what a client refuses is a tamper tell, so the rejections are pinned as hard
-- as the acceptances.
local el = Instance.new("TextLabel")
el.Font = 8
print("enum-num " .. tostring(el.Font == Enum.Font.Garamond))
print("enum-num-typeof " .. tostring(typeof(el.Font) == "EnumItem"))
el.Font = Enum.Font.Legacy
el.Font = 8.6
-- TRUNCATES toward zero, does NOT round: 8.6 would be Cartoon(9) if it rounded.
print("enum-truncates " .. tostring(el.Font == Enum.Font.Garamond))
el.Font = Enum.Font.Legacy
el.Font = -0.5
print("enum-trunc-negative " .. tostring(el.Font == Enum.Font.Legacy))
el.Font = "SourceSans"
print("enum-name-string " .. tostring(el.Font == Enum.Font.SourceSans))
el.Font = " 8 "
print("enum-digit-string " .. tostring(el.Font == Enum.Font.Garamond))
local function msg(fn) local ok, e = pcall(fn) return ok and "" or tostring(e) end
-- Font runs 0..51 then 100, so 52..99 are INVALID -- a range check would wrongly
-- accept them, which is why validation is against the enum's actual values.
print("enum-gap-rejected " .. tostring(msg(function() el.Font = 60 end)
    == "Unable to assign property Font. Invalid value 60 for enum Font"))
print("enum-bad-number " .. tostring(msg(function() el.Font = 9999 end)
    == "Unable to assign property Font. Invalid value 9999 for enum Font"))
print("enum-bad-name " .. tostring(msg(function() el.Font = "Nope" end)
    == 'Unable to assign property Font. Invalid value "Nope" for enum Font'))
-- a numeric STRING out of range reports as a NUMBER, unquoted
print("enum-bad-digit-string " .. tostring(msg(function() el.Font = "9999" end)
    == "Unable to assign property Font. Invalid value 9999 for enum Font"))
print("enum-bad-type " .. tostring(msg(function() el.Font = true end)
    == "Unable to assign property Font. EnumItem, number, or string expected, got boolean"))
-- a table must give the ENUM text, not readValue's own prefixed message
print("enum-bad-table " .. tostring(msg(function() el.TextXAlignment = {} end)
    == "Unable to assign property TextXAlignment. EnumItem, number, or string expected, got table"))
-- and a non-enum datatype property keeps its own measured message
print("datatype-msg " .. tostring(msg(function() el.Size = "x" end)
    == "Unable to assign property Size. UDim2 expected, got string"))

-- 3D adornments. Defaults captured from a real client (studio-harness/ADORN1.txt)
-- rather than written from memory -- the selection blue is BrickColor "Bright
-- blue" converted and LineThickness is 0.15, both of which I would have guessed
-- wrong. Color3 and SurfaceColor3 differ in their LAST BITS on a client, so they
-- are pinned separately; collapsing them to one constant would look right and be
-- wrong.
local sb = Instance.new("SelectionBox")
print("sbox-color3 " .. tostring(sb.Color3 == Color3.new(0.050980392843484879, 0.4117647111415863, 0.67450982332229614)))
print("sbox-surfcolor3 " .. tostring(sb.SurfaceColor3 == Color3.new(0.050980396568775177, 0.41176474094390869, 0.67450982332229614)))
print("sbox-colors-differ " .. tostring(sb.Color3 ~= sb.SurfaceColor3))
print("sbox-linethickness " .. tostring(sb.LineThickness == 0.15000000596046448))
print("sbox-surftransp " .. tostring(sb.SurfaceTransparency == 1))
print("sbox-visible " .. tostring(sb.Visible == true))
print("sbox-adornee " .. tostring(sb.Adornee == nil))
local hl = Instance.new("Highlight")
print("hl-depthmode " .. tostring(hl.DepthMode == Enum.HighlightDepthMode.AlwaysOnTop))
print("hl-fill " .. tostring(hl.FillColor == Color3.new(1, 0, 0) and hl.FillTransparency == 0.5))
print("hl-outline " .. tostring(hl.OutlineColor == Color3.new(1, 1, 1) and hl.OutlineTransparency == 0))
-- *** Color AND SurfaceColor ARE PRESENT NOW. *** They were held absent on the
-- grounds that "this model has no BrickColor, and a substitute would be fiction
-- the caller cannot detect". The first half was true and the conclusion was
-- not: BasePart.BrickColor has the same problem and is served as a COMPUTED
-- view from the environment layer, so these are too -- and the values are
-- CAPTURED, not substituted. A client answers Bright blue for both.
-- Measured 2026-08-31 (probe BULKPROP1).
print("sbox-color " .. tostring(sb.Color.Name == "Bright blue"
    and sb.SurfaceColor.Name == "Bright blue"))

-- Workspace physics/streaming defaults, captured from a real client
-- (studio-harness/WORKSPACE1.txt). A sample stopped on workspace.Gravity.
print("ws-gravity " .. tostring(workspace.Gravity == 196.19999694824219))
print("ws-fallheight " .. tostring(workspace.FallenPartsDestroyHeight == -500))
print("ws-airdensity " .. tostring(workspace.AirDensity == 0.0012000000569969416))
print("ws-globalwind " .. tostring(workspace.GlobalWind == Vector3.new(0, 0, 0)))
print("ws-terrain " .. tostring(workspace.Terrain ~= nil and workspace.Terrain.ClassName == "Terrain"))

-- *** TAMPER TELLS: the host must NOT answer where a client refuses. ***
-- All three measured on a real client (studio-harness/TAMPER1.txt), and they are
-- three DIFFERENT cases -- which is exactly why they were measured rather than
-- inferred from the API dump's NotScriptable tag.
local part = Instance.new("Part")
-- (a) client ANSWERS this one, so the host must too. The dump flags it, and
--     removing it on the dump's word would have been a regression.
print("tamper-robloxlocked-answers " .. tostring(select(2, pcall(function() return part.RobloxLocked end)) == false))
-- (b) client says "not a valid member" -- the host used to answer false.
local okSand, errSand = pcall(function() return part.IsInSandbox end)
print("tamper-isinsandbox-absent " .. tostring(okSand == false and
    tostring(errSand):find("IsInSandbox is not a valid member", 1, true) ~= nil))
-- (c) client raises a CAPABILITY error, not a missing-member one, and the exact
--     text is distinguishable -- a tamper probe can tell the two apart.
local okUid, errUid = pcall(function() return part.UniqueId end)
print("tamper-uniqueid-capability " .. tostring(okUid == false and
    tostring(errUid) == "The current thread cannot read 'UniqueId' (lacking capability RobloxScript)"))
-- Sandboxed still answers; it was handled together with IsInSandbox and is not the same.
print("tamper-sandboxed-answers " .. tostring(part.Sandboxed == false))
-- StreamingMinRadius/TargetRadius are NotScriptable; a client refuses them and
-- the host used to answer 64/1024.
print("tamper-streamingmin-absent " .. tostring(not pcall(function() return workspace.StreamingMinRadius end)))

-- The WRITE side of the same members. Reading and writing must agree: leaving
-- the write path saying "Property is read only" for a member that does not exist
-- leaks a different tell from the same member. All measured (TAMPER2.txt).
local function werr(obj, name)
    local ok, e = pcall(function() obj[name] = false end)
    return ok and "<accepted>" or tostring(e)
end
local wp = Instance.new("Part")
print("tw-isinsandbox " .. tostring(werr(wp, "IsInSandbox")
    == 'IsInSandbox is not a valid member of Part "Part"'))
print("tw-predictionmode " .. tostring(werr(wp, "PredictionMode")
    == 'PredictionMode is not a valid member of Part "Part"'))
print("tw-uniqueid " .. tostring(werr(wp, "UniqueId")
    == "The current thread cannot write 'UniqueId' (lacking capability RobloxScript)"))
-- a client ACCEPTS this write even though the dump flags the member
print("tw-robloxlocked " .. tostring(werr(wp, "RobloxLocked") == "<accepted>"))
print("tw-sandboxed " .. tostring(werr(wp, "Sandboxed") == "<accepted>"))
-- ClassName type-checks BEFORE read-only, which is not obvious
print("tw-classname-type " .. tostring(werr(wp, "ClassName")
    == "Unable to assign property ClassName. string expected, got boolean"))
local okCn, eCn = pcall(function() wp.ClassName = "Frame" end)
print("tw-classname-readonly " .. tostring(okCn == false and
    tostring(eCn) == "Unable to assign property ClassName. Property is read only"))

-- Player. A sample stopped on CameraMaxZoomDistance; sweeping the class found 28
-- reachable properties missing. Defaults captured from a LIVE client player
-- (studio-harness/PLAYER1.txt) -- only the class-generic ones, never that
-- account's UserId/Name/User token.
local pl = game:GetService("Players").LocalPlayer
print("pl-maxzoom " .. tostring(pl.CameraMaxZoomDistance == 400))
print("pl-minzoom " .. tostring(pl.CameraMinZoomDistance == 0.5))
print("pl-cameramode " .. tostring(pl.CameraMode == Enum.CameraMode.Classic))
print("pl-agechecked " .. tostring(pl.AgeChecked == Enum.AgeCheckStatus.Unchecked))
print("pl-devcomputercam " .. tostring(pl.DevComputerCameraMode == Enum.DevComputerCameraMovementMode.UserChoice))
print("pl-frustum " .. tostring(pl.FrustumStreaming == Enum.FrustumStreamingMode.Default))
print("pl-healthdist " .. tostring(pl.HealthDisplayDistance == 100))
print("pl-neutral " .. tostring(pl.Neutral == true))
print("pl-localeid " .. tostring(pl.LocaleId == ""))
print("pl-team-nil " .. tostring(pl.Team == nil))
-- tracks this host's own identity rather than a captured account
print("pl-appearanceid " .. tostring(pl.CharacterAppearanceId == pl.UserId))
-- *** TeamColor IS PRESENT NOW. *** It was absent because the model has no
-- BrickColor type -- true, but BasePart.BrickColor has the same problem and is
-- served as a COMPUTED view from the environment layer instead. Player does the
-- same. Measured 2026-08-31 (probe PLAYER9): a real client's LocalPlayer with
-- no Team answers White, number 1.
--
-- It is looked up BY NAME, not by nearest colour: nearest(1,1,1) answers
-- "Institutional white", which shares the palette entry's colour with plain
-- "White" and wins the match. A colour lookup cannot separate two entries that
-- are the same colour.
print("pl-teamcolor " .. tostring(pl.TeamColor.Name == "White" and pl.TeamColor.Number == 1))
-- User STILL stays absent: it is an unmodelled datatype AND carries a
-- per-account token, which is exactly what must not be invented.
print("pl-user-absent " .. tostring(not pcall(function() return pl.User end)))

-- ENVIRONMENT DIGEST SURFACE. A v14.8 sample derives a key from these, so a
-- wrong character here is a wrong key -- the same failure mode as the Path2D
-- floats. All pinned against a real client (studio-harness/NUMFMT1.txt,
-- STORAGE1.txt, ENVDIGEST1.txt).
--
-- The formatting is split FOUR ways and a single formatter cannot serve it:
--   Vector2/UDim/UDim2/CFrame/Rect  %.9g
--   Color3/NumberRange              %g (6 digits)
--   Vector3                         Luau's NUMBER formatting (round-trip)
print("fmt-vector3 " .. tostring(tostring(Vector3.new(1/3, 0, 0)) == "0.3333333432674408, 0, 0"))
print("fmt-vector3-big " .. tostring(tostring(Vector3.new(1e10, 0, 0)) == "10000000000, 0, 0"))
-- a client prints "nan", never "-nan(ind)"
print("fmt-vector3-nan " .. tostring(tostring(Vector3.new(0/0, 0, 0)) == "nan, 0, 0"))
print("fmt-vector2 " .. tostring(tostring(Vector2.new(1/3, 0)) == "0.333333343, 0"))
print("fmt-color3 " .. tostring(tostring(Color3.new(1/3, 0.1, 1)) == "0.333333, 0.1, 1"))
print("fmt-numberrange " .. tostring(tostring(NumberRange.new(1/3, 1)) == "0.333333 1 "))
print("fmt-rect " .. tostring(tostring(Rect.new(1/3, 0, 1, 1)) == "0.333333343, 0, 1, 1"))
print("fmt-udim2 " .. tostring(tostring(UDim2.new(1/3, 7, 0.1, -3)) == "{0.333333343, 7}, {0.100000001, -3}"))
-- every datatype STORES float32, Rect included (it used to keep the double and
-- narrow only on read, so tostring and the property disagreed)
print("store-rect " .. tostring(string.format("%.17g", Rect.new(1/3,0,1,1).Min.X) == "0.3333333432674408"))
print("store-numberrange " .. tostring(string.format("%.17g", NumberRange.new(1/3,1).Min) == "0.3333333432674408"))
-- utf8.nfcnormalize RAISES on malformed input; it used to pass the bytes through
local okU, errU = pcall(function() return utf8.nfcnormalize(string.char(0xFF, 0xFE)) end)
print("utf8-invalid-raises " .. tostring(okU == false and
    tostring(errU):find("String contains invalid UTF-8", 1, true) ~= nil))
-- and still normalises correctly
print("utf8-nfc-composes " .. tostring(utf8.nfcnormalize("e" .. string.char(0xCC, 0x81)) == string.char(0xC3, 0xA9)))

-- DATATYPE EQUALITY IS COMPONENTWISE, NOT BY FORMATTED STRING (client-measured,
-- studio-harness/EQ1.txt). This host used to compare tostring output, so any two
-- values that PRINT the same compared equal. These two Color3s print identically
-- -- "0.0509804, 0.411765, 0.67451" both -- and a client still calls them
-- different, so the string form could never have separated them.
local ca = Color3.new(0.050980392843484879, 0.4117647111415863, 0.67450982332229614)
local cb = Color3.new(0.050980396568775177, 0.41176474094390869, 0.67450982332229614)
print("eq-prints-same " .. tostring(tostring(ca) == tostring(cb)))
print("eq-still-unequal " .. tostring(ca ~= cb))
-- and the pair this actually shows up on
local esb = Instance.new("SelectionBox")
print("eq-selectionbox " .. tostring(esb.Color3 ~= esb.SurfaceColor3))
-- equal WHEN the float32s coincide: 1/3 and 1/3+1e-9 narrow to the same float32
print("eq-narrows-equal " .. tostring(Vector3.new(1/3, 0, 0) == Vector3.new(1/3 + 1e-9, 0, 0)))
-- and unequal when they do not
print("eq-narrows-unequal " .. tostring(Vector2.new(1/3, 0) ~= Vector2.new(0.3333333, 0)))

-- TABLE ITERATION ORDER matches a real client (studio-harness/ITERORDER1.txt).
-- Not guaranteed by the language: Luau's array/hash split and hash function
-- decide it, and this host embeds its own Luau build. Pinned because a Luau
-- version bump would change it SILENTLY, and a guest loop that terminates on
-- "reached the entry I wanted" spins forever if the order moves -- no error, no
-- missing member, no wrong value. The orders below are deliberately the
-- non-obvious ones; a pure array would pass under any implementation.
local function iterOrder(t)
    local keys = {}
    for k in next, t do keys[#keys + 1] = tostring(k) end
    return table.concat(keys, ",")
end
print("iter-hash-abc " .. tostring(iterOrder({a = 1, b = 2, c = 3}) == "a,c,b"))
do
    local t = {}
    t.zulu = 1; t.alpha = 2; t.mike = 3; t.bravo = 4; t.yankee = 5
    print("iter-insertion " .. tostring(iterOrder(t) == "zulu,yankee,bravo,alpha,mike"))
end
print("iter-mixed " .. tostring(iterOrder({1, 2, 3, x = "a", y = "b", z = "c"}) == "1,2,3,y,x,z"))
do
    local t = {}
    for i = 1, 20 do t[i] = i end
    t.tail = "x"
    print("iter-array-then-hash " .. tostring(iterOrder(t):sub(-7) == "20,tail"))
end
