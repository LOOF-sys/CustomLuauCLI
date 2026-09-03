# *** NO EXECUTOR SURFACE MAY BE REACHABLE UNDER --roblox. ***
#
# Under --roblox this host is pretending to be a real client. A global that no
# real client has is a ONE-INDEX TELL -- the same reasoning that keeps `xdebug`
# in the registry instead of the global table. Nothing checked that the executor
# functions are actually gated; they are, and this keeps them that way.
#
# *** THE INSTRUMENT MATTERS, AND THE OBVIOUS ONE IS VACUOUS. ***
# Enumerating globals under --roblox returns THREE names. The globals table is
# deliberately emptied and the real names live behind __index in genv/renv,
# which are not reachable without getgenv -- and getgenv is itself executor-only.
# So a check that iterates and finds no executor functions has found nothing at
# all, and passes for the wrong reason. Every name here is probed BY DIRECT
# INDEX instead.
#
# The list is extracted from EXECUTOR_API.md rather than written out here, so a
# newly documented executor function is covered the moment it is documented.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED API_DOC OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, API_DOC and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

file(READ "${API_DOC}" api)
# Bare `### \`name` headings only. Dotted members (crypt.encrypt, cache.iscached)
# live inside tables whose FIRST SEGMENT may legitimately exist in both modes --
# `debug` is Lua's own -- so they are handled by the debug-surface check below
# rather than lumped in here.
string(REGEX MATCHALL "\n### `[a-z_][a-z0-9_]*" raw "${api}")
if(raw STREQUAL "")
    message(FATAL_ERROR
        "no function headings matched in ${API_DOC}; the extraction has drifted "
        "and this test would probe nothing")
endif()

set(names "")
foreach(entry IN LISTS raw)
    string(REGEX REPLACE "\n### `([a-z_][a-z0-9_]*)" "\\1" name "${entry}")
    list(APPEND names "${name}")
endforeach()
list(REMOVE_DUPLICATES names)
list(LENGTH names name_count)
if(name_count LESS 20)
    message(FATAL_ERROR "only ${name_count} executor names extracted; expected ~40+")
endif()

# printidentity is a genuine RobloxGlobals entry, documented as present in BOTH
# modes in ROBLOX_EMULATION.md. It is the only documented executor heading that
# a real client also has.
set(allowed printidentity)

set(probe "local NAMES = {\n")
foreach(name IN LISTS names)
    string(APPEND probe "    \"${name}\",\n")
endforeach()
string(APPEND probe "}\n")
string(APPEND probe [==[
local present = {}
for _, n in ipairs(NAMES) do
    -- BY NAME, not by iteration: see the header of this test.
    if getfenv(0)[n] ~= nil then table.insert(present, n) end
end
table.sort(present)
print("PROBED " .. #NAMES)
for _, n in ipairs(present) do print("REACHABLE " .. n) end

local dbg = {}
for k in pairs(debug) do table.insert(dbg, k) end
table.sort(dbg)
print("DEBUG " .. table.concat(dbg, " "))
]==])
file(WRITE "${WORK_DIR}/probe.luau" "${probe}")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/probe.luau"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res TIMEOUT 60)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "roblox-mode probe failed (${res}):\n${out}${err}")
endif()
if(NOT out MATCHES "PROBED ([0-9]+)")
    message(FATAL_ERROR "the probe printed no count:\n${out}${err}")
endif()

string(REGEX MATCHALL "REACHABLE [a-z_][a-z0-9_]*" reachable "${out}")
set(leaked "")
foreach(entry IN LISTS reachable)
    string(REGEX REPLACE "REACHABLE " "" name "${entry}")
    list(FIND allowed "${name}" allowed_index)
    if(allowed_index EQUAL -1)
        list(APPEND leaked "${name}")
    endif()
endforeach()

if(NOT leaked STREQUAL "")
    string(REPLACE ";" "\n  " pretty "${leaked}")
    message(FATAL_ERROR
        "these executor functions are reachable under --roblox:\n  ${pretty}\n"
        "A real client has none of them, so each one is a global a guest can "
        "index to discover it is not running on a real client.")
endif()

# --- the debug table, where the executor ADDS members to a shared library ------
# debug is the ONLY one. Verified 2026-08-31 by diffing the members of every
# standard library across both modes -- bit32, buffer, coroutine, math, os,
# string, table, task, utf8 and vector are byte-identical in --roblox and
# --executor, and debug is the sole difference. So this single check covers the
# whole shared-table surface rather than an arbitrary sample of it.
# Real Roblox exposes exactly these twelve. The executor adds getconstants,
# getupvalues, getregistry and friends -- powerful and completely absent from a
# client, so leaking them into --roblox would be the loudest tell of all.
if(NOT out MATCHES "DEBUG ([^\n]*)")
    message(FATAL_ERROR "the debug surface was not reported:\n${out}")
endif()
set(debug_surface "${CMAKE_MATCH_1}")
set(expected "dumpcodesize dumpheap dumprefs getmemorycategory info loadmodule profilebegin profileend resetmemorycategory setmemorycategory traceback tracerefs")
string(STRIP "${debug_surface}" debug_surface)
if(NOT debug_surface STREQUAL expected)
    message(FATAL_ERROR
        "the --roblox debug table no longer matches a real client's.\n"
        "  expected: ${expected}\n"
        "  actual:   ${debug_surface}\n"
        "Anything extra here is an executor capability visible to a guest that "
        "believes it is on a client.")
endif()

message(STATUS "no executor surface reachable under --roblox (${name_count} names probed)")
