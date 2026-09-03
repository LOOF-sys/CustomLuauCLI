# Content: the four statics a client has, and the `new` it does not.
#
# Captured 2026-08-30 (studio-harness DTYPE1..DTYPE3). This host had a generic
# `Content.new` and NONE of none/fromUri/fromAssetId/fromObject -- a tamper tell
# in both directions at once, so the reverse-audit assertion (Content.new must
# be ABSENT) matters as much as the four positive ones.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

if(NOT EXISTS "${SOURCE}")
    message(FATAL_ERROR "SOURCE does not exist:\n  ${SOURCE}")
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
        "Content assertions disagreed with the captured client values:\n${combined}")
endif()

foreach(expected
        # the reverse audit: a member the host wrongly ANSWERS is also a tell
        "ok   Content.new is absent = nil"
        "ok   none is a Content = Content"
        "ok   none tostring = Content{SourceType=None}"
        "ok   fromUri tostring = Content{SourceType=Uri, Uri=rbxassetid://123}"
        # an empty uri is None, not an empty Uri
        "ok   fromUri('') collapses to None = Content{SourceType=None}"
        "ok   fromUri(123) = Content{SourceType=Uri, Uri=123}"
        "ok   fromAssetId(123) = Content{SourceType=Uri, Uri=rbxassetid://123}"
        "ok   fromAssetId(-5) = Content{SourceType=Uri, Uri=rbxassetid://-5}"
        "ok   fromAssetId('12') = Content{SourceType=Uri, Uri=rbxassetid://12}"
        # present-but-nil is not the same as absent
        "ok   none.Uri is nil not an error = nil"
        "ok   absent member raises unquoted = Value is not a valid member of Content"
        # componentwise equality: two routes to one uri agree
        "ok   fromAssetId == equivalent fromUri = true"
        # arity is a BARE sentence, a bad type keeps the positioned wording
        "ok   fromUri() arity = Invalid number of arguments."
        "ok   fromAssetId non-numeric = invalid argument #1 to 'fromAssetId' (number expected, got string)"
        "ok   fromObject(nil) = Expected Object, got nil."
        "ok   fromObject(Instance) = invalid argument #1 to 'fromObject' (Object expected, got Instance)"
        "CONTENT OK")
    string(FIND "${combined}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "expected line not found: ${expected}\n--- output ---\n${combined}")
    endif()
endforeach()
