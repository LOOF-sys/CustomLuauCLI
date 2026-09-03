# CatalogSearchParams: fourteen writable members, four DIFFERENT coercion rules.
#
# Captured 2026-08-30 (studio-harness DTYPE1..DTYPE3, CSP2). This host exposed
# none of the members and refused every write, so an object whose whole purpose
# is to be filled in and passed along could not be filled in.
#
# The rules disagree with each other -- numbers truncate, strings take a number,
# booleans take anything truthy, enums refuse everything but an enum item -- so a
# single generic write path is wrong on three of the four. The fixture pins each
# one, plus the tostring rule where three members are OMITTED while they hold
# their default value.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

if(NOT EXISTS "${SOURCE}")
    message(FATAL_ERROR "SOURCE does not exist:
  ${SOURCE}")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor -O0 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE run_output
    ERROR_VARIABLE run_error
    RESULT_VARIABLE run_result)

if(NOT run_result EQUAL 0)
    message(FATAL_ERROR "custom-luau failed (${run_result}):
${run_output}
${run_error}")
endif()

set(combined "${run_output}${run_error}")

if(combined MATCHES "
FAIL ")
    message(FATAL_ERROR
        "CatalogSearchParams assertions disagreed with the captured client "
        "values:
${combined}")
endif()

foreach(expected
        "ok   MaxPrice default = 2147483647"
        "ok   Limit default = 30"
        "ok   BundleTypes is a table = table"
        "ok   AssetTypes starts empty = 0"
        # three members vanish from tostring while they hold their default
        "ok   MinPrice=0 stays hidden ="
        "ok   MinPrice=5 appears = true"
        "ok   Limit=0 still prints = true"
        # the four coercion rules, which disagree with each other
        "ok   MinPrice truncates = 1"
        "ok   SearchKeyword takes a number = 5"
        "ok   IncludeOffSale takes a truthy string = true"
        "ok   enum member refuses a number = Invalid value for enum 'CatalogCategoryFilter'"
        "ok   number member refuses a string = invalid argument #3 (number expected, got string)"
        # the arrays read back as tables and print as enum VALUES
        "ok   AssetTypes reads back = 3"
        "ok   AssetTypes element type = EnumItem"
        "ok   AssetTypes in tostring = true"
        "ok   BundleTypes in tostring = true"
        "ok   array member refuses raw numbers = Invalid value for property, should be an array of enum 'AvatarAssetType'"
        "ok   absent member is quoted = 'NOT_A_REAL_MEMBER' is not a valid member of CatalogSearchParams"
        "CATALOG-SEARCH-PARAMS OK")
    string(FIND "${combined}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "expected line not found: ${expected}
--- output ---
${combined}")
    endif()
endforeach()
