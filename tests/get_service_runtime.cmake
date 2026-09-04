# GetService has FOUR outcomes, and this host used to have two.
#
# All measured through the studio harness (probes SVC1-SVC4, 2026-09-03, each
# with controls that discriminate -- a real service and a bogus name either
# side):
#
#   a real service                 the service
#   a settings singleton           RAISES "Invalid parent for Service. X cannot
#                                  be parented to Place1 ." -- note the space
#                                  before the full stop, which is what an empty
#                                  parent path leaves behind. SVC4 pinned the
#                                  length (73 for RenderSettings) and the last
#                                  two bytes (32 then 46) so the spacing cannot
#                                  drift unnoticed.
#   a KNOWN CLASS that is not a    nil. Seven creatable ones and three abstract
#     service                      ones (Instance, BasePart, GuiObject) all
#                                  answer nil rather than raising.
#   a name Roblox does not know    RAISES "'X' is not a valid Service name"
#
# This host raised for every non-service, collapsing two of the four into an
# error. That is not academic: three corpus samples ask for RenderSettings,
# NetworkSettings and UserGameSettings, all of the RAISING kind, and this host
# handed back a working service instead.
#
# A NON-STRING is stringified rather than refused -- luaL_checkstring raised a
# Luau argument error where a client reports '{}' or 'true' through the
# ordinary Service-name message.
#
# AvatarSettings is the one name the dump-derived services() table lists that a
# client does not actually serve; it answers nil. Others may be wrong the same
# way and simply have not been measured.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/gs.lua"
"local out = {}
local function say(s) out[#out + 1] = \"GS| \" .. s end
local function try(label, f)
    local ok, v = pcall(f)
    say(label .. \" = \" .. (ok and (v == nil and \"nil\" or tostring(v))
                                or (\"RAISED \" .. tostring(v))))
end
local function svc(n) return function() local s = game:GetService(n)
    return s and s.ClassName or nil end end
for _, n in ipairs({\"Workspace\", \"Lighting\", \"HttpService\", \"Players\"}) do
    try(\"real \" .. n, svc(n))
end
for _, n in ipairs({\"DebugSettings\", \"GameSettings\", \"LuaSettings\", \"NetworkSettings\",
                    \"PhysicsSettings\", \"RenderSettings\", \"SlimDebugSettings\",
                    \"Studio\", \"UserGameSettings\"}) do
    try(\"settings \" .. n, svc(n))
end
try(\"dump-says-service AvatarSettings\", svc(\"AvatarSettings\"))
for _, n in ipairs({\"Part\", \"Folder\", \"Model\", \"Humanoid\", \"TextLabel\",
                    \"Accessory\", \"BindableEvent\"}) do
    try(\"known \" .. n, svc(n))
end
for _, n in ipairs({\"Instance\", \"BasePart\", \"GuiObject\"}) do
    try(\"abstract \" .. n, svc(n))
end
for _, n in ipairs({\"NotAService\", \"zzz\", \"Part2\"}) do
    try(\"unknown \" .. n, svc(n))
end
try(\"arg nil\", function() return game:GetService(nil) end)
try(\"arg none\", function() return game:GetService() end)
try(\"arg number\", function() return game:GetService(5) end)
try(\"arg bool\", function() return game:GetService(true) end)
try(\"arg table\", function() return game:GetService({}) end)
print(table.concat(out, string.char(10)))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/gs.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()

set(all "${out}${err}")

string(REGEX MATCHALL "GS\\| " rows "${all}")
list(LENGTH rows row_count)
if(NOT row_count EQUAL 32)
    message(FATAL_ERROR
        "expected exactly 32 probe rows, got ${row_count} -- the script died "
        "early and the assertions below prove nothing:\n${all}")
endif()

foreach(expected
        "GS| real Workspace = Workspace"
        "GS| real Lighting = Lighting"
        "GS| real HttpService = HttpService"
        "GS| real Players = Players"
        # the settings singletons, verbatim including the space before the stop
        "GS| settings DebugSettings = RAISED Invalid parent for Service. DebugSettings cannot be parented to Place1 ."
        "GS| settings GameSettings = RAISED Invalid parent for Service. GameSettings cannot be parented to Place1 ."
        "GS| settings LuaSettings = RAISED Invalid parent for Service. LuaSettings cannot be parented to Place1 ."
        "GS| settings NetworkSettings = RAISED Invalid parent for Service. NetworkSettings cannot be parented to Place1 ."
        "GS| settings PhysicsSettings = RAISED Invalid parent for Service. PhysicsSettings cannot be parented to Place1 ."
        "GS| settings RenderSettings = RAISED Invalid parent for Service. RenderSettings cannot be parented to Place1 ."
        "GS| settings SlimDebugSettings = RAISED Invalid parent for Service. SlimDebugSettings cannot be parented to Place1 ."
        "GS| settings Studio = RAISED Invalid parent for Service. Studio cannot be parented to Place1 ."
        "GS| settings UserGameSettings = RAISED Invalid parent for Service. UserGameSettings cannot be parented to Place1 ."
        # listed as a service by the dump, not served by a client
        "GS| dump-says-service AvatarSettings = nil"
        # known classes answer nil, they do NOT raise
        "GS| known Part = nil"
        "GS| known Folder = nil"
        "GS| known Model = nil"
        "GS| known Humanoid = nil"
        "GS| known TextLabel = nil"
        "GS| known Accessory = nil"
        "GS| known BindableEvent = nil"
        # including the abstract ones, which are never creatable
        "GS| abstract Instance = nil"
        "GS| abstract BasePart = nil"
        "GS| abstract GuiObject = nil"
        # only an unknown NAME raises the Service-name error
        "GS| unknown NotAService = RAISED 'NotAService' is not a valid Service name"
        "GS| unknown zzz = RAISED 'zzz' is not a valid Service name"
        "GS| unknown Part2 = RAISED 'Part2' is not a valid Service name"
        # arguments: nil is an arity error, everything else is stringified
        "GS| arg nil = RAISED Argument 1 missing or nil"
        "GS| arg none = RAISED Argument 1 missing or nil"
        "GS| arg number = RAISED '5' is not a valid Service name"
        "GS| arg bool = RAISED 'true' is not a valid Service name"
        "GS| arg table = RAISED '{}' is not a valid Service name")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "GetService no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
