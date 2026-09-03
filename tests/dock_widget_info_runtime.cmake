# DockWidgetPluginGuiInfo: stores seven values, exposes NONE of them.
#
# Captured 2026-08-30 (studio-harness DTYPE2/DTYPE3). A client refuses every
# member read even though the constructor plainly kept the values, because
# tostring prints them back -- so tostring is the ONLY observable this type has
# and its exact format is load-bearing, not cosmetic.
#
# The assertion worth keeping is the overflow one: 1e10 saturates to INT32_MIN,
# it does not wrap. A modular wrap would give 1410065408, so the two rules are
# easy to tell apart and this pins the measured one.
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
        "DockWidgetPluginGuiInfo assertions disagreed with the captured client "
        "values:
${combined}")
endif()

foreach(expected
        "ok   default = InitialDockState:Right InitialEnabled:0"
        "ok   all seven arguments = InitialDockState:Left InitialEnabled:1"
        "ok   one argument = InitialDockState:Left InitialEnabled:0"
        "FloatingXSize:-1 FloatingYSize:-2 MinWidth:2 MinHeight:2"
        "FloatingXSize:-2147483648 FloatingYSize:0 MinWidth:0 MinHeight:0"
        "ok   members are not readable = 'InitialDockState' is not a valid member of DockWidgetPluginGuiInfo"
        "ok   string dock state refused = DockWidgetPluginGuiInfo.new first argument expects InitialDockState input"
        "ok   numeric boolean refused = DockWidgetPluginGuiInfo.new second arg should be a boolean for InitialEnabled."
        "ok   identical values compare equal = true"
        "DOCK-WIDGET-INFO OK")
    string(FIND "${combined}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "expected line not found: ${expected}
--- output ---
${combined}")
    endif()
endforeach()
