--!nolint
-- Buffers in three placements, only ONE of which the heap dump could see before.
--
-- WHY THIS EXISTS. dumpHeap walks every GC object but heapVisitor returned early
-- on anything that was not a table, so a buffer reached heap.jsonl only when some
-- live table happened to hold it. That is not where an obfuscated sample keeps
-- one: Luraph v15 holds its decrypted stage in an upvalue of the VM closure, so it
-- was reachable from no table and the dump was silent about the single most
-- interesting object in the process.
--
-- The point is a SAME-RUN snapshot. Pairing a string trace against the buffers
-- live at the same instant is what gives string recovery a real denominator
-- instead of a count of what happened to be noticed.
local held = {}

-- (1) reachable from NO table -- only an upvalue of a live closure.
local function makeHidden()
    local secret = buffer.create(16)
    buffer.writestring(secret, 0, "HIDDEN-UPVALUE!!")
    return function() return buffer.readu8(secret, 0) end
end
local keepalive = makeHidden()

-- (2) inside a table -- the only case that worked before.
local inTable = buffer.create(8)
buffer.writestring(inTable, 0, "INTABLE!")
held.viaTable = inTable

-- (3) a bare local, referenced nowhere else.
local bare = buffer.create(12)
buffer.writestring(bare, 0, "BARE-LOCAL!!")

-- A zero-length buffer is skipped, exactly as an empty table is: it says nothing
-- about the guest and there are many of them.
local empty = buffer.create(0)

print("alive", keepalive(), buffer.len(held.viaTable), buffer.len(bare), buffer.len(empty))
