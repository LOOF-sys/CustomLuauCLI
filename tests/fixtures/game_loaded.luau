-- tests/game_loaded_runtime.cmake: the game finishes loading 100 ms into the
-- script. LOAD_MODE is substituted by the test: "wait" waits for it, "connect" only
-- connects a handler and returns.
local started = os.clock()
print("at start", game:IsLoaded())
game.Loaded:Connect(function()
	local elapsed = os.clock() - started
	print("handler", game:IsLoaded(), elapsed >= 0.09 and elapsed < 2)
end)
if "LOAD_MODE" == "wait" then
	game.Loaded:Wait()
	print("after wait", game:IsLoaded())
end
