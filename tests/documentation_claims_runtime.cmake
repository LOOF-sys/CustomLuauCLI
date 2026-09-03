# *** THE DOCUMENTATION, RUN AS A TEST. ***
#
# Every assertion in the fixture is a CLAIM THE DOCS MAKE, executed against the
# binary. It exists because an audit on 2026-08-31 ran all of them for the first
# time and FIVE WERE FALSE:
#
#   EXECUTOR_API.md   firesignal described as a no-op that "does not invoke
#                     connected handlers" -- it fully works
#   EXECUTOR_API.md   identifyexecutor documented as one return; it returns the
#                     name AND the version, so == "Potassium 2.0" never matches
#   ENV_LOG.md        the --envdump example used `globals`; the mode word is
#                     singular (index|global|nested) and the command errors out
#   COMPILATION.md    the -O default listed as 1 while the code uses 2 -- and
#                     the prose two sections down in the same file said 2
#   ROBLOX_EMULATION  "argument errors omit the function name" stated as a
#                     blanket rule; it holds for the member-key path and NOT for
#                     constructors, where a real client prints `to 'new'`
#
# *** NONE OF THOSE CHANGED BEHAVIOUR. *** The binary was right in every case.
# The cost was entirely in what a reader would believe -- and the last one was
# actively dangerous: following it means deleting `to 'new'` from constructor
# errors and manufacturing a divergence out of correct behaviour.
#
# Documentation is untested code. A sample corpus never runs the docs, and a
# reverse audit cannot see them, because the behaviour is correct and only the
# description is wrong. This is the only thing that looks at both.
#
# Run under --executor because that environment is a SUPERSET: it carries the
# Roblox datatypes the emulation claims need plus the executor-only functions
# (getrawmetatable and friends) the API reference claims need. -O0 because at
# the default -O2 a call to a known local closure is folded and a hook on it is
# not observed at that site -- which is itself a documented claim, asserted by
# custom-luau-documented-defaults-runtime.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURE and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor -O0 "${FIXTURE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "documentation claims run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

if(NOT all MATCHES "DC\\| wrong = 0")
    message(FATAL_ERROR
        "the documentation no longer matches the binary:\n${all}")
endif()

# Every block must have run: a fixture that dies partway through still prints a
# zero for the blocks that did run, which would read as success.
if(NOT all MATCHES "DC\\| blocks = 13")
    message(FATAL_ERROR
        "not every documentation block ran -- a partial pass reads as clean:\n${all}")
endif()

# --- claims that need a SECOND mode to observe -------------------------------
# ROBLOX_EMULATION.md publishes a table: under --roblox local the script is a
# LocalScript and loadstring refuses; under --roblox server it is a Script and
# loadstring works. One run cannot show both.
file(WRITE "${WORK_DIR}/mode.lua"
[==[
print("CLASS=" .. script.ClassName)
print("LOADSTRING=" .. tostring((pcall(loadstring, "return 1"))))
-- ROBLOX_EMULATION.md used to say that "without --executor there is no split,
-- and both functions answer with the one global table". They do not answer at
-- all: getgenv/getrenv are part of the EXECUTOR surface and are absent here, so
-- a reader following that sentence got "attempt to call a nil value".
print("GENV=" .. tostring(getgenv == nil) .. " RENV=" .. tostring(getrenv == nil))
]==])

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/mode.lua"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE srv ERROR_VARIABLE srverr)
if(NOT srv MATCHES "GENV=true RENV=true")
    message(FATAL_ERROR
        "getgenv/getrenv are reachable under --roblox server. They are executor-"
        "only, and ROBLOX_EMULATION.md now says so explicitly:
${srv}${srverr}")
endif()
if(NOT srv MATCHES "CLASS=Script" OR NOT srv MATCHES "LOADSTRING=true")
    message(FATAL_ERROR
        "--roblox server no longer matches the documented table "
        "(Script, loadstring works):\n${srv}${srverr}")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --roblox local "StarterPlayer.StarterPlayerScripts"
            "${WORK_DIR}/mode.lua"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE loc ERROR_VARIABLE locerr)
if(NOT loc MATCHES "GENV=true RENV=true")
    message(FATAL_ERROR
        "getgenv/getrenv are reachable under --roblox local:
${loc}${locerr}")
endif()
if(NOT loc MATCHES "CLASS=LocalScript" OR NOT loc MATCHES "LOADSTRING=false")
    message(FATAL_ERROR
        "--roblox local no longer matches the documented table "
        "(LocalScript, loadstring refuses):\n${loc}${locerr}")
endif()
