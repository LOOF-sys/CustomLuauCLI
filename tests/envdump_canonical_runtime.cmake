# --envdump-canonical: an env log that can be diffed ACROSS BUILDS.
#
# Asked for by a consumer doing A/B on a program rewriter: they need to prove a
# transformation did not change behaviour, stdout is empty by design for the
# samples in question, so the env call stream is the evidence. Two builds differ
# in line count on purpose, so every "script:line pc=N" shifts and every table
# renders as a fresh pointer -- a plain diff reports every line as changed.
#
# THE TEST THAT MATTERS IS NOT "the logs match". A mode that blanked the whole
# file would pass that. It has to match when behaviour is the SAME and differ
# when behaviour CHANGES, so all three are checked:
#
#   A vs B   same behaviour, shifted lines      -> must be IDENTICAL
#   A vs C   one value changed                  -> must DIFFER
#   A vs D   only an object IDENTITY changed    -> must DIFFER
#
# D is the one that justifies ordinals over a regex. Rewriting every address to
# a constant makes A and D identical, silently passing a real change; first-seen
# ordinals keep "the same table twice" distinguishable from "two tables".
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

set(_a "${WORK_DIR}/a")
set(_b "${WORK_DIR}/b")
set(_c "${WORK_DIR}/c")
set(_d "${WORK_DIR}/d")
foreach(_dir "${_a}" "${_b}" "${_c}" "${_d}")
    file(MAKE_DIRECTORY "${_dir}")
endforeach()

