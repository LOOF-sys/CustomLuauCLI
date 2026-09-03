# *** THE REVERSE AUDIT, AS A TEST RATHER THAN AN INVESTIGATION. ***
#
# The surface probe finds members a real client has and this host lacks. This is
# the other direction -- members the host wrongly ANSWERS and ancestors it
# wrongly CLAIMS -- and it is the direction that gets an emulator caught, since
# the wrong answer arrives without a sample having to ask for it.
#
# It was a throwaway script four times over, and each time it was rebuilt it
# found defects the previous version could not see. That is the argument for
# keeping it: the audits were not wrong, they were NARROW.
#
#     surface     old scope              this fixture
#     methods     14 reads, 1 class      684 classes
#     events      4,747 reads, 18        684 classes
#     properties  37,237 reads, 23       684 classes
#     IsA         724, POSITIVE ONLY     both halves, every class pair
#     enums       3,438, POSITIVE ONLY   both halves, 3,588 items
#
# Widening them found: the `game`/ServiceProvider blind spot (which hid
# game:getService and game:service), Path2D.SelectionChanged, three inheritance
# edges shortcutting to a SIBLING, 42 property leaks from shared blocks handing
# a GROUP the UNION of its members, and EncodingService losing every generic
# Instance method to a dispatcher that raised instead of falling through.
#
# *** THE IsA HALF IS THE ONE TO KEEP HONEST. *** Its predecessor reported
# "0 of 724 wrong" while three edges were wrong the whole time, because it only
# ever checked that relationships which SHOULD hold DO. An audit that can only
# confirm is not an audit.
#
# Regenerate after an API-dump change:
#     python tools/gen_reverse_audit.py --offline tools/API-Dump.cached.json
#
# MISSING is reported but NOT asserted: those are the forward gap (~2,964 pairs,
# overwhelmingly functions needing behaviour rather than a value) and the surface
# probe already owns that number. This test asserts only the three that mean the
# host is answering something it should not.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${FIXTURE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # a member answering on a class that does not reach it
        "RA| leaked = 0"
        # an ancestor claimed that the dump does not give
        "RA| claimed = 0"
        # ...and the POSITIVE half, which is what stops a scoping fix from
        # quietly removing a member the class really has
        "RA| unmet = 0"
        # ENUMS, both directions. 623 enums / 3,588 items, Deprecated INCLUDED
        # -- the forward canary skips those, so nothing checked them before.
        # enumExtra also fires if Enum:GetEnums() is unavailable, so a zero here
        # cannot be the vacuous kind.
        "RA| enumWrong = 0"
        "RA| enumExtra = 0")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "the reverse audit is no longer clean:\n  expected: ${expected}"
            "\n--- output ---\n${all}")
    endif()
endforeach()
