--!nolint
-- The error half of the abnormal-exit check: the sample's own anti-tamper check
-- kills it, so it never returns cleanly. The buffer must still be dumped.
--
-- See heap_buffers_deadline.luau for the other half. They are separate files
-- deliberately: one fixture cannot both error and reach a deadline, and trying to
-- make it do both produced a test that silently checked the error path twice.
local secret = buffer.create(16)
buffer.writestring(secret, 0, "SURVIVES-ABNORML")
local keep = function() return buffer.readu8(secret, 0) end
print("live", keep())
error("deliberate abnormal exit")
