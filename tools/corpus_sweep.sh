#!/bin/bash
# Sweep the sample corpus and print OK / LOOP / ERR.
#
# *** THIS EXISTS BECAUSE A CORPUS NUMBER WITHOUT ITS METHODOLOGY IS NOT A
# BASELINE. *** talk.txt records "257 samples, --executor, 8s deadline:
# 121 OK / 66 LOOP / 70 ERR". Re-measuring on 2026-09-03 gave 104 / 83 / 70, and
# the 17-sample gap could not be attributed afterwards. Ruled out, each by
# measurement rather than argument:
#
#   machine contention   two independent sweeps agreed (105/82/70, 104/83/70)
#   --no-sandbox         re-ran all 83 LOOP samples without it: 1 moved
#   the GetService work  sweeps either side of it: 105 -> 104 OK
#   corpus growth        no sample file newer than the recorded run
#   directory selection  excluding 147/148/149 gives 87/24/61, not 121/66/70
#
# The likeliest remaining explanation is that the older number came from a build
# with less surface, so samples died early instead of running to the deadline --
# which would make OK->LOOP progress rather than regression. It cannot be shown
# without rebuilding that commit, and it cannot be ruled out either. Hence this
# script: run it, quote the flags with the number, and the next comparison is
# real.
#
# Usage:  tools/corpus_sweep.sh <samples-dir> <out-dir> [run-seconds] [extra-flags...]
#
# CLASSIFICATION, which is part of the measurement:
#   LOOP  wall clock >= run-seconds (the deadline was hit)
#   OK    exit status 0
#   ERR   anything else
# Wall clock is whole seconds, which is enough because the corpus splits
# cleanly: OK samples finish in <=5s and 77 of 83 LOOP land exactly on 8. If a
# future corpus puts samples at 6-7s, tighten this before trusting a diff.
#
# Keep the machine quiet: the deadline is what load perturbs. Do NOT rebuild
# while this runs -- MSBuild deletes the target before linking and every
# remaining sample is then scored against a missing binary.
set -u

if [ $# -lt 2 ]; then
    echo "usage: $0 <samples-dir> <out-dir> [run-seconds] [extra-flags...]" >&2
    exit 2
fi

SAMPLES="$1"; shift
OUTDIR="$1"; shift
SECONDS_LIMIT="${1:-8}"
[ $# -gt 0 ] && shift
EXTRA=("$@")

EXE="${CUSTOM_LUAU:-$(dirname "$0")/../out/build/vs2022-x64/Release/custom-luau.exe}"
if [ ! -x "$EXE" ]; then
    echo "custom-luau not found at $EXE (set CUSTOM_LUAU)" >&2
    exit 2
fi

# Absolute, all three: each sample runs after a cd into the log directory, so a
# relative exe or corpus path resolves against the wrong place and EVERY sample
# scores ERR with "No such file or directory" in its log. That failure looks
# exactly like a corpus-wide regression, which is the worst way for it to fail.
EXE="$(cd "$(dirname "$EXE")" && pwd)/$(basename "$EXE")"
SAMPLES="$(cd "$SAMPLES" && pwd)"
mkdir -p "$OUTDIR"
OUTDIR="$(cd "$OUTDIR" && pwd)"

# Build the command as an ARRAY, and append the extra flags ONLY when there are
# some. "${EXTRA[@]:-}" looks like the safe form under `set -u`, but for an
# EMPTY array it expands to a single EMPTY argument, which the CLI reads as a
# second script file -- "only one script file or -e expression may be supplied"
# -- so every sample scores ERR. Caught by sweeping a baseline build with no
# extra flags: the flagged path had been tested and the unflagged one had not,
# and the unflagged one is what the DEFAULT invocation uses. Test both.
CMD=("$EXE" --executor)
if [ "${#EXTRA[@]}" -gt 0 ]; then
    CMD+=("${EXTRA[@]}")
fi

mkdir -p "$OUTDIR/logs"
TSV="$OUTDIR/status.tsv"
: > "$TSV"

# Record what produced the numbers, in the file that holds them.
{
    printf '# exe\t%s\n' "$EXE"
    printf '# flags\t%s --run-seconds %s\n' "${CMD[*]:1}" "$SECONDS_LIMIT"
    printf '# date\t%s\n' "$(date '+%Y-%m-%d %H:%M:%S')"
} >> "$TSV"

find "$SAMPLES" -type f \( -name '*.lua' -o -name '*.luau' \) \
    | sed "s#^$SAMPLES/##" | sort | while read -r f; do
    [ -z "$f" ] && continue
    log="$OUTDIR/logs/$(echo "$f" | tr '/' '_').log"
    start=$(date +%s)
    ( cd "$OUTDIR/logs" && "${CMD[@]}" \
        --run-seconds "$SECONDS_LIMIT" "$SAMPLES/$f" ) > "$log" 2>&1
    rc=$?
    elapsed=$(( $(date +%s) - start ))
    if [ "$elapsed" -ge "$SECONDS_LIMIT" ]; then status=LOOP
    elif [ "$rc" -eq 0 ]; then status=OK
    else status=ERR
    fi
    printf '%s\t%s\t%s\n' "$f" "$status" "$elapsed" >> "$TSV"
done

echo "--- $TSV ---"
grep -v '^#' "$TSV" | cut -f2 | sort | uniq -c
