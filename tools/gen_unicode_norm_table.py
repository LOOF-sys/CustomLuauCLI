"""Generate the canonical normalisation tables used by utf8.nfcnormalize/nfdnormalize.

Hangul composes and decomposes by arithmetic, so it needs no data. Everything
else does: `utf8.nfcnormalize("e\\u0301")` must return U+00E9, and
`utf8.nfdnormalize("\\u00E9")` must return U+0065 U+0301. Those mappings come
from the Unicode Character Database.

Three tables are emitted, all derived from Python's `unicodedata` rather than
parsed out of UCD text files:

  decompositions  full canonical decomposition per codepoint (NFD of the single
                  character), for every codepoint where it differs from itself.
                  Hangul is skipped -- the arithmetic path handles it. Sequences
                  run up to four codepoints, so they live in one flat array and
                  each entry indexes into it; a fixed pair would silently
                  truncate 269 of them.
  combiningClass  canonical combining class, for the codepoints where it is
                  non-zero. Needed to canonically order marks.
  compositions    (starter, combining) -> composed, derived by testing whether
                  Python actually recomposes the pair. Deriving it this way
                  rather than inverting the decompositions gets composition
                  exclusions and singletons right for free: a singleton such as
                  U+212B decomposes but must never recompose.

    python tools/gen_unicode_norm_table.py [--out <path>]

Writes `src/UnicodeNormTable.hpp`.
"""
import argparse
import io
import os
import sys
import unicodedata

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
DEFAULT_OUT = os.path.join(REPO, "src", "UnicodeNormTable.hpp")

MAX_CP = 0x110000
HANGUL_S_BASE, HANGUL_S_COUNT = 0xAC00, 11172


def is_hangul_syllable(cp):
    return HANGUL_S_BASE <= cp < HANGUL_S_BASE + HANGUL_S_COUNT


def collect():
    decompositions = []
    combining = []
    compositions = []
    # Codepoints whose PRIMARY canonical decomposition is a single codepoint.
    # Roblox's nfdnormalize emits a NUL byte after each one it expands, so the
    # host needs to know which they are -- and the decomposition table above
    # cannot say, because it stores the FULLY EXPANDED form: U+212B is a
    # singleton (-> U+00C5) but expands to two codepoints, indistinguishable
    # there from U+00E9, which is not a singleton and gets no NUL.
    singletons = []

    for cp in range(MAX_CP):
        if 0xD800 <= cp <= 0xDFFF:      # surrogates are not characters
            continue
        ch = chr(cp)

        ccc = unicodedata.combining(ch)
        if ccc:
            combining.append((cp, ccc))

        if is_hangul_syllable(cp):
            continue                     # arithmetic path

        nfd = unicodedata.normalize("NFD", ch)
        if nfd != ch:
            decompositions.append((cp, [ord(c) for c in nfd]))

        raw_primary = unicodedata.decomposition(ch)
        if (raw_primary and not raw_primary.startswith("<")
                and len(raw_primary.split()) == 1):
            singletons.append(cp)

    # Composition pairs come from the PRIMARY (single-step) decomposition, not
    # the full recursive one. U+01DE decomposes primarily to U+00C4 U+0304 but
    # fully to U+0041 U+0308 U+0304; composition rebuilds it one step at a time,
    # so the pair it needs is (U+00C4, U+0304). Deriving pairs from the full
    # form skips every codepoint whose full decomposition is longer than two,
    # which silently left 273 strings un-composable.
    #
    # The NFC round-trip test still gates each pair, which is what keeps
    # singletons and the composition-exclusion set out.
    for cp in range(MAX_CP):
        if 0xD800 <= cp <= 0xDFFF or is_hangul_syllable(cp):
            continue
        raw = unicodedata.decomposition(chr(cp))
        if not raw or raw.startswith("<"):    # absent, or a compatibility mapping
            continue
        parts = raw.split()
        if len(parts) != 2:
            continue
        starter, second = int(parts[0], 16), int(parts[1], 16)
        if unicodedata.normalize("NFC", chr(starter) + chr(second)) == chr(cp):
            compositions.append((starter, second, cp))

    return decompositions, combining, compositions, singletons


def write_rows(out, rows):
    line = "   "
    for row in rows:
        piece = " " + row + ","
        if len(line) + len(piece) > 100:
            out.write(line + "\n")
            line = "   "
        line += piece
    if line.strip():
        out.write(line + "\n")


