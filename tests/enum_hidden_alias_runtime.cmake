# Enum.KeyCode.Unknown is a HIDDEN ALIAS for Enum.KeyCode.None.
#
# A real client resolves the name but does not list it: GetEnumItems() returns
# 283 items on both sides and "Unknown" is in neither list. The API dump has no
# entry for it at all, which is why it was missing here -- and a sample in the
# corpus died on exactly this name with
# `Unknown is not a valid member of "Enum.KeyCode"`.
#
# Captured 2026-09-03 from a real client through the Studio harness, probe
# UNKNOWN1. The rows below are that client's, verbatim.
#
# *** THE NEGATIVES ARE THE POINT. *** An alias implemented as an extra ITEM
# would satisfy the first three rows and fail the rest: the count would move to
# 284 and GetEnumItems would list it. And the pattern does NOT generalise --
# Enum.UserInputType.Unknown RAISES on a client, measured in the same probe, so
# a fix that "completes the pattern" is wrong.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/alias.lua"
"local out = {}
local function say(s) out[#out + 1] = \"EA| \" .. s end
local function try(label, f)
    local ok, v = pcall(f)
    say(label .. \" = \" .. (ok and tostring(v) or (\"RAISED \" .. tostring(v))))
end
try(\"KeyCode.Unknown\", function() return Enum.KeyCode.Unknown end)
try(\"KeyCode.Unknown.Value\", function() return Enum.KeyCode.Unknown.Value end)
try(\"KeyCode.Unknown.Name\", function() return Enum.KeyCode.Unknown.Name end)
say(\"Unknown==None \" .. tostring(Enum.KeyCode.Unknown == Enum.KeyCode.None))
-- identity, not just equality: a table keyed by an EnumItem is looked up by RAW
-- identity, and a fresh box per lookup passes every value-level check and still
-- misses. That was the Luraph v15 root cause.
say(\"rawequal \" .. tostring(rawequal(Enum.KeyCode.Unknown, Enum.KeyCode.None)))
say(\"items \" .. #Enum.KeyCode:GetEnumItems())
local listed = false
for _, i in ipairs(Enum.KeyCode:GetEnumItems()) do
    if i.Name == \"Unknown\" then listed = true end
end
say(\"listed \" .. tostring(listed))
try(\"FromName Unknown\", function() return Enum.KeyCode:FromName(\"Unknown\") end)
try(\"FromName bogus\", function() return Enum.KeyCode:FromName(\"Nope\") end)
try(\"FromValue 0\", function() return Enum.KeyCode:FromValue(0) end)
-- the two negatives
try(\"KeyCode.Nonsense\", function() return Enum.KeyCode.Nonsense end)
try(\"UserInputType.Unknown\", function() return Enum.UserInputType.Unknown end)
-- a SECOND alias, same shape, different enum: the Gotham family was renamed
try(\"Font.GothamSemibold\", function() return Enum.Font.GothamSemibold end)
say(\"Font.GothamSemibold.Value \" .. tostring(Enum.Font.GothamSemibold.Value))
say(\"Font items \" .. #Enum.Font:GetEnumItems())
local fontListed = false
for _, i in ipairs(Enum.Font:GetEnumItems()) do
    if i.Name == \"GothamSemibold\" then fontListed = true end
end
say(\"Font.GothamSemibold listed \" .. tostring(fontListed))
try(\"Font FromName GothamSemibold\", function() return Enum.Font:FromName(\"GothamSemibold\") end)
print(table.concat(out, string.char(10)))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/alias.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()

set(all "${out}${err}")

string(REGEX MATCHALL "EA\| " rows "${all}")
list(LENGTH rows row_count)
if(NOT row_count EQUAL 17)
    message(FATAL_ERROR
        "expected exactly 17 probe rows, got ${row_count} -- the script died "
        "early and the assertions below prove nothing:\n${all}")
endif()

foreach(expected
        "EA| KeyCode.Unknown = Enum.KeyCode.None"
        "EA| KeyCode.Unknown.Value = 0"
        "EA| KeyCode.Unknown.Name = None"
        "EA| Unknown==None true"
        "EA| rawequal true"
        # the alias must NOT become a member
        "EA| items 283"
        "EA| listed false"
        "EA| FromName Unknown = Enum.KeyCode.None"
        "EA| FromName bogus = nil"
        "EA| FromValue 0 = Enum.KeyCode.None"
        # and an unknown name must still raise, with the client's wording
        "EA| KeyCode.Nonsense = RAISED Nonsense is not a valid member of \"Enum.KeyCode\""
        # this one is NOT an alias on a client -- do not generalise
        "EA| UserInputType.Unknown = RAISED Unknown is not a valid member of \"Enum.UserInputType\""
        # the Font alias, measured in the same way (probe FONTALIAS1)
        "EA| Font.GothamSemibold = Enum.Font.GothamMedium"
        "EA| Font.GothamSemibold.Value 18"
        "EA| Font items 53"
        "EA| Font.GothamSemibold listed false"
        "EA| Font FromName GothamSemibold = Enum.Font.GothamMedium")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "hidden enum aliases no longer match the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
