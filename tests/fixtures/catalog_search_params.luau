-- CatalogSearchParams, pinned against a real client.
--
-- Captured 2026-08-30 (studio-harness DTYPE1..DTYPE3, CSP2). This host exposed
-- NONE of the fourteen members and refused every write with
-- "SearchKeyword cannot be assigned to", so an object whose entire purpose is
-- to be filled in and passed along could not be filled in at all.
--
-- The interesting part is that the coercion rules are NOT uniform: numbers
-- truncate, strings take a number, booleans take anything truthy, and enums
-- refuse everything but a real enum item. A single generic write path would be
-- wrong on three of the four.

local failures = 0
local function check(label, got, want)
    if got ~= want then
        failures += 1
        print(string.format("FAIL %s: got %s want %s", label, tostring(got), tostring(want)))
    else
        print(string.format("ok   %s = %s", label, tostring(got)))
    end
end
local function errorOf(fn)
    local ok, err = pcall(fn)
    if ok then return "<did not raise>" end
    return (tostring(err):gsub("^%[?[^%]\n]*%]?:%d+:%s*", ""))
end

local DEFAULT = "CatalogSearchParams{SearchKeyword=, CategoryFilter=None, " ..
    "SortType=Relevance, SortAggregation=AllTime, SalesTypeFilter=All, " ..
    "CreatorName=, Limit=30, CreatorType=All, BundleTypes=, AssetTypes=, " ..
    "IncludeOffSale=false}"

-- ---------------------------------------------------------- the defaults ----
local p = CatalogSearchParams.new()
check("SearchKeyword default", p.SearchKeyword, "")
check("MinPrice default", p.MinPrice, 0)
check("MaxPrice default", p.MaxPrice, 2147483647)
check("SortType default", tostring(p.SortType), "Enum.CatalogSortType.Relevance")
check("SortAggregation default", tostring(p.SortAggregation),
    "Enum.CatalogSortAggregation.AllTime")
check("CategoryFilter default", tostring(p.CategoryFilter),
    "Enum.CatalogCategoryFilter.None")
check("SalesTypeFilter default", tostring(p.SalesTypeFilter), "Enum.SalesTypeFilter.All")
check("IncludeOffSale default", p.IncludeOffSale, false)
check("CreatorName default", p.CreatorName, "")
check("CreatorType default", tostring(p.CreatorType), "Enum.CreatorTypeFilter.All")
check("CreatorId default", p.CreatorId, 0)
check("Limit default", p.Limit, 30)
-- The array members answer an EMPTY TABLE, not nil and not a missing member.
check("BundleTypes is a table", typeof(p.BundleTypes), "table")
check("AssetTypes is a table", typeof(p.AssetTypes), "table")
check("AssetTypes starts empty", #p.AssetTypes, 0)

check("default tostring", tostring(p), DEFAULT)

-- ------------------------------------------------- the tostring omissions ----
-- MinPrice, MaxPrice and CreatorId appear ONLY when they differ from their
-- defaults. Assigning the default explicitly does not make them appear, so the
-- rule is the value and not whether it was written.
do
    local q = CatalogSearchParams.new()
    q.MinPrice = 0
    check("MinPrice=0 stays hidden", tostring(q), DEFAULT)
    q.MaxPrice = 2147483647
    check("MaxPrice=default stays hidden", tostring(q), DEFAULT)
    q.CreatorId = 0
    check("CreatorId=0 stays hidden", tostring(q), DEFAULT)
end
do
    local q = CatalogSearchParams.new()
    q.MinPrice = 5
    check("MinPrice=5 appears", tostring(q):find("MinPrice=5", 1, true) ~= nil, true)
end
-- Limit is unconditional: it prints even at 0.
do
    local q = CatalogSearchParams.new()
    q.Limit = 0
    check("Limit=0 still prints", tostring(q):find("Limit=0", 1, true) ~= nil, true)
end

-- ------------------------------------------------------ the coercion rules --
do
    local q = CatalogSearchParams.new()
    -- numbers TRUNCATE
    q.MinPrice = 1.5
    check("MinPrice truncates", q.MinPrice, 1)
    -- negatives are accepted
    q.MinPrice = -3
    check("MinPrice accepts negative", q.MinPrice, -3)
    -- a string member takes a number
    q.SearchKeyword = 5
    check("SearchKeyword takes a number", q.SearchKeyword, "5")
    -- a boolean member takes anything truthy
    q.IncludeOffSale = "yes"
    check("IncludeOffSale takes a truthy string", q.IncludeOffSale, true)
    -- an enum member takes ONLY an enum item
    check("enum member refuses a number",
        errorOf(function() q.CategoryFilter = 3 end),
        "Invalid value for enum 'CatalogCategoryFilter'")
    check("enum member refuses a string",
        errorOf(function() q.SortType = "x" end),
        "Invalid value for enum 'CatalogSortType'")
    -- a number member refuses a non-number, positioned and with no function name
    check("number member refuses a string",
        errorOf(function() q.MinPrice = "notanumber" end),
        "invalid argument #3 (number expected, got string)")
end

-- ------------------------------------------------------- the array members --
do
    local q = CatalogSearchParams.new()
    q.AssetTypes = {Enum.AvatarAssetType.TShirt, Enum.AvatarAssetType.Hat,
                    Enum.AvatarAssetType.Shirt}
    check("AssetTypes reads back", #q.AssetTypes, 3)
    check("AssetTypes element type", typeof(q.AssetTypes[2]), "EnumItem")
    -- enum VALUES, comma separated, no space
    check("AssetTypes in tostring",
        tostring(q):find("AssetTypes=2,8,11", 1, true) ~= nil, true)
    q.BundleTypes = {Enum.BundleType.BodyParts, Enum.BundleType.Animations}
    check("BundleTypes in tostring",
        tostring(q):find("BundleTypes=1,2", 1, true) ~= nil, true)
    -- a non-table is refused with the positioned wording
    check("array member refuses a non-table",
        errorOf(function() q.AssetTypes = 5 end),
        "invalid argument #3 (table expected, got number)")
    -- raw numbers inside the array get their own bare sentence
    check("array member refuses raw numbers",
        errorOf(function() q.AssetTypes = {1, 2} end),
        "Invalid value for property, should be an array of enum 'AvatarAssetType'")
end

-- --------------------------------------------------------------- equality ----
do
    local a, b = CatalogSearchParams.new(), CatalogSearchParams.new()
    check("two fresh params are equal", a == b, true)
    b.Limit = 10
    check("differ once a member differs", a == b, false)
end

-- an absent member is QUOTED for this type
check("absent member is quoted",
    errorOf(function() return p.NOT_A_REAL_MEMBER end),
    "'NOT_A_REAL_MEMBER' is not a valid member of CatalogSearchParams")

if failures == 0 then
    print("CATALOG-SEARCH-PARAMS OK")
else
    print(string.format("CATALOG-SEARCH-PARAMS FAILED (%d)", failures))
end
