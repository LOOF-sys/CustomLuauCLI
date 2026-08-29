"""Recover every RC4 key a sample derives, straight out of an --envdump log.

    custom-luau --executor --envdump --capture-dir work sample.lua
    python tools/recover_rc4_keys.py work/log.txt

WHY THIS WORKS. An RC4 key schedule is

    for i = 0..255:  j = (j + S[i] + key[i % L]) & 255 ; swap(S[i], S[j])

and a Luau implementation masks with `bit32.band(_, 255)` twice per iteration, so
the log carries the schedule in the clear: 512 consecutive band results whose EVEN
slots run exactly 0,1,...,255. That makes it invertible --

    key[i % L] = (j_new - j_prev - S[i]) & 255

with S simulated forward from the identity. No new instrumentation, no capture of
the key buffer, and it recovers keys the sample never materialises in one place.

The repeat period of the recovered stream IS the key length: a 44-byte key shows
up as a 44-byte period, because that is what `key[i % L]` exposes.

*** WHAT THE KEY IS MADE OF IS THE ACTUAL QUESTION. *** For the Luraph sample here
the key is a digest of the HOST'S OWN ANSWERS -- 33 packed float32s, 25 of them
from twelve Path2D queries plus GetLength, and 8 from Random.new(...) draws. One
wrong bit and the stage never decrypts, which is why an emulation defect surfaces
as a decrypt failure that looks nothing like a geometry bug. Do not assume every
schedule is environment-derived, either: this sample has four schedules but only
three keys, and two of those are 44-byte constants with no packed float in them.

So this script also matches each key block against every string.pack call in the
same log and reports which value sits at which offset.

*** A PACK CAN SIT IN THE BLOCK IN EITHER ORIENTATION. *** Searching only the
order string.pack emitted finds roughly half of them -- 9 of 33 looked absent
until both were tried. The script searches both and labels the reversed ones, and
finishes with a coverage line naming the byte ranges it could NOT attribute. Read
that line: on the sample here 120 of 256 bytes are unaccounted for, and a
divergence inside those ranges means a surface nobody has identified yet.

*** PACK BOUNDARIES ARE NOT ON A UNIFORM 4-BYTE GRID. *** Do not decode a key
block by walking it in 4-byte steps from some fixed origin. The packs are
concatenated in call order, each keeping its own endianness, and reading across a
boundary yields half of one value and half of the next -- which decodes to a
plausible-looking float that is off by tens of percent. Two of us hit this
independently on the same block and both briefly believed in "30% errors" that did
not exist. Use the offsets this script reports.
"""
import argparse
import io
import re
import struct
import sys

BAND = re.compile(r'bit32\.band\(')
RESULT = re.compile(r'-> (-?\d+)')
PACK = re.compile(r'string\.pack\("([<>])f", *([^)]+)\)')


def band_results(path):
    """Every bit32.band(_, 255) result, in call order."""
    out = []
    with io.open(path, encoding="utf-8", errors="replace") as handle:
        for line in handle:
            if not BAND.search(line) or ", 255)" not in line:
                continue
            found = RESULT.search(line)
            if found:
                out.append(int(found.group(1)))
    return out


def float_packs(path):
    """Every string.pack("<f"/">f", x) call, in order, as (endian, value)."""
    out = []
    with io.open(path, encoding="utf-8", errors="replace") as handle:
        for line in handle:
            found = PACK.search(line)
            if found:
                try:
                    out.append((found.group(1), float(found.group(2))))
                except ValueError:
                    pass
    return out


def schedules(values):
    """Start indexes of every 512-run whose even slots are exactly 0..255."""
    found, index = [], 0
    while index + 512 <= len(values):
        if all(values[index + 2 * k] == k for k in range(256)):
            found.append(index)
            index += 512
        else:
            index += 1
    return found


def invert(values, start):
    """Undo one key schedule, returning its 256 recovered key bytes."""
    box = list(range(256))
    previous, key = 0, []
    for i in range(256):
        current = values[start + 2 * i + 1]
        key.append((current - previous - box[i]) & 255)
        box[i], box[current] = box[current], box[i]
        previous = current
    return bytes(key), box


def period(key):
    """The shortest repeat, which is the key's real length."""
    for length in range(1, len(key) + 1):
        if all(key[i] == key[i % length] for i in range(len(key))):
            return length
    return len(key)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("log", help="an --envdump log.txt")
    args = parser.parse_args()

    values = band_results(args.log)
    packs = float_packs(args.log)
    starts = schedules(values)
    sys.stderr.write("%d band(_,255) results, %d float packs, %d schedules\n"
                     % (len(values), len(packs), len(starts)))

    seen = {}
    for number, start in enumerate(starts, 1):
        key, box = invert(values, start)
        label = seen.setdefault(key, "key %s" % chr(64 + len(seen) + 1))
        print("=== schedule %d -- %s, length %d, S[1]=%d ==="
              % (number, label, period(key), box[1]))
        # A pack can sit in the block in EITHER orientation -- searching only the
        # emitted order misses roughly half of them, which left 9 of 33 apparently
        # absent until both were tried.
        hits = set()
        for endian, value in packs:
            emitted = struct.pack(endian + "f", value)
            for pattern, how in ((emitted, ""), (emitted[::-1], " reversed")):
                start = 0
                while True:
                    offset = key.find(pattern, start)
                    if offset < 0:
                        break
                    hits.add((offset, endian, value, how))
                    start = offset + 1
        if hits:
            for offset, endian, value, how in sorted(hits):
                print("    +%-4d %sf%-9s %r" % (offset, endian, how, value))
            covered = set()
            for offset, _, _, _ in hits:
                covered.update(range(offset, offset + 4))
            gaps = sorted(set(range(256)) - covered)
            spans, out = [], []
            for byte in gaps:
                if spans and byte == spans[-1][1] + 1:
                    spans[-1][1] = byte
                else:
                    spans.append([byte, byte])
            for low, high in spans:
                out.append("%d-%d" % (low, high) if low != high else str(low))
            print("    %d/256 bytes attributed; unattributed: %s"
                  % (len(covered), ", ".join(out) or "none"))
            # Not every field is a float. Flag small int32s sitting in the gaps --
            # on the sample here this surfaces the two NextInteger results at
            # +240/+244, which no float search can ever find.
            for offset in range(0, 253):
                if any(b in covered for b in range(offset, offset + 4)):
                    continue
                number = struct.unpack("<I", key[offset:offset + 4])[0]
                if 0 < number < 100000:
                    print("    +%-4d  int32 LE %d  (not a float pack -- check what"
                          " integer the sample computes here)" % (offset, number))
        else:
            print("    contains none of the log's float packs"
                  " -- looks like embedded key material, not a digest")
        print("    %s\n" % key[:period(key) if period(key) <= 48 else 32].hex(" "))

    if len(seen) < len(starts):
        print("%d schedules but only %d distinct keys -- some are reused."
              % (len(starts), len(seen)))


if __name__ == "__main__":
    main()
