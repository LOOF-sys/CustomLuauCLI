# A MISSING instance-method argument has Roblox's own wording, not Luau's.
#
# Captured from a real Roblox client 2026-08-30 (Studio harness, probes INST1
# and ARGMISS1). A client counts the argument WITHOUT self and emits no
# "chunk:line:" prefix:
#
#     part:FindFirstChild()   Argument 1 missing or nil
#
# ...and the same for WaitForChild, IsA, FindFirstChildOfClass, GetService,
# GetAttribute and SetAttribute. This host answered Luau's
# "missing argument #2 to 'FindFirstChild' (string expected)" for five of the
# seven -- IsA and GetService already had the right wording, so the host was
# inconsistent with ITSELF as well as with a client, which is what made the gap
# easy to miss.
#
# Three neighbouring behaviours are pinned because each is a different rule and
# a single "tidy up the argument handling" change would break at least one:
#
#   * Instance.new() is a STATIC, not an instance method, and keeps Luau's
#     wording on a client too. It must NOT be converted.
#   * A present-but-wrong-type argument is generally ANSWERED, not refused:
#     part:IsA({}) is false, part:FindFirstChild(5) returns nil. Only a MISSING
#     argument is an error.
#   * SetAttribute("a") with the value OMITTED removes the attribute and raises
#     nothing. lua_isnil is false for a missing argument, so this used to fall
#     through and report "unsupported Roblox property value of type no value".
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/args.lua"
"local function e(label, f)
  local ok, err = pcall(f)
  print(\"AM \" .. label .. \" = \" .. (ok and \"OK\" or (tostring(err):gsub(\"^.*:%d+: \", \"\"))))
end
local p = Instance.new(\"Part\")
p.Parent = workspace
e(\"FindFirstChild()\", function() return p:FindFirstChild() end)
e(\"WaitForChild()\", function() return p:WaitForChild() end)
e(\"IsA()\", function() return p:IsA() end)
e(\"FindFirstChildOfClass()\", function() return p:FindFirstChildOfClass() end)
e(\"GetService()\", function() return game:GetService() end)
e(\"GetAttribute()\", function() return p:GetAttribute() end)
e(\"SetAttribute()\", function() return p:SetAttribute() end)
e(\"Instance.new()\", function() return Instance.new() end)
e(\"SetAttribute('a')\", function() return p:SetAttribute(\"a\") end)
e(\"FindFirstChild(5)\", function() return p:FindFirstChild(5) end)
e(\"IsA({})\", function() return p:IsA({}) end)
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/args.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # all seven instance methods share Roblox's wording, counted without self
        "AM FindFirstChild() = Argument 1 missing or nil"
        "AM WaitForChild() = Argument 1 missing or nil"
        "AM IsA() = Argument 1 missing or nil"
        "AM FindFirstChildOfClass() = Argument 1 missing or nil"
        "AM GetService() = Argument 1 missing or nil"
        "AM GetAttribute() = Argument 1 missing or nil"
        "AM SetAttribute() = Argument 1 missing or nil"
        # *** the static keeps Luau's wording -- do not "unify" this one ***
        "AM Instance.new() = missing argument #1 to 'new' (string expected)"
        # a missing VALUE removes the attribute rather than erroring
        "AM SetAttribute('a') = OK"
        # present-but-wrong-type is answered, not refused
        "AM FindFirstChild(5) = OK"
        "AM IsA({}) = OK")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "instance-method argument handling no longer matches the captured "
            "client:\n  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
