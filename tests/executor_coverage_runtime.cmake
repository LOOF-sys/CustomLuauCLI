# *** THE DOCUMENTED EXECUTOR FUNCTIONS NO FIXTURE CALLED. ***
#
# Every `### \`name` heading in EXECUTOR_API.md is a function the docs promise.
# Checking each against the non-comment lines of tests/fixtures found five of 58
# that nothing ever called: __hook_dispatch (internal, reached through
# hookfunction), fireproximityprompt, gethwid, printidentity and
# setnamecallmethod. This covers the four that are API.
#
# The audit that found them also looked for the shape that hid xdebug.lock --
# a name present ONLY in a comment, which makes a grep report coverage that does
# not exist. There were none here; lock was the only one.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURE)
    message(FATAL_ERROR "EXECUTABLE and FIXTURE are required")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${FIXTURE}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res TIMEOUT 60)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "executor coverage run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

if(NOT all MATCHES "COVERAGE-DONE")
    message(FATAL_ERROR "the fixture did not run to completion:\n${all}")
endif()

function(require needle description)
    if(NOT all MATCHES "${needle}")
        message(FATAL_ERROR "${description}\n(looked for '${needle}')\n${all}")
    endif()
endfunction()

# --- printidentity -------------------------------------------------------------
# The exact sentence, because a guest may parse it.
require("Current identity is 2" "printidentity no longer prints the documented sentence")
require("PI-RETURNS 0" "printidentity now returns a value; it is documented to return nothing")
# The documented link between two separate implementations.
require("PI-AGREES 2"
    "printidentity and getthreadidentity have drifted apart. The docs state "
    "they report the same number")

# --- fireproximityprompt -------------------------------------------------------
require("FPP-RETURNS 0" "fireproximityprompt no longer returns nothing")

# --- setnamecallmethod ---------------------------------------------------------
# Redirecting a method that does not exist onto Destroy: if the rewrite stops
# taking effect the call raises instead, so ok=false is the failure signal.
require("SNM-CALL-OK true"
    "the namecall redirect no longer takes effect -- calling a nonexistent "
    "method raised instead of being rewritten to Destroy")
require("SNM-DESTROYED true"
    "setnamecallmethod rewrote the name but the original handler did not run "
    "the new method")

# --- gethwid -------------------------------------------------------------------
# *** NOTHING HERE ASSERTS CROSS-RUN BEHAVIOUR, ON PURPOSE. ***
# The docs and the implementation comment contradict each other about whether
# the id is stable across runs, and resolving that has privacy consequences.
# These four hold under either answer.
require("HWID-LEN 64" "gethwid is no longer 64 characters")
require("HWID-UPPER-HEX true" "gethwid is no longer uppercase hex")
require("HWID-STABLE-IN-RUN true"
    "gethwid returned two different values in ONE run. Whatever is decided "
    "about cross-run stability, a protector reading it twice in a session must "
    "not see two machines")
require("HWID-ALIAS true" "get_hwid and gethwid no longer agree")

# --- the virtual filesystem cap --------------------------------------------------
require("VF-UNDER true" "a 1 MB write, comfortably under the cap, was refused")
require("VF-OVER false"
    "a 3 MB write was ACCEPTED. The virtual filesystem is in memory, so an "
    "unbounded write is an unbounded allocation inside the host analysing a "
    "hostile sample")
require("VF-MESSAGE true" "the refusal no longer names the virtual file limit")
require("VF-APPEND false"
    "appendfile can now grow a file past the cap, which bypasses it entirely in "
    "a loop -- a per-call check that ignores existing size is not a cap")

message(STATUS
    "printidentity, fireproximityprompt, setnamecallmethod, gethwid and the 2MB file cap covered")
