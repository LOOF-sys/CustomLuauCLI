# *** C-SYM FOLLOWS EVERY REGISTER'S, TABLE INDEX'S AND BUFFER BIT'S HISTORY. ***
#
# tests/fixtures/symbolic_history_guest.luau computes ordinary locals before
# any vread and combines them with vregs. Every register write is indexed
# (R3[2]) and linked to the exact states of what it read, so the slice of each
# vwrite reaches back to the constants:
#
#   - V[2]'s slice has load(3) -> mul(.., 5) -> add(.., 1): the history of j
#   - a C call is call(callee, R[i]...) with its argument's history
#   - `a = 123` is emitted for V[4] while a's first state (load(0)), which b
#     was copied from, is left alone and emitted only with V[5]
#   - j's history, emitted with V[2], is not emitted again for V[6]
#   - symbolic.history(1) prints a register's history as
#     R1: load(3)[0]!->mul(R1[0], 5)[1]!  (! = already C-symbolized), and
#     {n} -- the later entries that read a state -- while it is in memory
#   - every table index has its own history, T3[13]: load(R7[3])[0]{1}, and a
#     read names the write it came from, load(T3[13][0])
#   - every written buffer bit, per write: B4[16]: load(16, R13[0])[0]; a read
#     at an offset no write started at (byte 3) links to the write covering it,
#     a read over two writes to both, writebits is load(R[count], R[value])
#   - table.sort, table.remove and table.move write slots: list[1] from list[4]
#     after the sort, list[4] = load(nil) after the remove, dest[11] from list[2]
#   - a store into a table that came out of a vreg is not an event; the vwrite
#     that reads it back carries it in its slice
#   - history cannot be turned off, and disabling the engine clears it
#   - a state nothing references is destroyed when it is replaced (the churn
#     loop), and no entry is ever freed while reachable (SYMBOLIC_RCCHECK)
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${GUEST}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE plain
    ERROR_VARIABLE plain_err
    TIMEOUT 120
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the plain run failed (${result})\n${plain}\n${plain_err}")
endif()
string(REPLACE "\r\n" "\n" plain "${plain}")
# With SYMBOLIC_RCCHECK every entry freed by its count is first checked to be
# unreachable by a full trace; a violation is printed and the entry kept.
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env SYMBOLIC_RCCHECK=1
        "${EXECUTABLE}" --debugger "${SETUP}" --executor "${GUEST}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE traced
    ERROR_VARIABLE traced_err
    TIMEOUT 120
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the checked run failed (${result})\n${traced}\n${traced_err}")
endif()
string(REPLACE "\r\n" "\n" traced "${traced}")
if(traced_err MATCHES "reference count bug")
    message(FATAL_ERROR "an entry was freed while still reachable:\n${traced_err}")
endif()

macro(expect_match what pattern text)
    if(NOT "${text}" MATCHES "${pattern}")
        message(FATAL_ERROR "${what}: no match for ${pattern}\n${text}")
    endif()
endmacro()

# the program is unchanged
string(REGEX MATCHALL "(objects|probe)\t[^\n]*" guest_plain "${plain}")
string(REGEX MATCHALL "(objects|probe)\t[^\n]*" guest_traced "${traced}")
list(LENGTH guest_plain guest_lines)
if(NOT guest_lines EQUAL 2 OR NOT guest_plain STREQUAL guest_traced)
    message(FATAL_ERROR "the engine changed what the program did:\n${guest_plain}\n---\n${guest_traced}")
endif()

# history is the extraction: it cannot be turned off
expect_match("history = false is refused" "\\[history off\\]\tfalse\t[^\n]*history cannot be turned off" "${traced}")

# Reference counting: the churn loop's 20000 replaced states were destroyed by
# count (a reclaim runs once 4096 are waiting, so up to 4095 may still be).
if(NOT traced MATCHES "\\[rc\\] freed=([0-9]+)")
    message(FATAL_ERROR "no reference-count report:\n${traced}")
endif()
if(CMAKE_MATCH_1 LESS 15904)
    message(FATAL_ERROR "only ${CMAKE_MATCH_1} entries were freed by count; the churn loop alone replaced 20000 states")
endif()

