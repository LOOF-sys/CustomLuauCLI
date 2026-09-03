# *** THE FOUR xdebug FUNCTIONS THAT HAD NO TEST. ***
#
# islocked, unlock and secure_call were entirely uncovered. lock LOOKED covered:
# a grep for "xdebug.lock" in tests/ hits a comment in debugger_hook_runtime.cmake
# reading "xdebug.lock/unlock/islocked, including that a holder never sees its
# own lock" -- sitting above an assertion about getconstants concealment, which
# checks none of that. Neither fixture in that test calls any of the three.
#
# A comment claiming coverage is worse than no coverage: it answers the audit
# question wrongly, so the gap survives the audit that would have found it.
#
# getaddress is included for its FORMAT, because the DEBUGGER.md summary table
# advertised "0x..." while the binary returns bare uppercase hex -- the same
# table-contradicts-prose shape as COMPILATION.md's -O default.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED CALLBACK OR NOT DEFINED TARGET_SCRIPT)
    message(FATAL_ERROR "EXECUTABLE, CALLBACK and TARGET_SCRIPT are required")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --executor --debugger "${CALLBACK}" "${TARGET_SCRIPT}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res TIMEOUT 60)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "debugger lock run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

# A callback that died partway still prints the lines it reached.
if(NOT all MATCHES "SETUP-DONE" OR NOT all MATCHES "lock-target-ok")
    message(FATAL_ERROR "the session did not complete:\n${all}")
endif()

function(require needle description)
    if(NOT all MATCHES "${needle}")
        message(FATAL_ERROR "${description}\n(looked for '${needle}')\n${all}")
    endif()
endfunction()

# --- lock / unlock / islocked -------------------------------------------------
require("LOCK-RET true" "xdebug.lock no longer returns true")
require("UNLOCK-RET true" "xdebug.unlock no longer returns true")
require("LOCK-BEFORE false" "islocked reported a lock before anything took one")
require("LOCK-AFTER false" "islocked still reports a lock after unlock")

# *** THE COUNTERINTUITIVE ONE. *** islocked answers "is ANOTHER thread holding
# this", so the holder sees false. If this ever starts reporting true, the
# documented meaning has changed and code that uses it to decide whether to
# yield will deadlock or spin.
require("LOCK-HELD-BY-SELF false"
    "islocked now reports the caller's OWN lock. DEBUGGER.md documents the "
    "opposite, and it is the whole point of the function")

# --- secure_call ---------------------------------------------------------------
require("SECURE-RETURNS ab" "secure_call did not return both of func's results")
require("SECURE-FORWARDS 10,20" "secure_call did not forward its arguments")
# An error swallowed inside a stealthed call is invisible by construction.
require("SECURE-ERROR false true" "an error inside secure_call no longer propagates")

# --- getaddress format ---------------------------------------------------------
require("ADDR-NO-PREFIX true"
    "getaddress grew an 0x prefix. The summary table claimed one for a while "
    "and the binary never had it; if that changes, change the docs deliberately")
require("ADDR-UPPER-HEX true" "getaddress is no longer bare uppercase hex")
require("ADDR-SCALAR-NIL true" "getaddress no longer returns nil for a scalar")
require("ADDR-STABLE true" "getaddress gave one object two addresses -- not an identity")
require("ADDR-DISTINCT true" "getaddress gave two live objects the same address")

message(STATUS "xdebug lock/unlock/islocked, secure_call and getaddress covered")
