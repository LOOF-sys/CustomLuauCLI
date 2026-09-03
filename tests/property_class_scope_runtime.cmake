# *** A SHARED BLOCK IS NOT A SHARED PROPERTY SET. ***
#
# Three places in the model handed a UNION of properties to a GROUP of classes
# that only share a BASE. The widened property reverse audit (603,088 reads
# across 372 classes -- the previous one covered 23) found 42 members that
# answered where a real client refuses:
#
#   * ten layout properties given to all six layout-ish classes. UIFlexItem is
#     not a layout at all -- the dump gives it FlexMode, GrowRatio, ShrinkRatio
#     and ItemLineAlignment -- yet it answered FillDirection, Padding,
#     SortOrder, both alignments, both flexes, Wraps and AbsoluteContentSize.
#   * five constraint properties given to all three UIConstraint subclasses, so
#     UIAspectRatioConstraint answered MinSize/MaxSize and both text sizes.
#   * BrickColor served to ANY class with a Color3-typed Color property. Only
#     BasePart declares BrickColor; PointLight, SpotLight, SurfaceLight and
#     UIStroke all answered one.
#   * Disabled given to every LuaSourceContainer, but it is declared on
#     BaseScript -- and ModuleScript reaches LuaSourceContainer WITHOUT going
#     through BaseScript, so a ModuleScript is not a script that can be
#     disabled.
#
# None of it was reachable by the old audits: they covered 23 classes and these
# were not among them. A leak is invisible to an audit that never instantiates
# the class.
#
# BOTH HALVES ARE ASSERTED. Narrowing a group is exactly the change that
# silently removes a member the class really has, so every property removed
# here is re-asserted PRESENT on the class that owns it -- Part keeps
# BrickColor, UIListLayout keeps all ten, Script keeps Disabled.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/propscope.lua"
"local bad = 0
do local o = Instance.new(\"UIFlexItem\")
  for _, n in ipairs({\"AbsoluteContentSize\", \"FillDirection\", \"HorizontalAlignment\", \"HorizontalFlex\", \"Padding\", \"SortOrder\", \"VerticalAlignment\", \"VerticalFlex\", \"Wraps\"}) do
    local ok = pcall(function() return o[n] end)
    if ok then bad = bad + 1
      print(\"PS| LEAK UIFlexItem.\" .. n) end
  end end
do local o = Instance.new(\"UIGridLayout\")
  for _, n in ipairs({\"HorizontalFlex\", \"VerticalFlex\", \"Wraps\", \"Padding\", \"ItemLineAlignment\"}) do
    local ok = pcall(function() return o[n] end)
    if ok then bad = bad + 1
      print(\"PS| LEAK UIGridLayout.\" .. n) end
  end end
do local o = Instance.new(\"UIPageLayout\")
  for _, n in ipairs({\"HorizontalFlex\", \"VerticalFlex\", \"Wraps\", \"ItemLineAlignment\"}) do
    local ok = pcall(function() return o[n] end)
    if ok then bad = bad + 1
      print(\"PS| LEAK UIPageLayout.\" .. n) end
  end end
do local o = Instance.new(\"UITableLayout\")
  for _, n in ipairs({\"HorizontalFlex\", \"VerticalFlex\", \"Wraps\", \"ItemLineAlignment\"}) do
    local ok = pcall(function() return o[n] end)
    if ok then bad = bad + 1
      print(\"PS| LEAK UITableLayout.\" .. n) end
  end end
do local o = Instance.new(\"UISizeConstraint\")
  for _, n in ipairs({\"AspectRatio\", \"MaxTextSize\", \"MinTextSize\"}) do
    local ok = pcall(function() return o[n] end)
    if ok then bad = bad + 1
      print(\"PS| LEAK UISizeConstraint.\" .. n) end
  end end
do local o = Instance.new(\"UITextSizeConstraint\")
  for _, n in ipairs({\"AspectRatio\", \"MaxSize\", \"MinSize\"}) do
    local ok = pcall(function() return o[n] end)
    if ok then bad = bad + 1
      print(\"PS| LEAK UITextSizeConstraint.\" .. n) end
  end end
do local o = Instance.new(\"UIAspectRatioConstraint\")
  for _, n in ipairs({\"MaxSize\", \"MinSize\", \"MaxTextSize\", \"MinTextSize\"}) do
    local ok = pcall(function() return o[n] end)
    if ok then bad = bad + 1
      print(\"PS| LEAK UIAspectRatioConstraint.\" .. n) end
  end end
do local o = Instance.new(\"PointLight\")
  for _, n in ipairs({\"BrickColor\", \"brickColor\"}) do
    local ok = pcall(function() return o[n] end)
    if ok then bad = bad + 1
      print(\"PS| LEAK PointLight.\" .. n) end
  end end
do local o = Instance.new(\"SpotLight\")
  for _, n in ipairs({\"BrickColor\", \"brickColor\"}) do
    local ok = pcall(function() return o[n] end)
    if ok then bad = bad + 1
      print(\"PS| LEAK SpotLight.\" .. n) end
  end end
do local o = Instance.new(\"SurfaceLight\")
  for _, n in ipairs({\"BrickColor\", \"brickColor\"}) do
    local ok = pcall(function() return o[n] end)
    if ok then bad = bad + 1
      print(\"PS| LEAK SurfaceLight.\" .. n) end
  end end
do local o = Instance.new(\"UIStroke\")
  for _, n in ipairs({\"BrickColor\", \"brickColor\"}) do
    local ok = pcall(function() return o[n] end)
    if ok then bad = bad + 1
      print(\"PS| LEAK UIStroke.\" .. n) end
  end end
do local o = Instance.new(\"ModuleScript\")
  for _, n in ipairs({\"Disabled\"}) do
    local ok = pcall(function() return o[n] end)
    if ok then bad = bad + 1
      print(\"PS| LEAK ModuleScript.\" .. n) end
  end end
do local o = Instance.new(\"UIFlexItem\")
  for _, n in ipairs({\"ItemLineAlignment\"}) do
    local ok, v = pcall(function() return o[n] end)
    if not ok or v == nil then bad = bad + 1
      print(\"PS| MISSING UIFlexItem.\" .. n) end
  end end
do local o = Instance.new(\"UIListLayout\")
  for _, n in ipairs({\"AbsoluteContentSize\", \"FillDirection\", \"HorizontalAlignment\", \"HorizontalFlex\", \"ItemLineAlignment\", \"Padding\", \"SortOrder\", \"VerticalAlignment\", \"VerticalFlex\", \"Wraps\"}) do
    local ok, v = pcall(function() return o[n] end)
    if not ok or v == nil then bad = bad + 1
      print(\"PS| MISSING UIListLayout.\" .. n) end
  end end
do local o = Instance.new(\"UIGridLayout\")
  for _, n in ipairs({\"AbsoluteContentSize\", \"FillDirection\", \"SortOrder\", \"HorizontalAlignment\", \"VerticalAlignment\"}) do
    local ok, v = pcall(function() return o[n] end)
    if not ok or v == nil then bad = bad + 1
      print(\"PS| MISSING UIGridLayout.\" .. n) end
  end end
do local o = Instance.new(\"UIPageLayout\")
  for _, n in ipairs({\"Padding\", \"EasingStyle\", \"FillDirection\"}) do
    local ok, v = pcall(function() return o[n] end)
    if not ok or v == nil then bad = bad + 1
      print(\"PS| MISSING UIPageLayout.\" .. n) end
  end end
do local o = Instance.new(\"UITableLayout\")
  for _, n in ipairs({\"Padding\", \"FillDirection\"}) do
    local ok, v = pcall(function() return o[n] end)
    if not ok or v == nil then bad = bad + 1
      print(\"PS| MISSING UITableLayout.\" .. n) end
  end end
do local o = Instance.new(\"UISizeConstraint\")
  for _, n in ipairs({\"MinSize\", \"MaxSize\"}) do
    local ok, v = pcall(function() return o[n] end)
    if not ok or v == nil then bad = bad + 1
      print(\"PS| MISSING UISizeConstraint.\" .. n) end
  end end
do local o = Instance.new(\"UITextSizeConstraint\")
  for _, n in ipairs({\"MinTextSize\", \"MaxTextSize\"}) do
    local ok, v = pcall(function() return o[n] end)
    if not ok or v == nil then bad = bad + 1
      print(\"PS| MISSING UITextSizeConstraint.\" .. n) end
  end end
do local o = Instance.new(\"UIAspectRatioConstraint\")
  for _, n in ipairs({\"AspectRatio\"}) do
    local ok, v = pcall(function() return o[n] end)
    if not ok or v == nil then bad = bad + 1
      print(\"PS| MISSING UIAspectRatioConstraint.\" .. n) end
  end end
do local o = Instance.new(\"Part\")
  for _, n in ipairs({\"BrickColor\", \"brickColor\"}) do
    local ok, v = pcall(function() return o[n] end)
    if not ok or v == nil then bad = bad + 1
      print(\"PS| MISSING Part.\" .. n) end
  end end
do local o = Instance.new(\"SpawnLocation\")
  for _, n in ipairs({\"BrickColor\"}) do
    local ok, v = pcall(function() return o[n] end)
    if not ok or v == nil then bad = bad + 1
      print(\"PS| MISSING SpawnLocation.\" .. n) end
  end end
do local o = Instance.new(\"Script\")
  for _, n in ipairs({\"Disabled\"}) do
    local ok, v = pcall(function() return o[n] end)
    if not ok or v == nil then bad = bad + 1
      print(\"PS| MISSING Script.\" .. n) end
  end end
do local o = Instance.new(\"LocalScript\")
  for _, n in ipairs({\"Disabled\"}) do
    local ok, v = pcall(function() return o[n] end)
    if not ok or v == nil then bad = bad + 1
      print(\"PS| MISSING LocalScript.\" .. n) end
  end end
print(\"PS| wrong = \" .. tostring(bad))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/propscope.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

if(NOT all MATCHES "PS\\| wrong = 0")
    message(FATAL_ERROR
        "property class-scoping no longer matches the dump:\n${all}")
endif()
