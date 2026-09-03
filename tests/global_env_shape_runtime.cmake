# *** THE GLOBAL TABLE ENUMERATES ALMOST NOTHING, AND THAT IS CORRECT. ***
#
# `for k in pairs(getfenv(0))` yields THREE names here -- _G, script, shared --
# while twenty-three other globals are readable through the same table. That
# looks like a bug, and it is not: a real client does the same thing. Measured
# 2026-08-31 (Studio harness, probe GENV1), which walked FOUR:
#
#     _G, plugin, script, shared
#
# The only difference is `plugin`, which exists in Studio's plugin context and
# not in a game script -- it is correctly nil here. Every other detail matches:
#
#     getmetatable(getfenv(0))          "The metatable is locked"   (both)
#     rawequal(getfenv(0), _G)          false                       (both)
#     pairs(_G) count                   0                           (both)
#     rawequal(getfenv(0), getfenv(1))  true                        (both)
#
# This is pinned precisely BECAUSE it looks wrong. Walking the global table is a
# common obfuscator idiom, so the temptation to "fix" the count by making the
# globals enumerable is real -- and doing it would introduce the very tell this
# test exists to prevent. The environment is a locked table serving its names
# through __index, on a client as much as here.
#
# Recorded as a NEGATIVE result: the audit that produced it found no defect.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/genv.lua"
"local env = getfenv(0)
local names = {}
for k in pairs(env) do names[#names+1] = tostring(k) end
table.sort(names)
print(\"GE| walk = \" .. #names .. \"  [\" .. table.concat(names, \", \") .. \"]\")
print(\"GE| metatable = \" .. tostring(getmetatable(env)))
print(\"GE| rawequalG = \" .. tostring(rawequal(env, _G)))
local g = 0
pcall(function() for _ in pairs(_G) do g = g + 1 end end)
print(\"GE| Gwalk = \" .. g)
print(\"GE| sameFrame = \" .. tostring(rawequal(env, getfenv(1))))
print(\"GE| plugin = \" .. tostring(env.plugin))
-- readable but not enumerable: the whole point of the shape
local probe = {\"print\", \"warn\", \"game\", \"workspace\", \"typeof\", \"task\", \"Instance\", \"Vector3\", \"CFrame\", \"Enum\", \"require\", \"loadstring\", \"getfenv\", \"setfenv\", \"tick\", \"time\", \"wait\", \"spawn\", \"delay\", \"settings\", \"UserSettings\", \"version\", \"gcinfo\"}
local readable = 0
for _, k in ipairs(probe) do if env[k] ~= nil then readable = readable + 1 end end
print(\"GE| readable = \" .. readable .. \" of \" .. #probe)
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/genv.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # three, not four: `plugin` is Studio-plugin-only
        "GE| walk = 3  [_G, script, shared]"
        "GE| metatable = The metatable is locked"
        "GE| rawequalG = false"
        "GE| Gwalk = 0"
        "GE| sameFrame = true"
        "GE| plugin = nil"
        # ...and everything else is READABLE through the same table
        "GE| readable = 23 of 23")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "the global environment shape no longer matches the captured client:"
            "\n  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
