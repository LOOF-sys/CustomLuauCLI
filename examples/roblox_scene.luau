-- Run with:
-- custom-luau.exe --roblox server ServerScriptService examples/roblox_scene.luau
--
-- It calls Instance.new on the first line, so it needs a Roblox environment.
-- Run plain it fails with "attempt to index nil with 'new'", which reads as a
-- broken example rather than a missing flag.
local part = Instance.new("Part")
part.Name = "DemoPart"
part.Anchored = true
part.Position = Vector3.new(0, 0, 0)
part.Size = Vector3.new(8, 2, 8)
part.Color = Color3.fromRGB(70, 160, 255)
part.Parent = workspace

local screen = Instance.new("ScreenGui")
screen.Name = "DemoGui"
screen.Parent = game:GetService("CoreGui")

local button = Instance.new("TextButton")
button.Name = "ColorButton"
button.Position = UDim2.fromOffset(32, 32)
button.Size = UDim2.fromOffset(240, 64)
button.BackgroundColor3 = Color3.fromRGB(42, 46, 54)
button.Text = "Change part color"
button.Parent = screen

button.MouseButton1Click:Connect(function()
    part.Color = Color3.fromRGB(
        math.random(48, 255),
        math.random(48, 255),
        math.random(48, 255)
    )
    print("DemoPart color changed")
end)
