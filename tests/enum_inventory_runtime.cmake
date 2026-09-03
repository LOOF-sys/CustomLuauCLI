# The enum inventory, measured against a live client rather than taken from the
# cached API dump -- because the dump is stale, and stale in three different
# ways at once.
#
# Captured 2026-09-03 through the Studio harness (probes ENUMCOUNT1, ENUMFIX1).
# A client's Enum:GetEnums() returns 629 names; the dump yields 623, and:
#
#   * six enums are absent from the dump entirely (AudioSampleFormat,
#     BranchStatus, MergeResolution, MergeStatus,
#     PromptCreatePlatformContentResult, ScrollState);
#   * SolidPrimitiveType was RENAMED upstream to BasicMeshPartShape, same
#     items -- and a client has no Enum.SolidPrimitiveType at all, so the old
#     name must RAISE rather than survive as an alias;
#   * SlimTranscoderStatus and TeleportMethod carry pre-change item lists. The
#     first was not merely extended: its names AND values changed.
#
# The corrections live in tools/gen_enum_table.py so that regenerating the
# header reproduces them instead of silently reverting to the dump. This test is
# what makes a revert visible.
#
# *** RE-MEASURE BEFORE TRUSTING ANY OF THIS. *** Roblox has already changed
# SlimTranscoderStatus once; these numbers describe one day's client.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/enums.lua"
"local out = {}
local function say(s) out[#out + 1] = \"EI| \" .. s end
say(\"total \" .. #Enum:GetEnums())
local function items(name)
    local ok, e = pcall(function() return Enum[name] end)
    if not ok then return \"ABSENT\" end
    local parts = {}
    for _, i in ipairs(e:GetEnumItems()) do
        parts[#parts + 1] = i.Name .. \"=\" .. i.Value
    end
    return table.concat(parts, \",\")
end
for _, n in ipairs({\"AudioSampleFormat\", \"BasicMeshPartShape\", \"BranchStatus\",
                    \"MergeResolution\", \"MergeStatus\", \"ScrollState\",
                    \"SlimTranscoderStatus\", \"TeleportMethod\",
                    \"SolidPrimitiveType\"}) do
    say(n .. \" \" .. items(n))
end
-- GetEnums must actually LIST the added ones, not merely resolve them
local listed = {}
for _, e in ipairs(Enum:GetEnums()) do listed[tostring(e)] = true end
say(\"listed \" .. tostring(listed[\"ScrollState\"] == true)
    .. tostring(listed[\"BasicMeshPartShape\"] == true)
    .. tostring(listed[\"SolidPrimitiveType\"] == nil))
print(table.concat(out, string.char(10)))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/enums.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()

set(all "${out}${err}")

string(REGEX MATCHALL "EI\\| " rows "${all}")
list(LENGTH rows row_count)
if(NOT row_count EQUAL 11)
    message(FATAL_ERROR
        "expected exactly 11 probe rows, got ${row_count} -- the script died "
        "early and the assertions below prove nothing:\n${all}")
endif()

foreach(expected
        "EI| total 629"
        "EI| AudioSampleFormat Int16=0,Float32=1"
        "EI| BasicMeshPartShape Capsule=5,Cone=6,RoundedBox=7"
        "EI| BranchStatus Draft=0,ReadyToMerge=1,Merged=2,Archived=3"
        "EI| MergeResolution None=0,UseSource=1,UseTarget=2,Manual=3"
        "EI| MergeStatus None=0,Loading=1,Merging=2"
        "EI| ScrollState Idle=0,Scrolling=1"
        "EI| SlimTranscoderStatus Unknown=0,Transcoding=1,Succeeded=2,Failed=3"
        "EI| TeleportMethod TeleportToSpawnByName=0,TeleportToPlaceInstance=1,TeleportToPrivateServer=2,TeleportPartyAsync=3,TeleportToVIPServer=4,TeleportToInstanceBack=5,TeleportUnknown=6,Teleport=7"
        # the retired name must be GONE, not aliased
        "EI| SolidPrimitiveType ABSENT"
        "EI| listed truetruetrue")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "the enum inventory no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
