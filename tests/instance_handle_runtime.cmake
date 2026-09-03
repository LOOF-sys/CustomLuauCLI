# InstanceHandle, and the wording of Random's argument errors.
#
# InstanceHandle was a MISSING GLOBAL, so a sample reading it got "attempt to
# index nil with 'new'" instead of the sentence a client gives. Captured
# 2026-08-30 (Studio harness, probe IHANDLE1); all sixteen rows matched.
#
# Three details here would be wrong if written from intuition:
#
#   * The two constructor refusals use DIFFERENT VERBS. "InstanceHandle.new
#     REQUIRES an Instance argument" when the argument is absent, "...EXPECTS an
#     Instance argument" when it is the wrong type. One sentence for both would
#     be wrong half the time.
#
#   * __eq compares the WRAPPED INSTANCE, not the handle. Two handles built
#     separately from one part are equal, while a handle and its own part are
#     NOT. Comparing boxes by identity would get both backwards.
#
#   * The handle keeps its instance alive: h:Get() still answers after
#     part:Destroy(). A weak reference would answer nil.
#
# The Random half is a wording rule with an exception. Its methods report
# argument errors WITHOUT the "to '<function>'" clause luaL adds:
#
#     r:NextInteger()          missing argument #2 (number expected)
#     r:NextInteger("a","b")   invalid argument #2 (number expected, got string)
#
# ...but the CONSTRUCTOR keeps it -- Random.new("x") is "invalid argument #1 to
# 'new' (number expected, got string)" -- so the clause is dropped per member,
# not per type, and both directions are asserted. Measured (probe RNDARG1).
#
# Random.NextInteger() is also asserted: the methods live on the instance
# metatable, so the library table has only `new` and this is a nil call on a
# client too.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/ih.lua"
"local function e(label, f)
  local ok, r = pcall(f)
  print(string.format(\"IH| %-30s %s\", label,
    ok and (\"OK [\" .. tostring(r) .. \"] typeof=\" .. typeof(r))
       or (tostring(r):gsub(\"^.-:%d+: \", \"\"))))
end
local part = Instance.new(\"Part\") part.Name = \"Probe\" part.Parent = workspace
local h = InstanceHandle.new(part)
print(\"IH| typeof = \" .. typeof(h))
print(\"IH| tostring = \" .. tostring(h))
e(\"h:Get()\", function() return h:Get() end)
e(\"rawequal\", function() return rawequal(h:Get(), part) end)
e(\"h == part\", function() return h == part end)
e(\"h == new(part)\", function() return h == InstanceHandle.new(part) end)
e(\"h.NoSuchMember\", function() return h.NoSuchMember end)
e(\"write h.Get\", function() h.Get = 1 end)
e(\"new()\", function() return InstanceHandle.new() end)
e(\"new(5)\", function() return InstanceHandle.new(5) end)
e(\"new(part, 2)\", function() return InstanceHandle.new(part, 2) end)
part:Destroy()
e(\"Get after Destroy\", function() return h:Get() end)
-- the Random argument wording, which drops the function name
local r = Random.new(1)
e(\"NextInteger()\", function() return r:NextInteger() end)
e(\"NextInteger(1)\", function() return r:NextInteger(1) end)
e(\"NextInteger(a,b)\", function() return r:NextInteger(\"a\",\"b\") end)
e(\"NextNumber(1,x)\", function() return r:NextNumber(1,\"x\") end)
-- ...but the CONSTRUCTOR still names itself
e(\"Random.new(x)\", function() return Random.new(\"x\") end)
e(\"Random.NextInteger\", function() return Random.NextInteger() end)
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox local "StarterPlayer.StarterPlayerScripts"
            "${WORK_DIR}/ih.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        "IH| typeof = InstanceHandle"
        # a handle prints as its instance's NAME
        "IH| tostring = Probe"
        "IH| h:Get()                        OK [Probe] typeof=Instance"
        "IH| rawequal                       OK [true] typeof=boolean"
        # a handle is NOT its instance...
        "IH| h == part                      OK [false] typeof=boolean"
        # ...but two handles on one instance ARE equal
        "IH| h == new(part)                 OK [true] typeof=boolean"
        "IH| h.NoSuchMember                 NoSuchMember is not a valid member of InstanceHandle"
        # a WRITE to a member that reads fine is refused as "not a valid member"
        "IH| write h.Get                    Get is not a valid member of InstanceHandle"
        # *** two different verbs ***
        "IH| new()                          InstanceHandle.new requires an Instance argument"
        "IH| new(5)                         InstanceHandle.new expects an Instance argument"
        # an extra argument is ignored, not refused
        "IH| new(part, 2)                   OK [Probe] typeof=InstanceHandle"
        # the handle keeps the instance alive
        "IH| Get after Destroy              OK [Probe] typeof=Instance"
        # Random: methods drop the "to '<function>'" clause...
        "IH| NextInteger()                  missing argument #2 (number expected)"
        "IH| NextInteger(1)                 missing argument #3 (number expected)"
        "IH| NextInteger(a,b)               invalid argument #2 (number expected, got string)"
        "IH| NextNumber(1,x)                invalid argument #3 (number expected, got string)"
        # ...and the constructor keeps it
        "IH| Random.new(x)                  invalid argument #1 to 'new' (number expected, got string)"
        # the library table carries only `new`
        "IH| Random.NextInteger             attempt to call a nil value")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "InstanceHandle / Random wording no longer matches the captured client:"
            "\n  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
