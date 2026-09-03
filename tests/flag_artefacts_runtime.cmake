# *** THE SECOND BATCH OF FLAGS NOTHING PASSED. ***
#
# Continues custom-luau-flag-behaviour-runtime and custom-luau-capture-flags-runtime.
# Each of these was among the 25 flags (of 53) that no test supplied any argument
# for. Each one here writes a documented artefact or has a documented, observable
# effect, so each is cheap to pin and would otherwise rot unnoticed.
#
# STILL NOT COVERED after this, and why -- so the next person does not have to
# rediscover the list:
#   --interactive          needs a live stdin; the REPL cannot be driven here
#   --sandbox/--no-sandbox no observable difference found from Lua in a short
#                          probe; the effect is on Luau sandboxing internals and
#                          on where debugger file writes may land
#   --spoof-source         implied by --spoof-lines (which IS covered); its own
#                          effect is on a loadstring chunk's short_src and needs
#                          a more careful probe than a smoke test
#   --capture-substitute   needs a sha256 of a chunk plus a replacement file
#   --capture-watch        only meaningful together with --capture-profile
#   --capture-sample-frames / --capture-string-limit
#                          numeric modifiers of other flags, not independently
#                          observable
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

# --- -e / --execute ------------------------------------------------------------
execute_process(COMMAND "${EXECUTABLE}" -e "print('FROM-E')"
    OUTPUT_VARIABLE e_out ERROR_VARIABLE e_err RESULT_VARIABLE e_res TIMEOUT 60)
if(NOT e_res EQUAL 0 OR NOT "${e_out}${e_err}" MATCHES "FROM-E")
    message(FATAL_ERROR "-e no longer executes source text (${e_res}):\n${e_out}${e_err}")
endif()
execute_process(COMMAND "${EXECUTABLE}" --execute "print('FROM-EXECUTE')"
    OUTPUT_VARIABLE l_out ERROR_VARIABLE l_err TIMEOUT 60)
if(NOT "${l_out}${l_err}" MATCHES "FROM-EXECUTE")
    message(FATAL_ERROR "--execute, the long form of -e, no longer works:\n${l_out}${l_err}")
endif()

# --- --slow-wait ---------------------------------------------------------------
# Documented as giving wait() its MEASURED Roblox duration of 34.2ms instead of
# resuming as soon as possible. Without it a single wait() is effectively free.
file(WRITE "${WORK_DIR}/wait.luau" [==[
local start = os.clock()
wait()
print("ELAPSED " .. math.floor((os.clock() - start) * 1000))
]==])
execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/wait.luau"
    OUTPUT_VARIABLE fast_out ERROR_VARIABLE fast_err TIMEOUT 60)
execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService --slow-wait
            "${WORK_DIR}/wait.luau"
    OUTPUT_VARIABLE slow_out ERROR_VARIABLE slow_err TIMEOUT 60)
if(NOT "${fast_out}${fast_err}" MATCHES "ELAPSED ([0-9]+)")
    message(FATAL_ERROR "the wait probe printed nothing:\n${fast_out}${fast_err}")
endif()
set(fast_ms "${CMAKE_MATCH_1}")
if(NOT "${slow_out}${slow_err}" MATCHES "ELAPSED ([0-9]+)")
    message(FATAL_ERROR "the --slow-wait probe printed nothing:\n${slow_out}${slow_err}")
endif()
set(slow_ms "${CMAKE_MATCH_1}")
# 34.2ms documented; allow slack for a loaded machine but require it to be
# clearly slower than the default, which is what the flag is FOR.
if(slow_ms LESS 25)
    message(FATAL_ERROR
        "--slow-wait produced a ${slow_ms}ms wait; the documented Roblox "
        "duration is 34.2ms:\n${slow_out}${slow_err}")
endif()
if(NOT fast_ms LESS slow_ms)
    message(FATAL_ERROR
        "--slow-wait (${slow_ms}ms) is not slower than the default (${fast_ms}ms), "
        "so the flag is doing nothing")
endif()

# --- artefact-producing flags ----------------------------------------------------
file(WRITE "${WORK_DIR}/work.luau" [==[
local u = 0
local function f() u = u + 1 return u end
for i = 1, 3000 do f() end
print("WORK-DONE " .. u)
]==])

# --capture-profile <ms> -> profile.txt
execute_process(
    COMMAND "${EXECUTABLE}" --capture-profile 1 "${WORK_DIR}/work.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE p_out ERROR_VARIABLE p_err TIMEOUT 60)
if(NOT EXISTS "${WORK_DIR}/profile.txt")
    message(FATAL_ERROR "--capture-profile wrote no profile.txt:\n${p_out}${p_err}")
endif()

# --capture-trace <n> -> trace.txt
execute_process(
    COMMAND "${EXECUTABLE}" --capture-trace 0 "${WORK_DIR}/work.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE t_out ERROR_VARIABLE t_err TIMEOUT 60)
if(NOT EXISTS "${WORK_DIR}/trace.txt")
    message(FATAL_ERROR "--capture-trace wrote no trace.txt:\n${t_out}${t_err}")
endif()

# --capture-status <file> -> machine-readable outcome
execute_process(
    COMMAND "${EXECUTABLE}" --capture-status "${WORK_DIR}/status.json"
            "${WORK_DIR}/work.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE s_out ERROR_VARIABLE s_err TIMEOUT 60)
if(NOT EXISTS "${WORK_DIR}/status.json")
    message(FATAL_ERROR "--capture-status wrote no status file:\n${s_out}${s_err}")
endif()
file(READ "${WORK_DIR}/status.json" status_text)
# It is documented to record the outcome; a run that completed must say so,
# otherwise a consumer cannot distinguish success from a crash.
if(NOT status_text MATCHES "ran_ok")
    message(FATAL_ERROR
        "--capture-status did not record ran_ok for a clean run:\n${status_text}")
endif()

# --envdump-guest ALONE. Documented as "(implies --envdump)", so it must produce
# a log with no other envdump flag present -- the same shape of bug as
# --stop-on-chunk, which was inert unless another flag happened to be passed.
file(REMOVE "${WORK_DIR}/log.txt")
execute_process(
    COMMAND "${EXECUTABLE}" --envdump-guest "${WORK_DIR}/work.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE g_out ERROR_VARIABLE g_err TIMEOUT 60)
if(NOT EXISTS "${WORK_DIR}/log.txt")
    message(FATAL_ERROR
        "--envdump-guest wrote no log.txt on its own, but --help documents it as "
        "implying --envdump:\n${g_out}${g_err}")
endif()
file(SIZE "${WORK_DIR}/log.txt" log_size)
if(log_size EQUAL 0)
    message(FATAL_ERROR "--envdump-guest wrote an EMPTY log.txt")
endif()

message(STATUS "execute, slow-wait, capture-profile/trace/status and envdump-guest all behave")