# The program. Calls a few environment functions, passes tables around, and
# raises under pcall so the error path is covered too -- the error message
# carries its own "chunk:line:" and reaches the log by a different route than
# the call site does, which is exactly the leak a hand-rolled regex missed.
set(_body
"local t = {}
local u = {}
local s = string.rep(\"ab\", REPCOUNT)
t[1] = s
local joined = table.concat({s, s}, \"-\")
local ok, err = pcall(function() error(\"boom\") end)
print(#joined, ok)
print(select(\"#\", 1, 2, 3), type(t), type(u), t == u)
")

# A: the baseline.
string(REPLACE "REPCOUNT" "3" _src "${_body}")
file(WRITE "${_a}/prog.lua" "${_src}")

# B: identical behaviour, every line moved down by four.
file(WRITE "${_b}/prog.lua" "-- shifted\n-- shifted\n\n-- shifted\n${_src}")

# C: shifted AND one value changed.
string(REPLACE "REPCOUNT" "4" _srcc "${_body}")
file(WRITE "${_c}/prog.lua" "-- shifted\n-- shifted\n\n-- shifted\n${_srcc}")

# D: shifted, same values, but u aliases t instead of being its own table.
string(REPLACE "local u = {}" "local u = t" _srcd "${_src}")
file(WRITE "${_d}/prog.lua" "-- shifted\n-- shifted\n\n-- shifted\n${_srcd}")

foreach(_dir "${_a}" "${_b}" "${_c}" "${_d}")
    execute_process(
        COMMAND "${EXECUTABLE}" --envdump-canonical --capture-dir "${_dir}" "${_dir}/prog.lua"
        WORKING_DIRECTORY "${_dir}"
        OUTPUT_VARIABLE _out
        ERROR_VARIABLE _err
        RESULT_VARIABLE _res)
    if(NOT _res EQUAL 0)
        message(FATAL_ERROR "custom-luau failed in ${_dir} (${_res}):\n${_out}\n${_err}")
    endif()
    if(NOT EXISTS "${_dir}/log.txt")
        message(FATAL_ERROR "no log.txt written in ${_dir}")
    endif()
endforeach()

file(READ "${_a}/log.txt" _loga)
file(READ "${_b}/log.txt" _logb)
file(READ "${_c}/log.txt" _logc)
file(READ "${_d}/log.txt" _logd)

# The log must actually contain something, or every comparison below is vacuous.
if(NOT _loga MATCHES "string\\.rep")
    message(FATAL_ERROR "canonical log does not look like an env log:\n${_loga}")
endif()

# No raw pointers, and no site, anywhere.
if(_loga MATCHES "0x[0-9A-Fa-f][0-9A-Fa-f]+" OR _loga MATCHES "table: [0-9A-Fa-f]+")
    message(FATAL_ERROR "canonical log still contains a raw address:\n${_loga}")
endif()
if(_loga MATCHES "pc=")
    message(FATAL_ERROR "canonical log still contains pc=:\n${_loga}")
endif()
if(NOT _loga MATCHES "table#1")
    message(FATAL_ERROR "canonical log has no table ordinal:\n${_loga}")
endif()

# 1. Same behaviour, different layout -> identical.
if(NOT _loga STREQUAL _logb)
    message(FATAL_ERROR
        "A and B have the same behaviour but their canonical logs differ.\n"
        "--- A ---\n${_loga}\n--- B ---\n${_logb}")
endif()

# 2. A changed value must still show. Without this, a mode that emitted nothing
#    would pass check 1 and be worse than useless.
if(_loga STREQUAL _logc)
    message(FATAL_ERROR
        "A and C differ in behaviour but their canonical logs are identical -- "
        "the mode is hiding real changes.\n--- A ---\n${_loga}")
endif()

# 3. A changed IDENTITY must still show, even though every value printed is the
#    same. This is what ordinals buy over address-blanking.
if(_loga STREQUAL _logd)
    message(FATAL_ERROR
        "A and D differ only in object identity and the canonical logs are "
        "identical -- ordinals are not tracking identity.\n--- A ---\n${_loga}")
endif()

# 4. A run that ends in an UNPROTECTED error writes a stack backtrace, and the
#    frames are written "<chunk>:<line>" with nothing after the number -- a
#    different shape from the "<chunk>:<line>:" prefix inside a message. The
#    first version of this mode canonicalised only the second, so an erroring
#    run still diffed on every frame. Reported from a real A/B where a 199-line
#    shift produced 14 spurious differences and flipped the verdict.
#
#    The two programs below differ only by 40 leading comment lines, so every
#    frame moves and nothing else does.
set(_e "${WORK_DIR}/e")
set(_f "${WORK_DIR}/f")
foreach(_dir "${_e}" "${_f}")
    file(MAKE_DIRECTORY "${_dir}")
endforeach()

set(_boom
"local function inner() error(\"kaboom\") end
local function middle() inner() end
local function outer() middle() end
print(string.rep(\"x\", 2))
outer()
")
file(WRITE "${_e}/build.lua" "${_boom}")
set(_pad "")
foreach(_i RANGE 1 40)
    string(APPEND _pad "-- pad ${_i}\n")
endforeach()
file(WRITE "${_f}/build.lua" "${_pad}${_boom}")

foreach(_dir "${_e}" "${_f}")
    # A failing script makes the process exit non-zero; that is the point here,
    # so the result is not checked. The log still has to be written.
    execute_process(
        COMMAND "${EXECUTABLE}" --envdump-canonical --capture-dir "${_dir}" "${_dir}/build.lua"
        WORKING_DIRECTORY "${_dir}"
        OUTPUT_VARIABLE _out
        ERROR_VARIABLE _err
        RESULT_VARIABLE _res)
    if(NOT EXISTS "${_dir}/log.txt")
        message(FATAL_ERROR "no log.txt written in ${_dir}:\n${_out}\n${_err}")
    endif()
endforeach()

file(READ "${_e}/log.txt" _loge)
file(READ "${_f}/log.txt" _logf)

# The backtrace has to actually be there, or this check proves nothing.
if(NOT _loge MATCHES "stack backtrace")
    message(FATAL_ERROR
        "the erroring run wrote no backtrace, so the frame check is vacuous:\n${_loge}")
endif()
# And no frame may carry a raw line number.
if(_loge MATCHES "build\\.lua:[0-9]")
    message(FATAL_ERROR
        "a backtrace frame still carries a line number:\n${_loge}")
endif()
if(NOT _loge STREQUAL _logf)
    message(FATAL_ERROR
        "two erroring builds that differ only in layout produced different "
        "canonical logs.\n--- E ---\n${_loge}\n--- F ---\n${_logf}")
endif()

message(STATUS "envdump-canonical: A==B, A!=C, A!=D, E==F (backtrace) as required")
