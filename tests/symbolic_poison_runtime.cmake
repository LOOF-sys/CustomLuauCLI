# *** symbolic.tsym_remove, symbolic.history_void AND symbolic.history_forget:
# TAKING JUNK OUT. ***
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
#   - history_void(location, mode, index) voids one history index (owner,
#     2026-10-12, replacing rh_poison's ranges and sides): index > 0 exact, 0
#     the latest write, -n the one n before it. When a C-sym walk reaches the
#     voided write it walks on to the end and uses everything up, but surfaces
#     nothing (mode 0), the history before the voided write without the event
#     (mode 1), or the same with the event (mode 2). The voided write itself
#     never, nor what lies between it and the event. Voiding scratch.t's
#     latest write (the store) splits the first print's walk there; voiding
#     register x's (by name) splits it at x = a + 1. The second print and the
#     format calls never pass through either, and are untouched.
#   - history_forget(LX, location, index) forgets one: a walk that reaches it
#     sees it voided and goes no further back on that branch. Forgetting the
#     store leaves the print, y = scratch.t - 3 and the load; x * 2, a + 1
#     and V.a are never walked.
#   - symbolic.csymcb(1, cb) is handed each event with the exact pathway its
#     walk took, every step with its status -- surfaced, voided, the poisoned
#     write, a forgotten one -- while the history is still there: the first
#     print's walk is the same eleven entries in every mode but forget, split
#     by status, and symbolic.history from the callback shows the voided part
#     (~).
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

foreach(mode none remove void0 void1 void2 reg1 forget)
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
    # bad arguments say what is accepted; rh_poison is gone
    foreach(check "\\[rh_poison gone\\]\ttrue\n" "\\[unwritten\\]\tfalse\t[^\n]*not been written yet; give an exact index"
            "\\[bad mode\\]\tfalse\t[^\n]*mode is 0" "\\[bad offset\\]\tfalse\t[^\n]*latest write is index 0, so -1 is before its first"
            "\\[bad forget\\]\tfalse\t[^\n]*so -2 is before its first" "\\[exact\\]\t1\n")
        if(NOT out MATCHES "${check}")
            message(FATAL_ERROR "${mode}: expected ${check}:\n${out}")
        endif()
    endforeach()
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
    # (the [exact] void of scratch.u, never written, is one poison in every mode)
    if(mode STREQUAL "none")
        set(expected "prints=2 formats=3 adds=4 has=vread V.a;vread V.b;V.decoy;store  SETTABLEKS;op \\* MULK;op - SUBK;load  GETTABLEKS")
        set(voided "false\t1\t0")
        set(pathway "surfaced surfaced=11 voided=0 poisoned=0 forgotten=0")
        set(pathway_history "false")
    elseif(mode STREQUAL "remove")
        set(expected "prints=1 formats=0 adds=0 has=vread V.b")
        set(voided "false\t1\t0")
        set(pathway "surfaced surfaced=4 voided=0 poisoned=0 forgotten=0")
        set(pathway_history "false")
        if(NOT out MATCHES "\\[remove\\]\t1\n\\[remove again\\]\t0\n\\[remove level\\]\tfalse\t[^\n]*no level 2[^\n]*\n"
                OR NOT out MATCHES "\\[remove a\\]\t1\n")
            message(FATAL_ERROR "remove: tsym_remove reported something else:\n${out}")
        endif()
    elseif(mode STREQUAL "void0")
        # the first print's walk: nothing of it surfaces
        set(expected "prints=1 formats=3 adds=3 has=vread V.b;V.decoy")
        set(voided "true\t2\t0")
        set(pathway "voided surfaced=0 voided=10 poisoned=1 forgotten=0")
        set(pathway_history "true")
    elseif(mode STREQUAL "void1")
        # before the store: x * 2, a + 1 and the read of V.a -- not the print
        set(expected "prints=1 formats=3 adds=4 has=vread V.a;vread V.b;V.decoy;op \\* MULK")
        set(voided "true\t2\t0")
        set(pathway "voided surfaced=3 voided=7 poisoned=1 forgotten=0")
        set(pathway_history "true")
    elseif(mode STREQUAL "void2")
        # the same, and the print
        set(expected "prints=2 formats=3 adds=4 has=vread V.a;vread V.b;V.decoy;op \\* MULK")
        set(voided "true\t2\t0")
        set(pathway "surfaced surfaced=4 voided=6 poisoned=1 forgotten=0")
        set(pathway_history "true")
    elseif(mode STREQUAL "reg1")
        # before x's write: the read of V.a alone
        set(expected "prints=1 formats=3 adds=3 has=vread V.a;vread V.b;V.decoy")
        set(voided "true\t2\t0")
        set(pathway "voided surfaced=1 voided=9 poisoned=1 forgotten=0")
        set(pathway_history "true")
    else()
        # the store forgotten: the print, y's sub and the load; nothing behind
        # the store is walked
        set(expected "prints=2 formats=3 adds=3 has=vread V.b;V.decoy;op - SUBK;load  GETTABLEKS")
        set(voided "true\t1\t1")
        set(pathway "surfaced surfaced=7 voided=0 poisoned=0 forgotten=1")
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
message(STATUS "symbolic poison: tsym_remove takes a slot or a register out of T-sym; history_void voids a walk or keeps what came before the write; history_forget ends a branch")
