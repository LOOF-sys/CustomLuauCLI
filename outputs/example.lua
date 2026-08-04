-- Simple inventory system

local Inventory = {}
Inventory.__index = Inventory

function Inventory.new(owner)
    local self = setmetatable({}, Inventory)
    self.owner = owner
    self.items = {}
    self.gold = 100
    return self
end

function Inventory:addItem(name, quantity, value)
    if self.items[name] then
        self.items[name].quantity = self.items[name].quantity + quantity
    else
        self.items[name] = { quantity = quantity, value = value }
    end
    print(string.format("[%s] Added %dx %s", self.owner, quantity, name))
end

function Inventory:removeItem(name, quantity)
    if not self.items[name] then
        print("Item not found: " .. name)
        return false
    end
    if self.items[name].quantity < quantity then
        print("Not enough " .. name)
        return false
    end
    self.items[name].quantity = self.items[name].quantity - quantity
    if self.items[name].quantity == 0 then
        self.items[name] = nil
    end
    return true
end

function Inventory:getTotalValue()
    local total = self.gold
    for name, data in pairs(self.items) do
        total = total + (data.quantity * data.value)
    end
    return total
end

function Inventory:display()
    print("\n=== " .. self.owner .. "'s Inventory ===")
    print("Gold: " .. self.gold)
    for name, data in pairs(self.items) do
        local line = string.format("  %-15s x%-3d  (worth %d each)", name, data.quantity, data.value)
        print(line)
    end
    print("Total value: " .. self:getTotalValue())
    print("")
end

-- Loot table with weighted drops
local lootTable = {
    { name = "Iron Sword",    value = 25,  weight = 30 },
    { name = "Health Potion",  value = 10,  weight = 40 },
    { name = "Gold Ring",      value = 50,  weight = 15 },
    { name = "Dragon Scale",   value = 200, weight = 5  },
    { name = "Wooden Shield",  value = 15,  weight = 10 },
}

local function rollLoot(tbl)
    local totalWeight = 0
    for _, entry in ipairs(tbl) do
        totalWeight = totalWeight + entry.weight
    end
    local roll = math.random(1, totalWeight)
    local cumulative = 0
    for _, entry in ipairs(tbl) do
        cumulative = cumulative + entry.weight
        if roll <= cumulative then
            return entry
        end
    end
    return tbl[#tbl]
end

-- Run it
math.randomseed(os.time())

local player = Inventory.new("Player1")
player:addItem("Starter Dagger", 1, 5)

print("Opening 5 loot chests...")
for i = 1, 5 do
    local drop = rollLoot(lootTable)
    player:addItem(drop.name, 1, drop.value)
end

player.gold = player.gold + math.random(10, 50)
player:display()

if player:getTotalValue() > 250 then
    print("You're rich!")
elseif player:getTotalValue() > 150 then
    print("Decent haul.")
else
    print("Better luck next time.")
end