# *** THE DataModel IS NAMED AFTER THE PLACE, NOT "Game". ***
#
# This host answered the literal "Game" for game.Name, tostring(game) and
# game:GetFullName(), and quoted it in a member miss on game. A real client
# answers the PLACE's name. Captured 2026-08-30 (Studio harness, probes DMNAME1
# and INST1):
#
#     game.Name          = Place5
#     tostring(game)     = Place5
#     game:GetFullName() = Place5
#     game.NoSuchProp    = NoSuchProp is not a valid member of DataModel "Place5"
#
# "Game" is a string no client produces, so it was a tell on its own -- and it
# reached four separate surfaces from one literal. Nothing pinned any of them,
# which is why it survived; this test pins all four.
#
# The name VARIES with the place (two captures minutes apart read Place4 then
# Place5), so there is no single right literal and it is a flag, --placename.
# The default is Place1 -- Studio's name for a fresh unsaved place, i.e. a
# string a client really does produce.
#
# The DataModel is still left OUT of a descendant's path (Workspace.Part123,
# not Place5.Workspace.Part123), which the same capture confirms and which the
# fix must not change -- that is asserted in BOTH runs below, because making
# GetFullName follow the name is exactly the change that could break it.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/place.lua"
"local function tos(v) local ok,s = pcall(tostring,v) return ok and s or \"<raised>\" end
print(\"DM| name = [\" .. tos(game.Name) .. \"]\")
print(\"DM| tostring = [\" .. tos(game) .. \"]\")
print(\"DM| fullname = [\" .. tos(game:GetFullName()) .. \"]\")
local ok, err = pcall(function() return game.NoSuchProp end)
print(\"DM| miss = \" .. tostring(err):gsub(\"^.*:%d+: \",\"\"))
local p = Instance.new(\"Part\") p.Name = \"Part123\" p.Parent = workspace
print(\"DM| child = [\" .. tos(p:GetFullName()) .. \"]\")
")

# 1. the default
execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/place.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE d_out ERROR_VARIABLE d_err RESULT_VARIABLE d_res)
if(NOT d_res EQUAL 0)
    message(FATAL_ERROR "default run failed (${d_res}):\n${d_out}${d_err}")
endif()
set(d_all "${d_out}${d_err}")
foreach(expected
        "DM| name = [Place1]"
        "DM| tostring = [Place1]"
        "DM| fullname = [Place1]"
        "DM| miss = NoSuchProp is not a valid member of DataModel \"Place1\""
        # the DataModel stays OUT of a descendant's path
        "DM| child = [Workspace.Part123]")
    string(FIND "${d_all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "default place identity is wrong:\n  expected: ${expected}"
                            "\n--- output ---\n${d_all}")
    endif()
endforeach()
if(d_all MATCHES "Game")
    message(FATAL_ERROR "the literal \"Game\" is back:\n${d_all}")
endif()

# 2. --placename, which must reproduce the captured client exactly
execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService
            --placename Place5 "${WORK_DIR}/place.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE n_out ERROR_VARIABLE n_err RESULT_VARIABLE n_res)
if(NOT n_res EQUAL 0)
    message(FATAL_ERROR "--placename run failed (${n_res}):\n${n_out}${n_err}")
endif()
set(n_all "${n_out}${n_err}")
foreach(expected
        "DM| name = [Place5]"
        "DM| tostring = [Place5]"
        "DM| fullname = [Place5]"
        "DM| miss = NoSuchProp is not a valid member of DataModel \"Place5\""
        "DM| child = [Workspace.Part123]")
    string(FIND "${n_all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "--placename no longer matches the captured client:"
                            "\n  expected: ${expected}\n--- output ---\n${n_all}")
    endif()
endforeach()

# 3. a nameless place is refused rather than surfacing as DataModel ""
execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService --placename
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE m_out ERROR_VARIABLE m_err RESULT_VARIABLE m_res)
if(m_res EQUAL 0)
    message(FATAL_ERROR "--placename with no value should fail:\n${m_out}${m_err}")
endif()
if(NOT "${m_out}${m_err}" MATCHES "--placename expects a place name")
    message(FATAL_ERROR "wrong message for a missing value:\n${m_out}${m_err}")
endif()
