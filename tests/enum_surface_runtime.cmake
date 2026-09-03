# The Enum surface, captured from a real Roblox client 2026-08-30 (Studio
# harness, probe ENUM1). Samples index Enum.X.Y constantly and anti-tamper code
# reads the error text when it guesses wrong.
#
# Twenty-four of twenty-six rows already matched. The two that did not were both
# a MISSING __newindex, so the write fell through to Luau's raw
# "attempt to index Enums with 'Axis'" -- which names no Roblox type at all.
#
# The rule those two establish is the interesting part, and it is asserted from
# both sides because it is asymmetric:
#
#   a READ  quotes the full PATH   NoSuchItem is not a valid member of "Enum.Axis"
#   a WRITE names the TYPE         Axis is not a valid member of Enums
#                                  X is not a valid member of Enum
#
# So the same failed lookup produces a different string depending on direction,
# and the three levels (Enums / Enum / EnumItem) name themselves rather than the
# path. EnumItem already had a __newindex and was already correct, which is why
# only two of the three levels were wrong -- and why a "make the enum levels
# consistent" change would break the one that was right.
#
# Enum methods use LUAU's argument wording, not Roblox's "Argument 1 missing or
# nil" that instance methods use -- see instance_method_arguments. Asserted here
# so the two are not unified.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/enums.lua"
"local function tos(v) local ok,s = pcall(tostring,v) return ok and s or \"<raised>\" end
local function e(label, f)
  local ok, r = pcall(f)
  print(\"EN \" .. label .. \" = \" .. (ok and (\"OK \" .. tos(r)) or (tostring(r):gsub(\"^.*:%d+: \", \"\"))))
end
print(\"EN typeof-Enum = \" .. typeof(Enum))
print(\"EN typeof-EnumType = \" .. typeof(Enum.Axis))
print(\"EN typeof-EnumItem = \" .. typeof(Enum.Axis.X))
print(\"EN tostring-Enum = \" .. tos(Enum))
print(\"EN tostring-EnumType = \" .. tos(Enum.Axis))
print(\"EN tostring-EnumItem = \" .. tos(Enum.Axis.X))
print(\"EN item-fields = \" .. tos(Enum.Axis.X.Name) .. \" \" .. tos(Enum.Axis.X.Value) .. \" \" .. tos(Enum.Axis.X.EnumType))
e(\"read-Enums\", function() return Enum.NoSuchEnum end)
e(\"read-EnumType\", function() return Enum.Axis.NoSuchItem end)
e(\"read-EnumItem\", function() return Enum.Axis.X.NoSuchMember end)
e(\"FromValue-99\", function() return Enum.Axis:FromValue(99) end)
e(\"FromName-Nope\", function() return Enum.Axis:FromName(\"Nope\") end)
e(\"FromValue-missing\", function() return Enum.Axis:FromValue() end)
e(\"write-Enums\", function() Enum.Axis = 1 end)
e(\"write-EnumType\", function() Enum.Axis.X = 1 end)
e(\"write-EnumItem\", function() Enum.Axis.X.Value = 5 end)
e(\"compare\", function() return Enum.Axis.X < Enum.Axis.Y end)
e(\"concat\", function() return Enum.Axis.X .. \"\" end)
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/enums.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # three levels, three type names -- none of them the enum's own name
        "EN typeof-Enum = Enums"
        "EN typeof-EnumType = Enum"
        "EN typeof-EnumItem = EnumItem"
        "EN tostring-Enum = Enums"
        "EN tostring-EnumType = Axis"
        "EN tostring-EnumItem = Enum.Axis.X"
        "EN item-fields = X 0 Axis"
        # READS quote the full path
        "EN read-Enums = NoSuchEnum is not a valid member of \"Enum\""
        "EN read-EnumType = NoSuchItem is not a valid member of \"Enum.Axis\""
        "EN read-EnumItem = NoSuchMember is not a valid member of \"Enum.Axis.X\""
        # a failed conversion answers nil rather than raising
        "EN FromValue-99 = OK nil"
        "EN FromName-Nope = OK nil"
        # *** enum methods keep LUAU's argument wording, unlike instance methods ***
        "EN FromValue-missing = missing argument #2 to 'FromValue' (number expected)"
        # WRITES name the type, not the path -- these two had no __newindex
        "EN write-Enums = Axis is not a valid member of Enums"
        "EN write-EnumType = X is not a valid member of Enum"
        "EN write-EnumItem = Value is not a valid member of EnumItem"
        # ordering and concatenation are refused by Luau itself
        "EN compare = attempt to compare EnumItem < EnumItem"
        "EN concat = attempt to concatenate EnumItem with string")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "Enum surface no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
