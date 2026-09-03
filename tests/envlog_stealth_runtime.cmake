# *** TURNING ENV LOGGING ON MUST CHANGE NOTHING THE GUEST CAN SEE. ***
#
# The same principle that keeps `xdebug` in the registry and the executor surface
# out of --roblox: an observer that can be observed is not an observer. A sample
# in the corpus taunts "what we tryna do here?? env logging?" on its evasion
# path, so this is a branch samples actually look for.
#
# Runs the probe twice under --executor -- which gives a guest every instrument
# it has -- and requires byte-identical output.
#
# *** SCOPE: THIS IS ABOUT STATE, NOT TIME. *** Logging leaves nothing behind for
# a guest to read, which is what this asserts. It is NOT undetectable: the same
# loop runs about 21x slower under --envdump (measured, 19ms -> 408ms over 3M
# iterations), and even the passive capture flags cost ~2x because the interrupt
# callback is installed either way. Timing is inherent to observing at all; see
# docs/SAMPLING.md. Do not read a pass here as "the guest cannot tell".
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURE and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(COMMAND "${EXECUTABLE}" --executor "${FIXTURE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE plain_out ERROR_VARIABLE plain_err RESULT_VARIABLE plain_res TIMEOUT 60)
execute_process(COMMAND "${EXECUTABLE}" --executor --envdump 0 true nested true "${FIXTURE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE log_out ERROR_VARIABLE log_err RESULT_VARIABLE log_res TIMEOUT 60)
if(NOT plain_res EQUAL 0 OR NOT log_res EQUAL 0)
    message(FATAL_ERROR "a probe run failed (${plain_res}/${log_res}):\n${plain_out}${plain_err}\n---\n${log_out}${log_err}")
endif()
if(NOT plain_out MATCHES "STEALTH-DONE" OR NOT log_out MATCHES "STEALTH-DONE")
    message(FATAL_ERROR "the probe did not finish in both modes")
endif()

# *** THE VACUITY GUARD. *** If --envdump silently did nothing, the two runs
# would trivially agree and this test would pass while checking NOTHING. Insist
# the log was actually written before believing the comparison.
if(NOT EXISTS "${WORK_DIR}/log.txt")
    message(FATAL_ERROR
        "--envdump wrote no log.txt, so the comparison below comes from two runs "
        "that both logged nothing and proves nothing about stealth")
endif()
file(SIZE "${WORK_DIR}/log.txt" log_size)
if(log_size LESS 200)
    message(FATAL_ERROR
        "log.txt is only ${log_size} bytes; env logging barely ran, so the "
        "comparison is close to vacuous")
endif()

# Addresses differ per run by design (ASLR), so normalise them before comparing.
string(REGEX REPLACE "0x[0-9a-fA-F]+" "ADDR" plain_norm "${plain_out}")
string(REGEX REPLACE "0x[0-9a-fA-F]+" "ADDR" log_norm "${log_out}")
if(NOT plain_norm STREQUAL log_norm)
    message(FATAL_ERROR
        "ENV LOGGING IS DETECTABLE. The guest saw a difference between a plain "
        "run and a logged one:\n--- without ---\n${plain_norm}\n--- with ---\n${log_norm}")
endif()

message(STATUS "env logging is invisible to the guest's own instruments (log.txt ${log_size} bytes)")
