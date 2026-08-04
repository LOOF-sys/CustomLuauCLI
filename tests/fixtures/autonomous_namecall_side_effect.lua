local operations = {}

function operations:seed(target)
    target.result = "namecall-side-effect-survived"
end

local target = {}
operations:seed(target)
print(target.result)
