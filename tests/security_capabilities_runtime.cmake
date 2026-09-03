# SecurityCapabilities, and Instance.Capabilities.
#
# Captured 2026-08-30 at REAL LocalScript security level (studio-harness
# SECCAP1) -- a Play-mode capture, not the edit poller, because fromCurrent()
# reports the CALLING context's capabilities and is security-level-sensitive by
# definition. It returned the identical 592-byte, 42-name string at LocalScript
# and at plugin level, which is why this host may reproduce it.
#
# The defect: Instance.Capabilities answered `number 0` on every instance where
# a client answers a SecurityCapabilities value with an empty tostring. So
# typeof() disagreed on a member every Instance has -- a tamper tell for free.
# The write side refused, as "read only", a write a client accepts.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

if(NOT EXISTS "${SOURCE}")
    message(FATAL_ERROR "SOURCE does not exist:\n  ${SOURCE}\n"
        "This test's fixture is missing.")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor -O0 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE run_output
    ERROR_VARIABLE run_error
    RESULT_VARIABLE run_result)

if(NOT run_result EQUAL 0)
    message(FATAL_ERROR "custom-luau failed (${run_result}):\n${run_output}\n${run_error}")
endif()

set(combined "${run_output}${run_error}")

if(combined MATCHES "\nFAIL ")
    message(FATAL_ERROR
        "SecurityCapabilities assertions disagreed with the captured client "
        "values:\n${combined}")
endif()

foreach(expected
        "ok   typeof new() = SecurityCapabilities"
        "ok   tostring new() length = 0"
        # the ordering is the client's own, not the argument order
        "ok   order is canonical (a) = RunClientScript | Network"
        "ok   order is canonical (b) = RunClientScript | Network"
        "ok   argument order does not matter = true"
        "ok   duplicates collapse = Network"
        # a number is refused as well as a string: no enum coercion here
        "ok   string argument refused = Invalid value for enum 'SecurityCapability'"
        "ok   number argument refused = Invalid value for enum 'SecurityCapability'"
        # the member error is UNQUOTED for this type (quoted for RotationCurveKey)
        "ok   no members = Capabilities is not a valid member of SecurityCapabilities"
        "ok   fromCurrent length = 592"
        # the defect itself, on every class measured
        "ok   Folder.Capabilities typeof = SecurityCapabilities"
        "ok   Part.Capabilities typeof = SecurityCapabilities"
        "ok   Actor.Capabilities typeof = SecurityCapabilities"
        "ok   ModuleScript.Capabilities typeof = SecurityCapabilities"
        # and the write side, wrong in BOTH directions before
        "ok   write boolean refused = Unable to assign property Capabilities. SecurityCapabilities expected, got boolean"
        "ok   write SecurityCapabilities accepted = true"
        "ok   written value reads back = Network"
        "SECURITY-CAPABILITIES OK")
    string(FIND "${combined}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "expected line not found: ${expected}\n--- output ---\n${combined}")
    endif()
endforeach()
