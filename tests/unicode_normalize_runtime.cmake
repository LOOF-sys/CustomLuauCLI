# utf8.nfcnormalize / utf8.nfdnormalize do NOT follow Unicode, and the ways they
# differ are load-bearing: a Luraph v14.8 sample calls both and digests the
# answers, so a "more correct" result is a wrong digest.
#
# Captured 2026-09-03 from a real client through the Studio harness (probes
# NORM1, NORM2, NORM3). Ten of seventeen rows were wrong here before this.
# Three separate deviations, each measured, none of them a rounding detail:
#
#  1. nfdnormalize writes a NUL CODEPOINT after expanding a SINGLETON -- a
#     codepoint whose primary canonical decomposition is one codepoint. It is
#     positional, one per singleton, not a terminator:
#         "a" U+2126 "b"  ->  61 CE A9 00 62
#         U+2126 U+212B   ->  CE A9 00 41 CC 8A 00
#     A non-singleton gets none (U+00E9 -> 65 CC 81). utf8.len COUNTS the NUL and
#     nfd(nfd(x)) keeps it, so it is a real codepoint, not a stray byte.
#  2. nfcnormalize never expands a singleton at all, so U+212B stays U+212B
#     where Unicode says U+00C5.
#  3. NEITHER direction does canonical ordering: "q" U+0307 U+0331 comes back
#     unchanged, though U+0331 has the lower combining class.
#
# *** DO NOT "FIX" ANY OF THESE TOWARD THE STANDARD. *** They are what the
# client returns. The implementation that got them wrong was verified against
# Python's unicodedata over 14,426 strings -- an oracle that is the STANDARD
# rather than the emulated system, so it agreed on all 14,426 and still differed
# from a client on ten of seventeen. See docs/ROBLOX_EMULATION.md.
#
# The probe deliberately uses NO column padding: an earlier version aligned the
# columns with %-16s/%-24s and the expectations below had to reproduce the pad
# widths exactly, which is a transcription bug waiting to happen and was one.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/norm.lua"
"local out = {}
local function say(s) out[#out + 1] = \"UN| \" .. s end
local function h(s)
    local p = {}
    for i = 1, #s do p[#p + 1] = string.format(\"%02X\", string.byte(s, i)) end
    return table.concat(p, \" \")
end
local function t(label, s)
    local d, c = utf8.nfdnormalize(s), utf8.nfcnormalize(s)
    say(string.format(\"%s nfd(%d)=%s nfc(%d)=%s\", label, #d, h(d), #c, h(c)))
end
t(\"angstrom\", utf8.char(0x212B))
t(\"ohm\", utf8.char(0x2126))
t(\"cjk-compat\", utf8.char(0xFA00))
t(\"grave\", utf8.char(0x0340))
t(\"semicolon\", utf8.char(0x037E))
t(\"two-single\", utf8.char(0x2126) .. utf8.char(0x212B))
t(\"single-ascii\", \"a\" .. utf8.char(0x2126) .. \"b\")
t(\"eacute\", utf8.char(0x00E9))
t(\"U-diaeresis\", utf8.char(0x01D5))
t(\"hangul\", utf8.char(0xAC01))
t(\"ligature-fi\", utf8.char(0xFB01))
t(\"multi-comb\", \"q\" .. utf8.char(0x0307) .. utf8.char(0x0331))
local d = utf8.nfdnormalize(utf8.char(0x212B))
say(\"nul-is-a-codepoint len=\" .. #d .. \" last=\" .. string.byte(d, #d)
    .. \" utf8.len=\" .. tostring(utf8.len(d)))
say(\"idempotent \" .. #utf8.nfdnormalize(d) .. \" \"
    .. #utf8.nfdnormalize(utf8.nfdnormalize(d)))
local ok, err = pcall(utf8.nfcnormalize, string.char(0xFF, 0xFE))
say(\"invalid-utf8 \" .. tostring(ok) .. \" \" .. tostring(err))
print(table.concat(out, string.char(10)))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/norm.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()

set(all "${out}${err}")

string(REGEX MATCHALL "UN\\| " rows "${all}")
list(LENGTH rows row_count)
if(NOT row_count EQUAL 15)
    message(FATAL_ERROR
        "expected exactly 15 probe rows, got ${row_count} -- the script died "
        "early and the assertions below prove nothing:\n${all}")
endif()

foreach(expected
        # singletons: expanded, then a NUL -- and NOT touched by nfc
        "UN| angstrom nfd(4)=41 CC 8A 00 nfc(3)=E2 84 AB"
        "UN| ohm nfd(3)=CE A9 00 nfc(3)=E2 84 A6"
        "UN| cjk-compat nfd(4)=E5 88 87 00 nfc(3)=EF A8 80"
        "UN| grave nfd(3)=CC 80 00 nfc(2)=CD 80"
        "UN| semicolon nfd(2)=3B 00 nfc(2)=CD BE"
        # one NUL per singleton, POSITIONAL rather than trailing
        "UN| two-single nfd(7)=CE A9 00 41 CC 8A 00 nfc(6)=E2 84 A6 E2 84 AB"
        "UN| single-ascii nfd(5)=61 CE A9 00 62 nfc(5)=61 E2 84 A6 62"
        # non-singletons get NO nul, and still compose/decompose normally
        "UN| eacute nfd(3)=65 CC 81 nfc(2)=C3 A9"
        "UN| U-diaeresis nfd(5)=55 CC 88 CC 84 nfc(2)=C7 95"
        "UN| hangul nfd(9)=E1 84 80 E1 85 A1 E1 86 A8 nfc(3)=EA B0 81"
        # compatibility-only mappings are untouched by both
        "UN| ligature-fi nfd(3)=EF AC 81 nfc(3)=EF AC 81"
        # no canonical ordering, in either direction
        "UN| multi-comb nfd(5)=71 CC 87 CC B1 nfc(5)=71 CC 87 CC B1"
        # the NUL is a real codepoint: counted, and preserved by re-running
        "UN| nul-is-a-codepoint len=4 last=0 utf8.len=3"
        "UN| idempotent 4 4"
        # malformed input RAISES rather than passing through
        "UN| invalid-utf8 false")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "utf8 normalization no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