string(FIND "${traced}" "[entries]" at)
string(SUBSTRING "${traced}" ${at} -1 after)
string(FIND "${after}" "[listing]" listing_at)
string(SUBSTRING "${after}" 0 ${listing_at} entries)
string(SUBSTRING "${after}" ${listing_at} -1 listing)
string(FIND "${traced}" "[entries]" history_end)
string(SUBSTRING "${traced}" 0 ${history_end} histories)

# V[2]: j's history, back to the constant
expect_match("load(3) is in V[2]'s slice" "history (R[0-9]+)\\[0\\] load\\(3\\)" "${entries}")
expect_match("mul reads load(3)'s state" "history R[0-9]+\\[1\\] mul\\(R[0-9]+\\[0\\]<#[0-9]+>, 5\\)" "${entries}")
expect_match("add reads mul's state" "history R[0-9]+\\[0\\] add\\(R[0-9]+\\[1\\]<#[0-9]+>, 1\\)" "${entries}")
# a C call: callee and argument, each traced
expect_match("the call and its argument" "history R[0-9]+\\[[0-9]+\\] call\\(R[0-9]+\\[[0-9]+\\]<#[0-9]+>, R[0-9]+\\[[0-9]+\\]<#[0-9]+>\\)" "${entries}")
expect_match("the callee's history" "history R[0-9]+\\[[0-9]+\\] load\\(global tostring\\)" "${entries}")
expect_match("the argument's history" "history R[0-9]+\\[[0-9]+\\] load\\(7\\)" "${entries}")

# preserved branch: an event is emitted first, then the history it reached, so
# a = 123 comes out in V[4]'s group and a's first state only in V[5]'s
string(FIND "${entries}" "load(123)" at_123)
string(FIND "${entries}" "V[4](" at_v4)
string(FIND "${entries}" "load(0)" at_0)
string(FIND "${entries}" "V[5](" at_v5)
if(at_123 EQUAL -1 OR at_0 EQUAL -1 OR NOT at_v4 LESS at_123 OR NOT at_123 LESS at_v5 OR NOT at_v5 LESS at_0)
    message(FATAL_ERROR "a's first state was not kept for b (load(123)@${at_123} V[4]@${at_v4} load(0)@${at_0} V[5]@${at_v5}):\n${entries}")
endif()

# no reuse: j's add is emitted once although V[2] and V[6] both use it
string(REGEX MATCHALL "history R[0-9]+\\[0\\] add\\(R[0-9]+\\[1\\]" adds "${entries}")
list(LENGTH adds add_count)
if(NOT add_count EQUAL 1)
    message(FATAL_ERROR "j's history was emitted ${add_count} times:\n${entries}")
endif()

# symbolic.history: the user-facing format. A register is R7; one of an
# activation other than the one the walk started in also says which, R7/17.
# (It said the call depth too, R7@2, until the owner withdrew levels.)
expect_match("history of j" "\\[history j\\]\n(R[0-9/]+): add\\((R[0-9/]+)\\[1\\], 1\\)\\[0\\]!\n(R[0-9/]+): load\\(3\\)\\[0\\]!->mul\\(R[0-9/]+\\[0\\], 5\\)\\[1\\]!" "${traced}")
expect_match("history of q" "\\[history q\\]\n[^\n]*call\\(tostring, R[0-9/]+\\[[0-9]+\\]\\)" "${traced}")
expect_match("history of b" "\\[history b\\]\n[^\n]*load\\(R[0-9/]+\\[[0-9]+\\]\\)[^\n]*\nR[0-9/]+: [^\n]*load\\(0\\)" "${traced}")

# every table index has its own history; {n} counts the entries that read it
expect_match("t[13]'s history" "\\[object t\\]\nT[0-9]+\\[13\\]: load\\(R[0-9/]+\\[[0-9]+\\]\\)\\[0\\]\\{1\\}\n" "${histories}")
expect_match("t.name's history" "\nT[0-9]+\\[\"name\"\\]: load\\(R[0-9/]+\\[[0-9]+\\]\\)\\[0\\]\\{0\\}\n" "${histories}")
expect_match("the read of t[13]" "\\[history got\\]\nR[0-9/]+: [^\n]*load\\(T[0-9]+\\[13\\]\\[0\\]\\)\\[[0-9]+\\]\\{[0-9]+\\}" "${histories}")

