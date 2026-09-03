--!nolint
-- *** EncodingService MUST DECOMPRESS REAL ZSTD. ***
--
-- It used to refuse everything except its own container. CompressBuffer wrapped
-- the input in a "CLZ0" header plus a length and did NOT compress it at all --
-- the output was eight bytes LARGER than the input -- and DecompressBuffer
-- rejected anything without that header with "real Zstd data is not supported".
--
-- That made a whole class of sample unrunnable. A real script never hands back
-- this host's container; it hands back a Zstd frame produced by a real client,
-- which was exactly the case that failed. Reported with a one-command repro
-- against samples/147/10b74ce5eb34dab8.lua, which calls DecompressBuffer on two
-- real frames of 20,216 and 110,214 bytes and died on the first.
--
-- The codec was already linked into this binary for the HTTP transport's
-- content-encoding, so this was never a missing dependency -- only a missing
-- call.
local service = game:GetService("EncodingService")
local Zstd = Enum.CompressionAlgorithm.Zstd

-- *** THE CASE THAT WAS BROKEN, AND THE ONLY ONE THAT PROVES THE FIX. ***
-- A frame this run did NOT produce. The old container round-tripped its own
-- output perfectly, so a compress-then-decompress test PASSED THROUGHOUT the
-- bug and could never have caught it. These bytes are a fixed Zstd frame: if
-- the implementation ever goes back to a private container, this fails.
local FRAME = {
    40,181,47,253,32,51,153,1,0,99,117,115,116,111,109,45,108,117,97,117,32,69,
    110,99,111,100,105,110,103,83,101,114,118,105,99,101,32,122,115,116,100,32,
    102,105,120,116,117,114,101,32,48,49,50,51,52,53,54,55,56,57,
}
local FRAME_TEXT = "custom-luau EncodingService zstd fixture 0123456789"

local chars = {}
for _, byte in ipairs(FRAME) do table.insert(chars, string.char(byte)) end
local foreign = buffer.fromstring(table.concat(chars))

print("FOREIGN-SIZE " .. tostring(service:GetDecompressedBufferSize(foreign, Zstd)))
print("FOREIGN-DECOMPRESSED " ..
    tostring(buffer.tostring(service:DecompressBuffer(foreign, Zstd)) == FRAME_TEXT))

-- --- what this host produces must itself be real Zstd ------------------------
-- Not merely self-consistent: the bytes have to be a frame any Zstd decoder
-- would accept, because a real client is on the other end of them.
local original = string.rep("The quick brown fox jumps over the lazy dog. ", 200)
local packed = service:CompressBuffer(buffer.fromstring(original), Zstd)
local raw = buffer.tostring(packed)
print("MAGIC " .. string.format("%02X%02X%02X%02X",
    string.byte(raw, 1), string.byte(raw, 2), string.byte(raw, 3), string.byte(raw, 4)))

-- The old container GREW every input. Compressible data must now shrink.
print("COMPRESSES " .. tostring(#raw < #original))
print("SIZE-MATCHES " .. tostring(service:GetDecompressedBufferSize(packed, Zstd) == #original))
print("ROUND-TRIP " .. tostring(buffer.tostring(service:DecompressBuffer(packed, Zstd)) == original))

-- --- refusals ------------------------------------------------------------------
-- Garbage must raise rather than return something plausible.
local ok, err = pcall(function()
    service:DecompressBuffer(buffer.fromstring("not a zstd frame at all"), Zstd)
end)
print("GARBAGE-RAISES " .. tostring(ok) .. " " .. tostring(string.find(tostring(err), "Zstd") ~= nil))

-- GetDecompressedBufferSize returns an optional; nil is "cannot tell" and must
-- not raise, because Roblox answers nil rather than failing.
local sizeOk, sizeValue = pcall(function()
    return service:GetDecompressedBufferSize(buffer.fromstring("junk"), Zstd)
end)
print("GARBAGE-SIZE " .. tostring(sizeOk) .. " " .. tostring(sizeValue))

-- *** A TRUNCATED FRAME MUST FAIL, NOT RETURN HALF A PAYLOAD. ***
-- This was a real bug in the first version of the fix. The streaming loop only
-- exits when the input is exhausted, so the post-loop guard
-- `if (!complete && in.pos < in.size)` could never fire: a frame cut short
-- consumed all its input without ever completing, fell through, and handed back
-- whatever had been decoded. The guest then proceeded on a partial payload with
-- no error at all -- the worst possible outcome for a host whose job is to
-- report faithfully what a sample did.
local whole = buffer.tostring(service:CompressBuffer(buffer.fromstring(string.rep("y", 500)), Zstd))
local cut = string.sub(whole, 1, #whole - 3)
local truncOk, truncErr = pcall(function()
    return service:DecompressBuffer(buffer.fromstring(cut), Zstd)
end)
print("TRUNCATED-RAISES " .. tostring(truncOk))
-- It must report a DECODE failure, not the size refusal: those mean opposite
-- things to whoever reads the error.
print("TRUNCATED-MESSAGE " ..
    tostring(string.find(tostring(truncErr), "could not decompress", 1, true) ~= nil))

print("ZSTD-DONE")
