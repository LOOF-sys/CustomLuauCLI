if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor --capture-sample 100 --capture-dir "${WORK_DIR}" "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "sampler run failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()
if(NOT EXISTS "${WORK_DIR}/samples.jsonl")
    message(FATAL_ERROR "sampler produced no samples.jsonl\n${stdout}\n${stderr}")
endif()
file(READ "${WORK_DIR}/samples.jsonl" samples)
if(samples STREQUAL "")
    message(FATAL_ERROR "samples.jsonl is empty; the sampler never fired")
endif()

function(require_sample needle description)
    string(FIND "${samples}" "${needle}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "sampler: ${description} (looked for '${needle}')")
    endif()
endfunction()

# Every documented field has to be present, or a consumer parsing the record
# breaks on a file that still looks plausible.
foreach(field "\"n\":" "\"i\":" "\"d\":" "\"pc\":" "\"line\":" "\"proto\":" "\"fn\":" "\"r\":")
    require_sample("${field}" "field ${field} is missing from the record")
endforeach()

# Active local names are resolved to register indices. These are the dispatcher's
# own locals, so their presence also proves the pc-scoped filtering ran.
require_sample("\"l\":" "no local-name map was written")
require_sample("registers" "the dispatcher's locals were not resolved")

# The pc must name a real instruction, so its line must be a real source line.
# A negative line would mean the pc was resolved against the wrong index -- the
# off-by-one this decoding is easy to get wrong in.
if(samples MATCHES "\"line\":-")
    message(FATAL_ERROR "sampler: a sample resolved to a negative line, so pc is wrong\n${samples}")
endif()

# The loop the samples should land in spans these lines; anything outside means
# the pc is being attributed to the wrong instruction.
if(NOT samples MATCHES "\"line\":1[0-9]")
    message(FATAL_ERROR "sampler: no sample landed in the dispatcher loop\n${samples}")
endif()

message(STATUS "sampler regression passed")
