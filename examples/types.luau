type User = {
    name: string,
    score: number,
}

local function describe(user: User): string
    return `{user.name} has {user.score} points`
end

print(describe({ name = "Sam", score = 42 }))
