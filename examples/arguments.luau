local args = {...}

print("Received", #args, "argument(s)")
for index, value in args do
    print(index, value)
end
