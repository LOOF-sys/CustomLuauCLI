-- Setup for tests/buffer_store_runtime.cmake: where the guest's buffers were.
xdebug.fend(function()
	local m = symbolic.stats(1, true).memory
	print(string.format("[buffers] memory=%d disk=%d views=%d stored=%d trims=%d", m.buffersmemory, m.buffersdisk, m.bufferviews,
		m.bufferstored, m.buffertrims))
end)
