-- A minimal script for the plain (non-Roblox) mode.
print("Hello from Luau!")
print("2 + 3 =", 2 + 3)

local squares = {}
for value = 1, 5 do
    squares[value] = value * value
end
print("squares:", table.concat(squares, ", "))
