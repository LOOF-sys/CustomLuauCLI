# NO Roblox userdata may leak Luau's raw "attempt to index X with 'k'" on a
# WRITE. This guards a whole bug CLASS, not two instances of it.
#
# A metatable with an __index and no __newindex looks complete until something
# writes to it, and then Luau's own message escapes -- naming an internal type
# and a shape no Roblox script would ever see. Found three times in one session
# (RBXScriptConnection, the Enums root, an enum type), and a static scan for
# "__index without a nearby __newindex" gave FALSE NEGATIVES on two more
# (RBXScriptSignal, Random) because the scan's window caught a neighbouring
# block's registration. Only executing the write finds them reliably, which is
# why this test exists rather than a lint.
#
# The assertion is deliberately negative and general: every type must produce a
# Roblox-shaped message, and none may contain "attempt to index". Adding a new
# datatype without a __newindex fails here immediately.
#
# The two accepted wordings, both measured against a real client 2026-08-30:
#
#     <key> is not a valid member of <Type>     -- almost everything
#     <key> cannot be assigned to               -- Vector3 ONLY, because it is a
#                                                  native vector rather than a
#                                                  boxed value (see
#                                                  assignment_wording)
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/leaks.lua"
"local function w(label, f)
  local ok, e = pcall(f)
  print(label .. \" || \" .. (ok and \"NO ERROR\" or (tostring(e):gsub(\"^.*:%d+: \", \"\"))))
end
local p = Instance.new(\"Part\")
p.Parent = workspace
w(\"Instance\",        function() p.NoSuchThing = 1 end)
w(\"RBXScriptSignal\", function() p.ChildAdded.NoSuch = 1 end)
w(\"RBXScriptConn\",   function() local c = p.ChildAdded:Connect(function() end) c.NoSuch = 1 end)
w(\"Enums\",           function() Enum.NoSuch = 1 end)
w(\"Enum\",            function() Enum.Axis.NoSuch = 1 end)
w(\"EnumItem\",        function() Enum.Axis.X.NoSuch = 1 end)
w(\"Random\",          function() local r = Random.new() r.NoSuch = 1 end)
w(\"Vector3\",         function() local v = Vector3.new() v.NoSuch = 1 end)
w(\"CFrame\",          function() local c = CFrame.new() c.NoSuch = 1 end)
w(\"TweenInfo\",       function() local t = TweenInfo.new(1) t.NoSuch = 1 end)
w(\"BrickColor\",      function() local b = BrickColor.new(\"Bright red\") b.NoSuch = 1 end)
w(\"Axes\",            function() local a = Axes.new(Enum.Axis.X) a.NoSuch = 1 end)
w(\"DateTime\",        function() local d = DateTime.fromUnixTimestamp(0) d.NoSuch = 1 end)
w(\"Font\",            function() local f = Font.new(\"rbxasset://x\") f.NoSuch = 1 end)
w(\"PhysicalProps\",   function() local x = PhysicalProperties.new(1,1,1) x.NoSuch = 1 end)
w(\"NumberSequence\",  function() local n = NumberSequence.new(0,1) n.NoSuch = 1 end)
p:Destroy()
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/leaks.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

# *** THE CLASS-WIDE ASSERTION. *** No type may leak Luau's own wording.
if(all MATCHES "attempt to index")
    message(FATAL_ERROR
        "a Roblox userdata leaked Luau's raw \"attempt to index\" on a WRITE -- "
        "its metatable is missing a __newindex.\n--- output ---\n${all}")
endif()

# ...and every row must actually have produced a Roblox-shaped refusal, so the
# check above cannot pass by the writes silently succeeding.
string(REGEX MATCHALL "\\|\\| [A-Za-z]+ (is not a valid member of|cannot be assigned to)" matched "${all}")
list(LENGTH matched matched_count)
if(matched_count LESS 16)
    message(FATAL_ERROR
        "only ${matched_count} of 16 types refused the write with a Roblox-shaped "
        "message; the rest either succeeded or answered something else, which "
        "would make the leak check above vacuous.\n--- output ---\n${all}")
endif()
