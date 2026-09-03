# *** GENERATED FILES THAT CARRY HAND-WRITTEN KNOWLEDGE. ***
#
# src/RobloxClassTable.hpp and src/RobloxEnumTable.hpp are produced by
# tools/gen_class_table.py and tools/gen_enum_table.py from the API dump, and
# both say "Do not edit by hand" -- but both HAVE been edited by hand, to record
# things the dump does not contain:
#
#   Hopper            the dump and a live CLIENT disagree (probe DEPSVC2): the
#                     dump tags it Service, a client answers GetService with NIL.
#                     Thirteen lines recording that measurement, the third
#                     outcome this host does not model, and the two fixes that
#                     were tried and REVERTED.
#   CollisionFidelity value 4 was renamed upstream from "Scalable" to "Tunable",
#                     and why the old name is deliberately not kept as an alias.
#   aliases()         Enum.KeyCode.Unknown resolves to None on a live client but
#                     is absent from GetEnumItems() AND from the API dump, so the
#                     generator cannot know it. Measured 2026-09-03 (UNKNOWN1).
#
# *** REGENERATING DELETES BOTH. *** The generators know nothing about them, so
# the documented regeneration command silently discards measurement that exists
# nowhere else -- no error, no diff worth noticing in a large generated file.
# This test cannot restore the text, but it makes the loss impossible to miss.
#
# If you are regenerating deliberately: copy these blocks out first, put them
# back after, and this passes again. If the note is genuinely obsolete, delete it
# here in the same commit so the removal is a decision rather than an accident.
if(NOT DEFINED CLASS_TABLE OR NOT DEFINED ENUM_TABLE)
    message(FATAL_ERROR "CLASS_TABLE and ENUM_TABLE are required")
endif()

foreach(pair "${CLASS_TABLE}@Hopper: the DUMP and a live CLIENT disagree"
             "${CLASS_TABLE}@Measured 2026-08-30 (DEPSVC2)"
             "${ENUM_TABLE}@RENAMED UPSTREAM: value 4 was"
             "${ENUM_TABLE}@HAND-MAINTAINED. THE GENERATOR DOES NOT PRODUCE THIS BLOCK"
             "${CLASS_TABLE}@THIS FILE HAS HAND-ADDED NOTES"
             "${ENUM_TABLE}@THIS FILE HAS HAND-ADDED NOTES")
    string(REGEX REPLACE "^([^@]+)@.*$" "\1" file "${pair}")
    string(REGEX REPLACE "^[^@]+@(.*)$" "\1" needle "${pair}")
    if(NOT EXISTS "${file}")
        message(FATAL_ERROR "${file} not found")
    endif()
    file(READ "${file}" text)
    string(FIND "${text}" "${needle}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR
            "${file} no longer contains:\n  ${needle}\n"
            "This is hand-written measurement that the generator does NOT "
            "reproduce. If the file was just regenerated, the note was deleted "
            "silently -- restore it. If it was removed on purpose, remove this "
            "check in the same commit.")
    endif()
endforeach()

# The enum header states its own size, and it was WRONG for a while: it claimed
# 622 enums / 3585 items while the file held 623 / 3588. A count nobody checks
# is a count that drifts, and this one carries "verified against a live client".
file(READ "${ENUM_TABLE}" enum_text)
string(REGEX MATCHALL "\{\"[A-Za-z0-9_]+\", \{" enum_rows "${enum_text}")
list(LENGTH enum_rows actual_enums)
if(actual_enums LESS 100)
    message(FATAL_ERROR "only ${actual_enums} enum rows matched; the format changed")
endif()
if(NOT enum_text MATCHES "// ([0-9]+) enums, ([0-9]+) items")
    message(FATAL_ERROR "the enum header no longer states its size")
endif()
if(NOT CMAKE_MATCH_1 EQUAL actual_enums)
    message(FATAL_ERROR
        "${ENUM_TABLE} says it holds ${CMAKE_MATCH_1} enums but contains "
        "${actual_enums}. The header also claims the set was verified against a "
        "live client, so a wrong count discredits a measured claim.")
endif()

message(STATUS "generated-file notes intact; enum header states ${actual_enums}, file holds ${actual_enums}")
