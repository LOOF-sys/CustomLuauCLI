--!nolint
-- A progressive unpacker: three stages decrypted in turn, each DROPPED before the
-- next. This is how Luraph actually behaves, and it is why an end-of-run heap dump
-- is not enough.
--
-- At the end of this script NONE of the three buffers is alive, so --capture-heap
-- on its own writes zero buffers. Only the periodic sweep sees them.
for stage = 1, 3 do
    local buf = buffer.create(16)
    buffer.writestring(buf, 0, "STAGE-" .. stage .. "-PAYLOAD")
    -- stay live long enough to be sampled, then fall out of scope
    for i = 1, 60000 do local t = { i } end
    local _ = buffer.readu8(buf, 0)
end
-- churn hard enough that the last stage is collected too
for i = 1, 60000 do local t = { i } end
print("done")
