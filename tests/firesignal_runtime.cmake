# *** firesignal REALLY FIRES, AND NOTHING ASSERTED IT. ***
#
# The API reference described this as a stub -- "Accepted; returns nothing. Note
# this does **not** invoke connected handlers" -- and marked it MODELLED. The
# implementation does the opposite: `lFireSignal` forwards its extra arguments
# and calls `fireSignal`, so every connected handler runs.
#
# Nothing in the suite covered it either way, so the working feature could have
# been removed or broken without a single test going red, and the documentation
# would have looked correct afterwards.
#
# Found by auditing the DOCS against the behaviour rather than the other way
# round. A doc that understates a working feature costs a reader the feature;
# one that overstates it costs them an afternoon. This one understated it.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/firesignal.lua"
[==[
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("FS| WRONG %-38s got [%s] want [%s]",
      label, tostring(got), tostring(expected)))
  end
end

-- a handler connected to the signal runs
do
  local b = Instance.new("BindableEvent")
  local ran = 0
  b.Event:Connect(function() ran = ran + 1 end)
  want("handler did not run yet", ran, 0)
  firesignal(b.Event)
  want("firesignal invokes the handler", ran, 1)
end

-- ...every handler, not just the first
do
  local b = Instance.new("BindableEvent")
  local n = 0
  b.Event:Connect(function() n = n + 1 end)
  b.Event:Connect(function() n = n + 1 end)
  firesignal(b.Event)
  want("firesignal invokes every handler", n, 2)
end

-- extra arguments are forwarded, and the arity is preserved
do
  local b = Instance.new("BindableEvent")
  local packed
  b.Event:Connect(function(...) packed = table.pack(...) end)
  firesignal(b.Event, "alpha", 42, true)
  want("argument count forwarded", packed and packed.n, 3)
  want("argument 1 forwarded", packed and packed[1], "alpha")
  want("argument 2 forwarded", packed and packed[2], 42)
  want("argument 3 forwarded", packed and packed[3], true)
end

-- it returns nothing
do
  local b = Instance.new("BindableEvent")
  want("firesignal returns nothing", (firesignal(b.Event)), nil)
end

-- a non-signal raises rather than being ignored
want("firesignal(5) raises", pcall(firesignal, 5), false)
want("firesignal({}) raises", pcall(firesignal, {}), false)

print("FS| wrong = " .. tostring(bad))
]==])

execute_process(
    COMMAND "${EXECUTABLE}" --executor -O0 "${WORK_DIR}/firesignal.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

if(NOT all MATCHES "FS\\| wrong = 0")
    message(FATAL_ERROR "firesignal no longer behaves as documented:\n${all}")
endif()
