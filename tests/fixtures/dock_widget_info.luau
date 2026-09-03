-- DockWidgetPluginGuiInfo, pinned against a real client.
--
-- Captured 2026-08-30 (studio-harness DTYPE2/DTYPE3).
--
-- The unusual thing about this type: it STORES seven values and EXPOSES none.
-- A client refuses every member read even though the constructor obviously kept
-- them, because tostring prints them back. So tostring is the only observable
-- this type has, which makes its exact format load-bearing rather than
-- cosmetic -- anything inspecting one of these is reading that string.

local failures = 0
local function check(label, got, want)
    if got ~= want then
        failures += 1
        print(string.format("FAIL %s:\n  got  %s\n  want %s", label, tostring(got), tostring(want)))
    else
        print(string.format("ok   %s = %s", label, tostring(got)))
    end
end
local function errorOf(fn)
    local ok, err = pcall(fn)
    if ok then return "<did not raise>" end
    return (tostring(err):gsub("^%[?[^%]\n]*%]?:%d+:%s*", ""))
end

-- Defaults: dock state Right, everything else 0. Booleans print 0/1.
check("default", tostring(DockWidgetPluginGuiInfo.new()),
    "InitialDockState:Right InitialEnabled:0 InitialEnabledShouldOverrideRestore:0 " ..
    "FloatingXSize:0 FloatingYSize:0 MinWidth:0 MinHeight:0")

check("all seven arguments",
    tostring(DockWidgetPluginGuiInfo.new(Enum.InitialDockState.Left, true, true, 11, 22, 33, 44)),
    "InitialDockState:Left InitialEnabled:1 InitialEnabledShouldOverrideRestore:1 " ..
    "FloatingXSize:11 FloatingYSize:22 MinWidth:33 MinHeight:44")

-- A partial call is accepted; the rest default.
check("one argument",
    tostring(DockWidgetPluginGuiInfo.new(Enum.InitialDockState.Left)),
    "InitialDockState:Left InitialEnabled:0 InitialEnabledShouldOverrideRestore:0 " ..
    "FloatingXSize:0 FloatingYSize:0 MinWidth:0 MinHeight:0")

-- Sizes TRUNCATE TOWARD ZERO, in both directions.
check("truncation toward zero",
    tostring(DockWidgetPluginGuiInfo.new(Enum.InitialDockState.Float, true, true, -1.5, -2.6, 2.4, 2.6)),
    "InitialDockState:Float InitialEnabled:1 InitialEnabledShouldOverrideRestore:1 " ..
    "FloatingXSize:-1 FloatingYSize:-2 MinWidth:2 MinHeight:2")

-- *** OUT OF RANGE GOES TO INT32_MIN, NOT A MODULAR WRAP. *** 1e10 mod 2^32 is
-- 1410065408; a client prints -2147483648, which is the x86 float-to-int
-- "integer indefinite". The two differ, so this pins the right one.
check("out of range saturates to INT32_MIN",
    tostring(DockWidgetPluginGuiInfo.new(Enum.InitialDockState.Float, true, true, 1e10, 0.9, -0.9, 0)),
    "InitialDockState:Float InitialEnabled:1 InitialEnabledShouldOverrideRestore:1 " ..
    "FloatingXSize:-2147483648 FloatingYSize:0 MinWidth:0 MinHeight:0")

-- No members are readable, and the message is the QUOTED form for this type.
check("members are not readable",
    errorOf(function() return DockWidgetPluginGuiInfo.new().InitialDockState end),
    "'InitialDockState' is not a valid member of DockWidgetPluginGuiInfo")

-- Two bespoke constructor sentences, both bare, and note the trailing full stop
-- on the second one but not the first.
check("string dock state refused",
    errorOf(function() return DockWidgetPluginGuiInfo.new("Float", true, true, 1, 2, 3, 4) end),
    "DockWidgetPluginGuiInfo.new first argument expects InitialDockState input")
check("numeric boolean refused",
    errorOf(function() return DockWidgetPluginGuiInfo.new(Enum.InitialDockState.Float, 1, 0, 1, 2, 3, 4) end),
    "DockWidgetPluginGuiInfo.new second arg should be a boolean for InitialEnabled.")

-- Equality is componentwise.
local a = DockWidgetPluginGuiInfo.new(Enum.InitialDockState.Left, true, true, 11, 22, 33, 44)
local b = DockWidgetPluginGuiInfo.new(Enum.InitialDockState.Left, true, true, 11, 22, 33, 44)
check("identical values compare equal", a == b, true)
check("different values compare unequal", a == DockWidgetPluginGuiInfo.new(), false)

if failures == 0 then
    print("DOCK-WIDGET-INFO OK")
else
    print(string.format("DOCK-WIDGET-INFO FAILED (%d)", failures))
end
