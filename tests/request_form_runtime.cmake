# *** THE OUTGOING REQUEST SHAPE, WHICH ONLY THE DEBUGGER CAN REACH. ***
#
# xdebug.useragent and xdebug.setrequestform decide what every --online request
# looks like on the wire. Both are documented in DEBUGGER.md with worked return
# values, and NEITHER had a test -- because xdebug is not a global and the guest
# can never see it, so no ordinary fixture can call them. Only a --debugger
# setup script can, which is what this runs.
#
# This is the same blind spot as the identity headers in
# executor_identity.cpp: a fingerprint-relevant surface that the .luau-shaped
# suite cannot reach by construction.
#
# *** THE MODE-DEPENDENT DEFAULT IS THE POINT. *** setrequestform() with no
# argument reports the starting form, and that default FOLLOWS THE MODE:
# executor under --executor, roblox under --roblox. One run cannot show that --
# a default hardcoded to either value would satisfy a single-mode test. So the
# same callback runs twice and the two defaults must disagree.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED CALLBACK OR NOT DEFINED TARGET_SCRIPT)
    message(FATAL_ERROR "EXECUTABLE, CALLBACK and TARGET_SCRIPT are required")
endif()

function(run_mode out_var)
    execute_process(
        COMMAND ${ARGN} --debugger "${CALLBACK}" "${TARGET_SCRIPT}"
        OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res TIMEOUT 60)
    if(NOT res EQUAL 0)
        message(FATAL_ERROR "debugger run failed (${res}):\n${out}${err}")
    endif()
    set(${out_var} "${out}${err}" PARENT_SCOPE)
endfunction()

run_mode(exec_out "${EXECUTABLE}" --executor)
run_mode(rblx_out "${EXECUTABLE}" --roblox server ServerScriptService)

# The setup script must have run to completion; a callback that died partway
# still prints the lines it reached, which would read as a pass.
foreach(pair "executor@${exec_out}" "roblox@${rblx_out}")
    string(REGEX REPLACE "^([a-z]+)@.*$" "\1" which "${pair}")
    string(REGEX REPLACE "^[a-z]+@(.*)$" "\1" text "${pair}")
    if(NOT text MATCHES "SETUP-DONE")
        message(FATAL_ERROR
            "the ${which} setup script did not finish, so its checks are "
            "incomplete:\n${text}")
    endif()
    if(NOT text MATCHES "request-form-target-ok")
        message(FATAL_ERROR "the ${which} guest never ran:\n${text}")
    endif()
endforeach()

# --- the mode-dependent default ----------------------------------------------
if(NOT exec_out MATCHES "FORM-DEFAULT executor")
    message(FATAL_ERROR
        "--executor no longer starts in the executor request form:\n${exec_out}")
endif()
if(NOT rblx_out MATCHES "FORM-DEFAULT roblox")
    message(FATAL_ERROR
        "--roblox no longer starts in the roblox request form. The default is "
        "documented to follow the MODE, not a fixed value:\n${rblx_out}")
endif()

# --- the user agent, as DEBUGGER.md publishes it -----------------------------
# The player build is the default, and the ONLY difference between the two is
# the leading product token.
if(NOT exec_out MATCHES "UA-DEFAULT player Roblox/WinInet RobloxApp/")
    message(FATAL_ERROR
        "the default user agent is no longer the player build:\n${exec_out}")
endif()
if(NOT exec_out MATCHES "UA-STUDIO studio RobloxStudio/WinInet RobloxApp/")
    message(FATAL_ERROR "the studio agent no longer carries the Studio token:\n${exec_out}")
endif()
if(NOT exec_out MATCHES "UA-PLAYER player Roblox/WinInet RobloxApp/")
    message(FATAL_ERROR "switching back to the player agent no longer works:\n${exec_out}")
endif()
if(NOT exec_out MATCHES "UA-TAILS-MATCH true")
    message(FATAL_ERROR
        "the two user agents now differ by more than the product token, which "
        "DEBUGGER.md states is the only difference:\n${exec_out}")
endif()

# --- the setter round-trips --------------------------------------------------
if(NOT exec_out MATCHES "FORM-SET-ROBLOX roblox" OR
   NOT exec_out MATCHES "FORM-SET-EXECUTOR executor")
    message(FATAL_ERROR "setrequestform no longer reports the form it set:\n${exec_out}")
endif()

# --- both refuse anything else, quoting the value back -----------------------
# An accepted-but-ignored value would silently send the wrong shape.
if(NOT exec_out MATCHES "UA-REJECTS false .*expects \"studio\" or \"player\", got \"netscape\"")
    message(FATAL_ERROR
        "xdebug.useragent no longer refuses an unknown mode with the documented "
        "message:\n${exec_out}")
endif()
if(NOT exec_out MATCHES "FORM-REJECTS false .*expects \"roblox\" or \"executor\", got \"curl\"")
    message(FATAL_ERROR
        "xdebug.setrequestform no longer refuses an unknown form with the "
        "documented message:\n${exec_out}")
endif()

message(STATUS "request form: mode-dependent default, both agents, both refusals")
