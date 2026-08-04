-- Prometheus Vmify's defining execution shape: host-local virtual registers
-- driven by a persistent scalar virtual PC through a balanced dispatch tree.
local function run()
    local position = 101
    local r0, r1, r2

    while position do
        if position < 500 then
            if position < 250 then
                if position < 150 then
                    r0 = print
                    position = 200
                else
                    r1 = "prometheus-vm"
                    position = 300
                end
            else
                if position < 350 then
                    r2 = 40
                    position = 400
                else
                    r2 = r2 + 2
                    position = 600
                end
            end
        else
            if position < 650 then
                r0(r1, r2)
                position = 700
            else
                position = nil
            end
        end
    end
end

run()
