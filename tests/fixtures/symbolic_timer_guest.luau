-- Guest for tests/symbolic_timer_runtime.cmake: never ends by itself.
local Vm = {}
function Vm.spin(R)
	while true do
		R[1] = R[1] + 1
	end
end
Vm.spin({ 0 })
