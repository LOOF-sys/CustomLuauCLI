local function fib(n)
	if n < 2 then
		return n
	end
	return fib(n - 1) + fib(n - 2)
end

local Account = {}
Account.__index = Account

function Account.new(owner, balance)
	return setmetatable({ owner = owner, balance = balance or 0, log = {} }, Account)
end

function Account:deposit(v)
	self.balance = self.balance + v
	self.log[#self.log + 1] = "dep:" .. v
	return self
end

function Account:withdraw(v)
	if v > self.balance then
		return false, "insufficient"
	end
	self.balance = self.balance - v
	self.log[#self.log + 1] = "wd:" .. v
	return true
end

local function counter()
	local c = 0
	return function(step)
		c = c + (step or 1)
		return c
	end
end

local function sum(...)
	local t = { ... }
	local s = 0
	for i = 1, select("#", ...) do
		s = s + t[i]
	end
	return s, #t
end

function greet(name)
	return "hello " .. name
end

local results = {}
results[#results + 1] = "fib10=" .. fib(10)

local acc = Account.new("ana", 10)
acc:deposit(5):deposit(7)
local ok, why = acc:withdraw(100)
results[#results + 1] = "withdraw=" .. tostring(ok) .. "/" .. tostring(why)
ok = acc:withdraw(2)
results[#results + 1] = "balance=" .. acc.balance .. " log=" .. table.concat(acc.log, ",")

local c = counter()
c()
c(5)
results[#results + 1] = "counter=" .. c(10)

local s, n = sum(1, 2, 3, 4.5)
results[#results + 1] = "sum=" .. s .. "/" .. n

local words = {}
for w in string.gmatch("the quick brown fox", "%a+") do
	words[#words + 1] = w:upper()
end
results[#results + 1] = "words=" .. table.concat(words, "-")

local i, acc2 = 0, 1
while i < 5 do
	i = i + 1
	acc2 = acc2 * 2
end
repeat
	acc2 = acc2 - 3
until acc2 < 20
results[#results + 1] = "loops=" .. acc2

local t = { 3, 1, 2, x = "y" }
table.sort(t)
local keys = 0
for k, v in pairs(t) do
	keys = keys + 1
end
results[#results + 1] = "sorted=" .. t[1] .. t[2] .. t[3] .. " keys=" .. keys

local m = 17 % 5 + 2 ^ 3 - -4 / 2
results[#results + 1] = "arith=" .. m
results[#results + 1] = "logic=" .. tostring(not nil and (1 == 1) and (2 ~= 3) and (2 <= 2) or false)

local fns = {}
for k = 3, 1, -1 do
	fns[#fns + 1] = function()
		return k * 10
	end
end
results[#results + 1] = "captures=" .. fns[1]() .. "," .. fns[2]() .. "," .. fns[3]()
results[#results + 1] = greet("world")

for _, line in ipairs(results) do
	print(line)
end
