if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()


# A missing fixture otherwise fails with NO output at all -- ctest reports the test
# red and prints four blank lines, which is indistinguishable from a real
# regression. These files are referenced by CMakeLists.txt; if any are untracked
# and a clean checkout drops them, this message is what tells you so.
foreach(_required SOURCE )
    if(DEFINED ${_required} AND NOT EXISTS "${${_required}}")
        message(FATAL_ERROR
            "${_required} does not exist:
  ${${_required}}
"
            "This test's fixture is missing. If this is a fresh checkout, the file "
            "is referenced by CMakeLists.txt but may not be tracked by git.")
    endif()
endforeach()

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

# Upvalues. The dispatcher in the fixture is a closure over its own pc and
# accumulator -- the shape a VM interpreter has, and the reason this field
# exists: registers alone cannot say where such a program is executing.
require_sample("\"u\":" "no upvalue array was written")

# *** The values must be DEREFERENCED, not the upvalue objects. *** An upvalue
# whose scope is still live is OPEN: the slot holds a UPVAL pointing at the
# stack. Emitted raw it serialises as {"o":...,"tt":16}, so every upvalue of a
# running interpreter -- exactly the case this is for -- would come back an
# opaque pointer and the field would be useless while still looking populated.
# tt 16 is LUA_TUPVAL; seeing one here means the deref was lost.
if(samples MATCHES "\"tt\":16")
    message(FATAL_ERROR
        "sampler: an upvalue was reported as a raw UPVAL object (tt 16) instead of "
        "the value it points at, so open upvalues are no longer dereferenced\n${samples}")
endif()

# *** NaN AND THE INFINITIES MUST NOT BE WRITTEN RAW. *** "%.17g" spells them
# -nan(ind) / inf / -inf on MSVC, none of which is JSON, so ONE such value in a
# live slot makes the whole record unparseable -- and silently: the capture
# writes happily and only the reader falls over. Measured on a real sample: 284
# of ~5,000 records were lost this way. The fixture parks all three in registers
# and upvalues, so this is exercised on every run.
foreach(tagged "{\"$n\":\"nan\"}" "{\"$n\":\"inf\"}" "{\"$n\":\"-inf\"}")
    string(FIND "${samples}" "${tagged}" taggedFound)
    if(taggedFound EQUAL -1)
        message(FATAL_ERROR
            "sampler: ${tagged} is missing, so a non-finite number is either not "
            "reaching the record or is no longer tagged\n${samples}")
    endif()
endforeach()
# The raw spellings must appear NOWHERE. nan(ind) is the MSVC form; the bare
# words are matched with their JSON punctuation so ordinary text cannot trip it.
if(samples MATCHES "nan\\(ind\\)" OR samples MATCHES "[,%[]-?inf[,%]]")
    message(FATAL_ERROR
        "sampler: a non-finite number was written in its raw C form, which is not "
        "valid JSON and breaks every consumer of samples.jsonl\n${samples}")
endif()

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
