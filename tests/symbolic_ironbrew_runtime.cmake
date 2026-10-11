# *** THE SYMBOLIC ENGINE DEVIRTUALIZES A REAL OBFUSCATOR. ***
#
# tests/fixtures/symbolic_ironbrew_obfuscated.lua is IronBrew 2.7.0's output for
# symbolic_ironbrew_source.lua: every function of the source runs inside
# IronBrew's VM, with its control-flow mutations and super-operators. The
# setup names the VM's context (found with symbolic.profile, see its header)
# and lets the engine run, exploring the branches the run does not take.
#
# Required: the program runs exactly as without the debugger, and the Luau
# symbolic.decompile(1) produces -- written with writefile from the end-of-run
# handler -- parses, and contains the source's statements, recovered from the
# virtual instruction stream. Each check below is one line of the source:
#
#   fib:            if n < 2 then return n end; return fib(n - 1) + fib(n - 2)
#   Account.new:    balance or 0 (the 0 side only exists speculatively)
#   withdraw:       return false, "insufficient"
#   counter:        the closure updating its captured c through the upvalue
#   main:           function greet(...) (a global)
if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED OBFUSCATED OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, OBFUSCATED, SETUP and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

function(run out_var)
    execute_process(
        COMMAND "${EXECUTABLE}" ${ARGN}
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 300
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "run (${ARGN}) failed (${result})\n${stdout}\n${stderr}")
    endif()
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

run(original --executor "${SOURCE}")
run(obfuscated --executor "${OBFUSCATED}")
run(devirtualized --debugger "${SETUP}" --executor "${OBFUSCATED}")

if(NOT original STREQUAL obfuscated)
    message(FATAL_ERROR "the obfuscated build does not behave like its source here:\n${original}\n---\n${obfuscated}")
endif()

string(FIND "${devirtualized}" "[sym] listing begin" listing_at)
if(listing_at EQUAL -1)
    message(FATAL_ERROR "the setup never printed its listing\n${devirtualized}")
endif()
string(SUBSTRING "${devirtualized}" 0 ${listing_at} before_listing)
string(REGEX REPLACE "\\[sym\\][^\n]*\n" "" guest_output "${before_listing}")
if(NOT guest_output STREQUAL obfuscated)
    message(FATAL_ERROR "symbolic execution changed what the program did:\n${obfuscated}\n---\n${guest_output}")
endif()

string(REGEX MATCH "\\[sym\\] explorations ([0-9]+) ([^\n]*)" summary "${devirtualized}")
if(CMAKE_MATCH_1 LESS 5)
    message(FATAL_ERROR "only ${CMAKE_MATCH_1} branches were explored (${CMAKE_MATCH_2})")
endif()
string(FIND "${CMAKE_MATCH_2}" "debugger-code" bad)
if(NOT bad EQUAL -1)
    message(FATAL_ERROR "a speculative path ran into debugger code (${CMAKE_MATCH_2})")
endif()

foreach(expected
        "if Stk0 < 2 then"
        "local Stk2 = Stk0 - 1"
        "local Stk3 = Stk0 - 2"
        "Stk1 += Stk2"
        "\tStk4 = 0\n"
        "Stk3 = \"insufficient\""
        "return Stk2, Stk3"
        "Up[0] = Stk1"
        "_Stk_0 = Stk1"
        "Env.greet = Stk4"
        "local Stk0 = arg1")
    string(FIND "${devirtualized}" "${expected}" at)
    if(at EQUAL -1)
        string(SUBSTRING "${devirtualized}" ${listing_at} -1 listing)
        message(FATAL_ERROR "the devirtualized listing is missing:\n  ${expected}\n\n${listing}")
    endif()
endforeach()
string(SUBSTRING "${devirtualized}" ${listing_at} -1 listing)
# The VM building a function: a closure of a virtual function, named V<n>.
if(NOT listing MATCHES "= V[0-9]+\n")
    message(FATAL_ERROR "no virtual closure was recovered:\n${listing}")
endif()
# Rebuilt from the log alone: fib's repeated subtrees are functions (blocks
# of 20+ instructions seen twice or more), its descent is a loop on the jcc
# that splits it, and the source's `repeat acc2 = acc2 - 3 until acc2 < 20`
# comes back as itself (on an explored path, where it ran 15 times; the main
# chunk's register file is written inside functions too, so its registers are
# globals and the decrement is spelled out).
foreach(pattern
        "\n-- F1: [0-9]+ instructions, called [0-9]+ times\nfunction F1\\("
        "\n[\t]*until Stk0 < 2\n"
        "repeat\n[\t]*Stk([0-9]+) (-= 3|= Stk[0-9]+ - 3)\n[\t]*until Stk[0-9]+ < 20\n")
    if(NOT listing MATCHES "${pattern}")
        message(FATAL_ERROR "the listing has no ${pattern}:\n${listing}")
    endif()
endforeach()
# A store into a table the virtual program holds in a vreg (Account.__index =
# Account, self.balance = ...) is storage, not an event: only declared
# containers (Stk, Up, Env) make one.
if(listing MATCHES "\n[\t]*Stk[0-9]+(\\.[A-Za-z_]+|\\[[^]\n]+\\]) = ")
    message(FATAL_ERROR "a store into undeclared storage is a statement:\n${listing}")
endif()
# The file the handler wrote (writefile is rooted at workspace/) is the
# listing, and it is Luau.
if(NOT EXISTS "${WORK_DIR}/workspace/devirtualized.lua")
    message(FATAL_ERROR "the handler never wrote devirtualized.lua")
endif()
file(READ "${WORK_DIR}/workspace/devirtualized.lua" written)
string(REPLACE "\r\n" "\n" written "${written}")
string(FIND "${listing}" "${written}" same)
if(same EQUAL -1)
    message(FATAL_ERROR "devirtualized.lua is not the printed listing:\n${written}")
endif()
run(parsed --decompile "${WORK_DIR}/workspace/devirtualized.lua")
message(STATUS "symbolic ironbrew: ${summary}; listing recovered the source's statements")
