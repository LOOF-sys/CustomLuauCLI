# *** EncodingService AND REAL ZSTD. ***
#
# DecompressBuffer used to accept ONLY this host's own "CLZ0" container and
# refused real Zstd outright. CompressBuffer did not compress -- it prepended a
# magic and a length, making every output eight bytes LARGER than its input.
#
# *** A ROUND-TRIP TEST CANNOT CATCH THAT. *** cli_smoke has compressed and
# decompressed since long before this was fixed, and passed the whole time,
# because the container round-tripped its own output perfectly. The defect was
# only ever visible on a frame this host DID NOT PRODUCE -- which is the only
# kind a real sample ever supplies. That is why the fixture carries a fixed
# frame as literal bytes.
#
# Reported by the sample side with a one-command repro:
#   custom-luau --roblox server . --run-seconds 5 samples/147/10b74ce5eb34dab8.lua
# which calls DecompressBuffer on two real frames (20,216 and 110,214 bytes) and
# stopped dead on the first. It reaches its payload now.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURE)
    message(FATAL_ERROR "EXECUTABLE and FIXTURE are required")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server . "${FIXTURE}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res TIMEOUT 60)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "encoding zstd run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")
if(NOT all MATCHES "ZSTD-DONE")
    message(FATAL_ERROR "the fixture did not run to completion:\n${all}")
endif()

function(require needle description)
    if(NOT all MATCHES "${needle}")
        message(FATAL_ERROR "${description}\n(looked for '${needle}')\n${all}")
    endif()
endfunction()

# --- the case the bug was about ------------------------------------------------
require("FOREIGN-DECOMPRESSED true"
    "a Zstd frame this host did not produce no longer decompresses. This is THE "
    "regression the fix was for: a real sample only ever hands back frames made "
    "elsewhere")
require("FOREIGN-SIZE 51"
    "GetDecompressedBufferSize no longer reads the content size out of a "
    "foreign frame's header")

# --- what this host emits must be real Zstd ------------------------------------
require("MAGIC 28B52FFD"
    "CompressBuffer no longer emits a real Zstd frame (magic 0xFD2FB528 "
    "little-endian). A real client is on the other end of these bytes")
require("COMPRESSES true"
    "CompressBuffer stopped actually compressing -- the container it replaced "
    "made every output LARGER than its input, which is how this was missed")
require("SIZE-MATCHES true" "GetDecompressedBufferSize disagrees with the original length")
require("ROUND-TRIP true" "compress/decompress no longer returns the input")

# --- refusals --------------------------------------------------------------------
require("GARBAGE-RAISES false true"
    "DecompressBuffer no longer raises on data that is not a Zstd frame")
# Roblox returns an optional here, so nil means "cannot tell" -- raising would
# be a behavioural difference, not a stricter check.
require("GARBAGE-SIZE true nil"
    "GetDecompressedBufferSize raised instead of answering nil for unreadable "
    "data; Roblox returns an optional number")

# A frame cut short must FAIL. The first version of this fix returned the bytes
# decoded so far, silently, because its post-loop guard could never fire.
require("TRUNCATED-RAISES false"
    "a truncated Zstd frame no longer raises -- it is handing back a PARTIAL "
    "payload, which a guest cannot distinguish from a complete one")
require("TRUNCATED-MESSAGE true"
    "a truncated frame reports the wrong failure. Hitting the size cap is a "
    "finding about the sample; a decode error is about the data. They must not "
    "share a message")

# NOTE: the 512MB decompression cap is NOT exercised here -- building a frame
# that large would cost more than the check is worth. It was verified by
# temporarily lowering kMaxDecompressedBytes in RobloxEnvironment.cpp to 1024 and
# confirming that 4KB of zeros (which compresses to 19 bytes, a 215:1 bomb ratio)
# is refused while smaller data still round-trips. Repeat that if the cap logic
# changes.
message(STATUS "EncodingService decompresses real Zstd, emits it, and rejects truncation")
