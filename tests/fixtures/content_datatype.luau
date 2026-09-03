-- Content, pinned against a real client.
--
-- Captured 2026-08-30 (studio-harness DTYPE1..DTYPE3, confirmed visible at
-- LocalScript level by LSPLAY2).
--
-- What was wrong: this host had a generic `Content.new` and NONE of the four
-- statics a client actually carries. That is a tamper tell in both directions
-- at once -- a probe that calls Content.fromUri finds nothing, and a probe that
-- checks Content.new is absent finds it present.

local failures = 0
local function check(label, got, want)
    if got ~= want then
        failures += 1
        print(string.format("FAIL %s: got %s want %s", label, tostring(got), tostring(want)))
    else
        print(string.format("ok   %s = %s", label, tostring(got)))
    end
end
local function errorOf(fn)
    local ok, err = pcall(fn)
    if ok then return "<did not raise>" end
    return (tostring(err):gsub("^%[?[^%]\n]*%]?:%d+:%s*", ""))
end

-- ------------------------------------------------------------- the table ----
-- *** new must NOT exist. *** This is the reverse-audit assertion: a member the
-- host wrongly ANSWERS is as much a tell as one it wrongly refuses.
check("Content.new is absent", Content.new, nil)
check("fromUri is a function", type(Content.fromUri), "function")
check("fromAssetId is a function", type(Content.fromAssetId), "function")
check("fromObject is a function", type(Content.fromObject), "function")
-- none is a VALUE, not a function.
check("none is a Content", typeof(Content.none), "Content")

-- ----------------------------------------------------------- construction ----
check("none tostring", tostring(Content.none), "Content{SourceType=None}")
check("none SourceType", tostring(Content.none.SourceType), "Enum.ContentSourceType.None")

local uri = Content.fromUri("rbxassetid://123")
check("fromUri tostring", tostring(uri), "Content{SourceType=Uri, Uri=rbxassetid://123}")
check("fromUri SourceType", tostring(uri.SourceType), "Enum.ContentSourceType.Uri")
check("fromUri Uri", uri.Uri, "rbxassetid://123")

-- *** An EMPTY uri collapses to None. *** Measured; it is not an empty Uri.
check("fromUri('') collapses to None", tostring(Content.fromUri("")),
    "Content{SourceType=None}")

-- A number is accepted and stringified.
check("fromUri(123)", tostring(Content.fromUri(123)),
    "Content{SourceType=Uri, Uri=123}")

check("fromAssetId(123)", tostring(Content.fromAssetId(123)),
    "Content{SourceType=Uri, Uri=rbxassetid://123}")
check("fromAssetId(0)", tostring(Content.fromAssetId(0)),
    "Content{SourceType=Uri, Uri=rbxassetid://0}")
-- Negatives are not refused.
check("fromAssetId(-5)", tostring(Content.fromAssetId(-5)),
    "Content{SourceType=Uri, Uri=rbxassetid://-5}")
-- A numeric STRING coerces, as it does for any number argument.
check("fromAssetId('12')", tostring(Content.fromAssetId("12")),
    "Content{SourceType=Uri, Uri=rbxassetid://12}")

-- ---------------------------------------------------------------- members ----
-- All three are READABLE on every Content. Uri and Object hold nil where they
-- do not apply, which is not the same as being absent: an absent member raises.
check("none.Uri is nil not an error", Content.none.Uri, nil)
check("none.Object is nil not an error", Content.none.Object, nil)
check("fromUri Object is nil", uri.Object, nil)
-- ... and an absent member DOES raise. Unquoted for this type; RotationCurveKey
-- quotes it on the same client.
check("absent member raises unquoted", errorOf(function() return Content.none.Value end),
    "Value is not a valid member of Content")

-- --------------------------------------------------------------- equality ----
-- Componentwise, so two routes to the same Uri agree.
check("none == none", Content.none == Content.none, true)
check("fromAssetId == equivalent fromUri",
    Content.fromAssetId(123) == Content.fromUri("rbxassetid://123"), true)
check("none ~= a uri", Content.none == uri, false)

-- ----------------------------------------------------------- error wording ----
-- The arity failures are BARE sentences; a bad argument TYPE keeps the
-- positioned luaL wording. Both measured, and they are not the same shape.
check("fromUri() arity", errorOf(function() return Content.fromUri() end),
    "Invalid number of arguments.")
check("fromUri(a,b) arity", errorOf(function() return Content.fromUri("a", "b") end),
    "Invalid number of arguments.")
check("fromAssetId() arity", errorOf(function() return Content.fromAssetId() end),
    "Invalid number of arguments.")
check("fromAssetId non-numeric",
    errorOf(function() return Content.fromAssetId("abc") end),
    "invalid argument #1 to 'fromAssetId' (number expected, got string)")
check("fromObject(nil)", errorOf(function() return Content.fromObject(nil) end),
    "Expected Object, got nil.")
check("fromObject(Instance)",
    errorOf(function() return Content.fromObject(Instance.new("Part")) end),
    "invalid argument #1 to 'fromObject' (Object expected, got Instance)")

if failures == 0 then
    print("CONTENT OK")
else
    print(string.format("CONTENT FAILED (%d)", failures))
end