def render(decompositions, combining, compositions, singletons):
    flat = []
    entries = []
    for cp, seq in decompositions:
        entries.append((cp, len(flat), len(seq)))
        flat.extend(seq)

    out = io.StringIO()
    out.write("// Generated from the Unicode Character Database by\n")
    out.write("// tools/gen_unicode_norm_table.py. Do not edit by hand.\n")
    out.write("//\n")
    out.write("// UCD %s. %d canonical decompositions (%d codepoints of sequence data),\n"
              "// %d non-zero combining classes, %d composition pairs, %d singletons.\n"
              "// Hangul is absent on purpose: it composes and decomposes\n"
              "// arithmetically, no table needed.\n"
              % (unicodedata.unidata_version, len(entries), len(flat),
                 len(combining), len(compositions), len(singletons)))
    out.write("#pragma once\n\n")
    out.write("#include <algorithm>\n#include <array>\n#include <cstddef>\n")
    out.write("#include <cstdint>\n#include <utility>\n\n")
    out.write("namespace customluau::unicodenorm {\n\n")

    out.write("// Codepoints whose PRIMARY canonical decomposition is ONE codepoint.\n")
    out.write("// Roblox's nfdnormalize writes a NUL byte after expanding each of these\n")
    out.write("// and its nfcnormalize refuses to expand them at all, so the set has to be\n")
    out.write("// known separately: kDecompositions stores the FULLY EXPANDED form, in\n")
    out.write("// which U+212B (a singleton) is indistinguishable from U+00E9 (not one).\n")
    out.write("inline constexpr std::array<char32_t, %d> kSingletons = {{\n" % len(singletons))
    write_rows(out, ["0x%04X" % cp for cp in singletons])
    out.write("}};\n\n")

    out.write("// Decomposition sequences, indexed by kDecompositions.\n")
    out.write("inline constexpr std::array<char32_t, %d> kDecompositionData = {{\n" % len(flat))
    write_rows(out, ["0x%04X" % cp for cp in flat])
    out.write("}};\n\n")

    out.write("struct Decomposition { char32_t codepoint; std::uint16_t offset; std::uint8_t length; };\n\n")
    out.write("inline constexpr std::array<Decomposition, %d> kDecompositions = {{\n" % len(entries))
    write_rows(out, ["{0x%04X,%d,%d}" % (cp, off, length) for cp, off, length in entries])
    out.write("}};\n\n")

    out.write("struct Combining { char32_t codepoint; std::uint8_t klass; };\n\n")
    out.write("inline constexpr std::array<Combining, %d> kCombiningClasses = {{\n" % len(combining))
    write_rows(out, ["{0x%04X,%d}" % (cp, k) for cp, k in combining])
    out.write("}};\n\n")

    out.write("struct Composition { char32_t first; char32_t second; char32_t composed; };\n\n")
    out.write("inline constexpr std::array<Composition, %d> kCompositions = {{\n" % len(compositions))
    write_rows(out, ["{0x%04X,0x%04X,0x%04X}" % (a, b, c) for a, b, c in compositions])
    out.write("}};\n\n")

    out.write("""// All three tables are sorted by their key, so lookups binary-search.
inline std::uint8_t combiningClass(char32_t codepoint)
{
    const auto found = std::lower_bound(
        kCombiningClasses.begin(), kCombiningClasses.end(), codepoint,
        [](const Combining& entry, char32_t value) { return entry.codepoint < value; });
    if (found != kCombiningClasses.end() && found->codepoint == codepoint)
        return found->klass;
    return 0;
}

// Canonical decomposition of one codepoint, already fully expanded. Returns
// false when the codepoint has none; `data` points into kDecompositionData.
inline bool decomposition(char32_t codepoint, const char32_t*& data, std::size_t& length)
{
    const auto found = std::lower_bound(
        kDecompositions.begin(), kDecompositions.end(), codepoint,
        [](const Decomposition& entry, char32_t value) { return entry.codepoint < value; });
    if (found == kDecompositions.end() || found->codepoint != codepoint)
        return false;
    data = kDecompositionData.data() + found->offset;
    length = found->length;
    return true;
}

// Whether this codepoint's PRIMARY canonical decomposition is a single
// codepoint. Roblox treats these specially in BOTH directions -- see the
// nfd/nfc implementations and tests/unicode_normalize_runtime.cmake.
inline bool isSingleton(char32_t codepoint)
{
    return std::binary_search(kSingletons.begin(), kSingletons.end(), codepoint);
}

// Composed form of a starter/combining pair, or 0 when the pair does not
// compose. Composition exclusions and singletons are absent from the table, so
// they correctly answer 0.
inline char32_t composePair(char32_t first, char32_t second)
{
    const auto found = std::lower_bound(
        kCompositions.begin(), kCompositions.end(),
        std::pair<char32_t, char32_t>(first, second),
        [](const Composition& entry, const std::pair<char32_t, char32_t>& value) {
            return entry.first < value.first ||
                   (entry.first == value.first && entry.second < value.second);
        });
    if (found != kCompositions.end() && found->first == first && found->second == second)
        return found->composed;
    return 0;
}

}  // namespace customluau::unicodenorm
""")
    return out.getvalue()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", default=DEFAULT_OUT)
    args = parser.parse_args()

    decompositions, combining, compositions, singletons = collect()
    if len(decompositions) < 1000 or len(compositions) < 500:
        sys.exit("refusing to write suspiciously small tables: %d / %d"
                 % (len(decompositions), len(compositions)))
    decompositions.sort(key=lambda row: row[0])
    combining.sort(key=lambda row: row[0])
    compositions.sort(key=lambda row: (row[0], row[1]))
    singletons.sort()

    with io.open(args.out, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(render(decompositions, combining, compositions, singletons))
    print("wrote %s (UCD %s: %d decompositions, %d combining, %d compositions)"
          % (args.out, unicodedata.unidata_version,
             len(decompositions), len(combining), len(compositions)))


if __name__ == "__main__":
    main()
