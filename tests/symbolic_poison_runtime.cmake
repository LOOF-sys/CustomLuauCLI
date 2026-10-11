# *** symbolic.tsym_remove AND symbolic.rh_poison: TAKING JUNK OUT. ***
#
# tests/fixtures/symbolic_poison_guest.luau routes junk through its context
# (V.decoy, formatted three times) and prints a real value whose history runs
#   print <- y = scratch.t - 3 <- scratch.t = x * 2 <- x = a + 1 <- a = V.a
# then V.b. Owner, 2026-10-11:
#
#   - tsym_remove(LX, location) removes the T-symbol status of a location at
#     one level. {V, "decoy"} before the loop: V.decoy is no longer context --
#     no vread, no vwrite, so no format call is an event -- while V.b still
#     is. A register by name (`a`, once it holds V.a): its value is concrete,
#     so the first print is no event at all.
#   - rh_poison(location, from, to, void) poisons history indices. When a C-sym
#     walk reaches a poisoned write it walks on to the end and uses everything
#     up, but surfaces nothing (void 0), only what came before the poisoned
#     write in the walk -- nearer the event (void 1) -- or only what lies after
#     it, farther back in history (void 2). The poisoned write itself never.
#     Poisoning scratch.t splits the first print's walk at the store; poisoning
#     register x (by name) splits it at x = a + 1. The second print and the
#     format calls never pass through either, and are untouched.
#   - symbolic.csymcb(1, cb) is handed each event with the exact pathway its
#     walk took, every step with its status -- surfaced, voided, the poisoned
#     write -- while the history is still there: the first print's walk is the
#     same eleven entries in every mode, split by status, and symbolic.history
#     from the callback shows the voided part (~).
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${SETUP}" setup_text)

function(count_of out_var text pattern)
    string(REGEX MATCHALL "${pattern}" found "${text}")
    list(LENGTH found n)
    set(${out_var} ${n} PARENT_SCOPE)
endfunction()

foreach(mode none remove slot0 slot1 slot2 reg1)
    string(REPLACE "POISON_MODE" "${mode}" text "${setup_text}")
    file(WRITE "${WORK_DIR}/setup_${mode}.luau" "${text}")
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${WORK_DIR}/setup_${mode}.luau" --executor "${GUEST}"
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err
        TIMEOUT 60
    )
    string(REPLACE "\r\n" "\n" out "${out}")
    # (the callback's own lines can fall between the program's two)
    if(NOT result EQUAL 0 OR NOT out MATCHES "y\t7\n" OR NOT out MATCHES "b\t9\n")
        message(FATAL_ERROR "${mode}: the run failed or changed what the program did (${result}):\n${out}\n${err}")
    endif()
    # bad arguments say what is accepted
    if(NOT out MATCHES "\\[bad void\\]\tfalse\t[^\n]*void is 0" OR NOT out MATCHES "\\[bad range\\]\tfalse\t[^\n]*0 <= from <= to")
        message(FATAL_ERROR "${mode}: rh_poison accepted a bad void or range:\n${out}")
    endif()
    count_of(prints "${out}" "\\[entry\\] call builtin:print CALL")
    count_of(formats "${out}" "\\[entry\\] call builtin:format CALL")
    count_of(adds "${out}" "\\[entry\\] op \\+ ADDK")
    set(has "")
    foreach(what "vread V.a" "vread V.b" "V.decoy" "store  SETTABLEKS" "op \\* MULK" "op - SUBK" "load  GETTABLEKS")
        if(out MATCHES "\\[entry\\] [^\n]*${what}")
            list(APPEND has "${what}")
        endif()
    endforeach()
    set(state "prints=${prints} formats=${formats} adds=${adds} has=${has}")
    if(mode STREQUAL "none")
        set(expected "prints=2 formats=3 adds=4 has=vread V.a;vread V.b;V.decoy;store  SETTABLEKS;op \\* MULK;op - SUBK;load  GETTABLEKS")
        set(voided "false\t0")
        set(pathway "surfaced surfaced=11 voided=0 poisoned=0")
        set(pathway_history "false")
    elseif(mode STREQUAL "remove")
        set(expected "prints=1 formats=0 adds=0 has=vread V.b")
        set(voided "false\t0")
        set(pathway "surfaced surfaced=4 voided=0 poisoned=0")
        set(pathway_history "false")
        if(NOT out MATCHES "\\[remove\\]\t1\n\\[remove again\\]\t0\n\\[remove level\\]\tfalse\t[^\n]*no level 2[^\n]*\n"
                OR NOT out MATCHES "\\[remove a\\]\t1\n")
            message(FATAL_ERROR "remove: tsym_remove reported something else:\n${out}")
        endif()
    elseif(mode STREQUAL "slot0")
        # the first print's walk: nothing of it surfaces
        set(expected "prints=1 formats=3 adds=3 has=vread V.b;V.decoy")
        set(voided "true\t1")
        set(pathway "voided surfaced=0 voided=10 poisoned=1")
        set(pathway_history "true")
    elseif(mode STREQUAL "slot1")
        # before the store: the print, y's sub and the load of scratch.t
        set(expected "prints=2 formats=3 adds=3 has=vread V.b;V.decoy;op - SUBK;load  GETTABLEKS")
        set(voided "true\t1")
        set(pathway "surfaced surfaced=7 voided=3 poisoned=1")
        set(pathway_history "true")
    elseif(mode STREQUAL "slot2")
        # after the store: x * 2, a + 1 and the read of V.a
        set(expected "prints=1 formats=3 adds=4 has=vread V.a;vread V.b;V.decoy;op \\* MULK")
        set(voided "true\t1")
        set(pathway "voided surfaced=3 voided=7 poisoned=1")
        set(pathway_history "true")
    else()
        # before x's write: everything down to x * 2; not x = a + 1, not V.a
        set(expected "prints=2 formats=3 adds=3 has=vread V.b;V.decoy;store  SETTABLEKS;op \\* MULK;op - SUBK;load  GETTABLEKS")
        set(voided "true\t1")
        set(pathway "surfaced surfaced=9 voided=1 poisoned=1")
        set(pathway_history "true")
    endif()
    if(NOT state STREQUAL expected)
        message(FATAL_ERROR "${mode}:\n  got      ${state}\n  expected ${expected}\n${out}")
    endif()
    if(NOT out MATCHES "\\[voided\\]\t${voided}\n")
        message(FATAL_ERROR "${mode}: expected [voided] ${voided}:\n${out}")
    endif()
    # the callback: the first print's walk, every step of it, by status -- and
    # y's history, while the callback runs, still showing what was voided (~)
    string(FIND "${out}" "[pathway] event=${pathway}\n[pathway history]\t${pathway_history}\n" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "${mode}: expected [pathway] event=${pathway}, history ~ ${pathway_history}:\n${out}")
    endif()
endforeach()
message(STATUS "symbolic poison: tsym_remove takes a slot or a register out of T-sym; rh_poison voids a walk's whole, before or after side")