# every written buffer bit, per write: B[first bit]: load(bitwidth, value)
expect_match("buffer write" "\nB[0-9]+\\[0\\]: load\\(8, R[0-9/]+\\[[0-9]+\\]\\)\\[0\\]\\{1\\}\n" "${histories}")
expect_match("buffer read" "\\[history byte\\]\n[^\n]*call\\(buffer\\.readu8\\[B[0-9]+\\[0\\]\\[0\\]\\], R[0-9/]+\\[[0-9]+\\], R[0-9/]+\\[[0-9]+\\]\\)" "${histories}")
expect_match("a read inside a write" "\\[history mid\\]\n[^\n]*call\\(buffer\\.readu8\\[B[0-9]+\\[16\\]\\[0\\]\\]" "${histories}")
expect_match("the write it is inside" "\nB[0-9]+\\[16\\]: load\\(16, R[0-9/]+\\[[0-9]+\\]\\)\\[0\\]" "${histories}")
expect_match("writebits" "\nB[0-9]+\\[96\\]: load\\(R[0-9/]+\\[[0-9]+\\], R[0-9/]+\\[[0-9]+\\]\\)\\[0\\]" "${histories}")
expect_match("readbits' byte" "\\[history bits\\]\n[^\n]*call\\(buffer\\.readu8\\[B[0-9]+\\[96\\]\\[0\\]\\]" "${histories}")
expect_match("a read over two writes" "\\[history word\\]\n[^\n]*call\\(buffer\\.readu32\\[B[0-9]+\\[32\\]\\[0\\], B[0-9]+\\[40\\]\\[0\\]\\]" "${histories}")

# the table library writes slots: sort, remove (shift and nil), move
expect_match("sort" "\nT[0-9]+\\[1\\]: load\\(R[0-9/]+\\[[0-9]+\\]\\)\\[0\\]\\{[0-9]+\\}->load\\(T[0-9]+\\[4\\]\\[0\\]\\)\\[1\\]\\{2\\}\n" "${histories}")
expect_match("remove" "\nT[0-9]+\\[4\\]: load\\(R[0-9/]+\\[[0-9]+\\]\\)\\[0\\]\\{1\\}->load\\(T[0-9]+\\[3\\]\\[0\\]\\)\\[1\\]\\{1\\}->load\\(nil\\)\\[2\\]\\{0\\}\n" "${histories}")
expect_match("the value remove took" "\\[history removed\\]\n[^\n]*call\\(table\\.remove\\[T[0-9]+\\[2\\]\\[1\\]\\], R[0-9/]+\\[[0-9]+\\], R[0-9/]+\\[[0-9]+\\]\\)" "${histories}")
expect_match("move" "\\[object dest\\]\nT[0-9]+\\[11\\]: load\\(T[0-9]+\\[2\\]\\[2\\]\\)\\[0\\]\\{1\\}\n" "${histories}")

# a store into a table that came out of a vreg: no event of its own, in V[10]'s slice
if(entries MATCHES "\n#[0-9]+ store ")
    message(FATAL_ERROR "a store into undeclared storage was an event:\n${entries}")
endif()
expect_match("the store reached through the slot" "\n#[0-9]+ history T[0-9]+\\[\"x\"\\]\\[0\\] load\\(R[0-9]+\\[[0-9]+\\]<#[0-9]+>\\)" "${entries}")
expect_match("the vwrite that read it" "V10 = V1 \\+ V9\\.x" "${listing}")
if(listing MATCHES "V9\\.x = ")
    message(FATAL_ERROR "the store into V9's table is a statement:\n${listing}")
endif()

# history lives while the engine is enabled
expect_match("history while enabled" "\\[enabled\\] slots=[1-9][0-9]* buffers=1 runs=[1-9]" "${traced}")
expect_match("history cleared when disabled" "\\[disabled\\] slots=0 buffers=0 runs=0" "${traced}")
message(STATUS "symbolic history: slices reach constants through registers, table indices and buffer bits; branches are kept; nothing is emitted twice")
