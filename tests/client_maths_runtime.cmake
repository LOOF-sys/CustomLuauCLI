# Every probe in tests/fixtures/client_maths/ against the answers a real client
# gave (Studio harness, 2026-10-16). Each <name>.lua prints one line per
# measurement; <name>.expected holds the client's lines verbatim, and every one
# of them must appear in this host's output.
#
#   fit1       CFrame constructors in all six Euler orders, fromAxisAngle,
#              Inverse, ToObjectSpace, the four Space transforms, ToEulerAngles
#              in all six orders, ToAxisAngle, Orthonormalize, AngleBetween,
#              FuzzyEq; Vector3 Dot/Cross/Angle/Unit/FuzzyEq/division;
#              Vector2 Dot/Cross/Angle/Unit/division; UDim2:Lerp's rounding.
#   fit2       the FuzzyEq rule over five magnitudes and seven tolerances for
#              Vector3, Vector2 and CFrame; asin through ToEulerAnglesXYZ and
#              acos through ToAxisAngle; AngleBetween in double.
#   fit3       the UCRT sinf/cosf (angles where they differ from the correctly
#              rounded value), FuzzyEq's default tolerance, a non-orthonormal
#              frame against itself, Vector3:Angle's axis sign.
#   battery    the math battery a Luraph v15.1 build runs, with its inputs.
#   lookat     CFrame.lookAt / lookAlong / new(pos, at), and their messages.
#   sweep      ~80 library functions called with nothing, by Luraph v15.1.
#   instances  signals, connections, a parent that was destroyed, a locked
#              Parent, RunService's member functions called with '.'.
#   normalize  utf8.nfc/nfdnormalize of Hangul jamo and syllables.
#   libkeys    the key set and pairs() order of every standard library.
#   metatables getmetatable/typeof/type of every userdata kind the sample probes.
#   iterators  the names and identities of the iterators pairs, ipairs, gmatch,
#              coroutine.wrap, utf8.codes and utf8.graphemes hand back.
#   names      debug.info(f, "slna") of the host functions a fingerprint reads.
#   graphemes  utf8.graphemes: the bounds rules over every i and j in -9..9,
#              how invalid UTF-8 splits, the Unicode version, every case of
#              17.0's GraphemeBreakTest.txt, and which pictographs join after
#              a ZWJ (a client is UAX #29 on Unicode 17.0.0).
#
# *** LEFT OUT, AND WHY. *** The rows below were measured and this host does
# NOT reproduce them; they are excluded rather than fudged (a tolerance picked
# to make two numbers agree is how a wrong rule gets frozen in):
#   - CFrame:Lerp of two rotations (13 of 26 rows; 1-3 ULP), and
#     fromRotationBetweenVectors on general vectors (1-3 ULP) plus two
#     antiparallel pairs (the sign of a zero). See rbxf::slerp and
#     rbxf::fromRotationBetween.
#   - AngleBetween, one row of 30: one double ULP, an acos difference.
#   - FuzzyEq of a deliberately non-orthonormal frame against the identity at
#     eps 0.005 (two rows, borderline).
#   - Path2D:GetBoundingRect's minimum corner (2 ULP; recorded at the
#     implementation).
#   - CFrame.new(p, p): the client's NaNs are -nan(ind), this host's nan.
#   - Context rows: game.Name, the plugin's debug/env keys.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR OR NOT DEFINED FIXTURES)
    message(FATAL_ERROR "EXECUTABLE, WORK_DIR and FIXTURES are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

set(failures "")
foreach(name fit1 fit2 fit3 battery lookat sweep instances normalize libkeys metatables iterators names graphemes)
    # Copied in so the script's chunk name, which the lookat messages carry,
    # is the same on every machine.
    configure_file("${FIXTURES}/${name}.lua" "${WORK_DIR}/${name}.lua" COPYONLY)
    execute_process(
        COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/${name}.lua"
        WORKING_DIRECTORY "${WORK_DIR}"
        OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
    if(NOT res EQUAL 0)
        message(FATAL_ERROR "${name}: run failed (${res}):\n${out}${err}")
    endif()
    # One output line per list entry, so a line is matched whole rather than
    # as a prefix of a longer one. ';' and the square brackets mean something
    # to a CMake list, so they are mapped the way the .expected files were
    # written: ';' -> '#', '[' -> '<', ']' -> '>'.
    string(REPLACE "\r\n" "\n" out "${out}")
    string(REPLACE ";" "#" out "${out}")
    string(REPLACE "[" "<" out "${out}")
    string(REPLACE "]" ">" out "${out}")
    string(REPLACE "\n" ";" got "${out}")
    file(STRINGS "${FIXTURES}/${name}.expected" expected_lines)
    set(missing 0)
    foreach(line IN LISTS expected_lines)
        list(FIND got "${line}" index)
        if(index EQUAL -1)
            math(EXPR missing "${missing} + 1")
            if(missing LESS 6)
                string(APPEND failures "\n  ${name}: ${line}")
            endif()
        endif()
    endforeach()
    list(LENGTH expected_lines total)
    if(missing GREATER 0)
        string(APPEND failures "\n  ${name}: ${missing} of ${total} client rows not reproduced")
    endif()
endforeach()

if(NOT failures STREQUAL "")
    message(FATAL_ERROR "This host no longer matches the captured client:${failures}")
endif()
