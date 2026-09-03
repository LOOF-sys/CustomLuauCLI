# *** FLAGS THAT WORK, THAT NOTHING PASSED. ***
#
# An audit of the 53 flags the parser accepts against every argument any test
# actually passes found 25 that NO test had ever supplied. custom-luau-help-covers-parser
# proves each one is DOCUMENTED; nothing proved any of them still WORKS.
#
# *** ONE OF THEM DID NOT. *** --stop-on-chunk was parsed, listed in --help,
# and silently did nothing: VmCaptureConfig::enabled() decides whether a capture
# object is built at all, and it listed the sibling stop conditions
# (runSeconds, runInstructions) but not stopOnChunk. With no other capture flag
# present no capture existed, the compile hook never ran, and the flag was inert.
# It appeared to work whenever another --capture-* flag happened to be passed
# alongside it, which is how it survived.
#
# That is the same shape as --capture-buffer-sweep missing from --help: a
# feature that is real, documented, and unreachable in practice.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

# --- --version -----------------------------------------------------------------
execute_process(COMMAND "${EXECUTABLE}" --version
    OUTPUT_VARIABLE version_out ERROR_VARIABLE version_err RESULT_VARIABLE version_res)
if(NOT version_res EQUAL 0)
    message(FATAL_ERROR "--version exited ${version_res}:\n${version_out}${version_err}")
endif()
if(NOT "${version_out}${version_err}" MATCHES "Luau source")
    message(FATAL_ERROR
        "--version no longer reports BOTH versions; --help says application and "
        "Luau source:\n${version_out}${version_err}")
endif()

# --- --placeid -----------------------------------------------------------------
file(WRITE "${WORK_DIR}/place.luau" "print(game.PlaceId, game.GameId)\n")
execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService --placeid 777
            "${WORK_DIR}/place.luau"
    OUTPUT_VARIABLE place_out ERROR_VARIABLE place_err TIMEOUT 60)
if(NOT "${place_out}${place_err}" MATCHES "777[ \t]+777")
    message(FATAL_ERROR
        "--placeid no longer sets BOTH game.PlaceId and game.GameId:\n${place_out}${place_err}")
endif()

# The refusal is documented and load-bearing: a script that reads PlaceId treats
# zero as "not a real place" and stops with an empty message, so accepting zero
# would produce a silent dead end rather than an error.
execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService --placeid 0
            "${WORK_DIR}/place.luau"
    OUTPUT_VARIABLE zero_out ERROR_VARIABLE zero_err RESULT_VARIABLE zero_res TIMEOUT 60)
if(zero_res EQUAL 0 OR NOT "${zero_out}${zero_err}" MATCHES "non-zero place id")
    message(FATAL_ERROR
        "--placeid 0 is no longer refused (${zero_res}):\n${zero_out}${zero_err}")
endif()

# --- --spoof-lines -------------------------------------------------------------
file(WRITE "${WORK_DIR}/lines.luau"
[==[
local function f()
    return debug.info(1, "l")
end
print("LINE " .. tostring(f()))
]==])
execute_process(COMMAND "${EXECUTABLE}" "${WORK_DIR}/lines.luau"
    OUTPUT_VARIABLE real_out TIMEOUT 60)
execute_process(COMMAND "${EXECUTABLE}" --spoof-lines "${WORK_DIR}/lines.luau"
    OUTPUT_VARIABLE spoof_out TIMEOUT 60)
execute_process(COMMAND "${EXECUTABLE}" --spoof-lines=7 "${WORK_DIR}/lines.luau"
    OUTPUT_VARIABLE spoof7_out TIMEOUT 60)
# The real line is 2 -- the return inside f, not the call site. A spoof that
# happened to equal the true line would prove nothing, so the baseline is
# asserted before the comparisons below mean anything.
if(NOT real_out MATCHES "LINE 2")
    message(FATAL_ERROR "the unspoofed line is no longer 2, so the comparison below is meaningless:\n${real_out}")
endif()
if(NOT spoof_out MATCHES "LINE 1")
    message(FATAL_ERROR "--spoof-lines no longer defaults to line 1:\n${spoof_out}")
endif()
if(NOT spoof7_out MATCHES "LINE 7")
    message(FATAL_ERROR "--spoof-lines=N no longer reports N:\n${spoof7_out}")
endif()

# --- --run-instructions --------------------------------------------------------
file(WRITE "${WORK_DIR}/spin.luau" "local i = 0 while true do i = i + 1 end\n")
execute_process(COMMAND "${EXECUTABLE}" --run-instructions 50 "${WORK_DIR}/spin.luau"
    OUTPUT_VARIABLE budget_out ERROR_VARIABLE budget_err RESULT_VARIABLE budget_res TIMEOUT 60)
if(NOT "${budget_out}${budget_err}" MATCHES "__budget__")
    message(FATAL_ERROR
        "--run-instructions no longer stops an endless loop with __budget__:\n${budget_out}${budget_err}")
endif()

# --- --stop-on-chunk, ON ITS OWN ------------------------------------------------
# *** THE FLAG MUST WORK ALONE. *** It did not: without another capture flag no
# capture object was constructed and the compile hook never ran. Passing any
# other --capture-* flag here would hide the bug this asserts.
file(WRITE "${WORK_DIR}/chunk.luau"
[==[
print("before")
local payload = "return " .. string.rep("1+", 200) .. "1"
print("payload-bytes", #payload)
local f = loadstring(payload)
print("after", f ~= nil)
]==])
execute_process(
    COMMAND "${EXECUTABLE}" --executor --stop-on-chunk 100 "${WORK_DIR}/chunk.luau"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE chunk_out ERROR_VARIABLE chunk_err TIMEOUT 60)
set(chunk_all "${chunk_out}${chunk_err}")
if(NOT chunk_all MATCHES "__chunk_captured__")
    message(FATAL_ERROR
        "--stop-on-chunk did nothing when passed ALONE. It is only effective if "
        "the capture object exists, so it must appear in VmCaptureConfig::enabled() "
        "beside runSeconds and runInstructions:\n${chunk_all}")
endif()
if(chunk_all MATCHES "after")
    message(FATAL_ERROR "--stop-on-chunk did not actually stop the run:\n${chunk_all}")
endif()

message(STATUS "version, placeid, spoof-lines, run-instructions and stop-on-chunk all behave")
