// Ports of Medal's replace_locals.rs, alias_elimination.rs and
// slot_folding.rs. Slot folding substitutes a register-array slot's value
// into its single read; its soundness argument is Medal's (see the module
// comment of slot_folding.rs), and the guards that carry it are kept as is.
#include "AstPasses.hpp"

#include <algorithm>
#include <cmath>
#include <map>

namespace medal
{

bool containsLocal(const LocalRefs& refs, const RcLocal& local)
{
    for (const RcLocal* ref : refs)
        if (*ref == local)
            return true;
    return false;
}

// ------------------------------------------------------------------ reachable reads
//
// Upgrade over Medal: alias elimination and expression recovery fold a
// definition into the one read they find in the flat rest of its block, as if
// a local assigned in a block were dead after it. SSA destruction gives a
// value that reaches a join the join's local, so a local assigned in an if arm
// or a loop body is routinely read after that block as well
// (`if c then x = f(); y = x / 2 end; return x`), and the fold dropped the
// write that later read needed. The read found is the only one the definition
// reaches when nothing else in the function reads the local or, failing that,
// when no read is reachable from the definition without another write of the
// local first: in the rest of every enclosing block and, for an enclosing
// loop, in the next trip through it.

namespace
{

// The most statements one reachability question visits before it gives up
// and answers that the local may be read elsewhere.
constexpr std::size_t kReachableReadBudget = std::size_t(1) << 16;

void collectLocalReadsInto(const Block& block, LocalReadFacts& facts)
{
    for (const Statement& statement : block)
    {
        facts.hasGoto |= statement.is<Goto>();
        for (const RcLocal* local : valuesRead(statement))
            ++facts.counts[*local];
        forEachNestedBlock(statement, [&](const Block& nested) { collectLocalReadsInto(nested, facts); });
        if (const Do* scope = statement.as<Do>())
            collectLocalReadsInto(*scope->block, facts);
    }
}

bool isLoop(const Statement& statement)
{
    return statement.is<While>() || statement.is<Repeat>() || statement.is<NumericFor>() || statement.is<GenericFor>();
}

struct ReadScan
{
    const RcLocal& target;
    std::size_t reads = 0;
    std::size_t budget = kReachableReadBudget;

    // a second read, or out of budget: the answer is already no
    bool done() const { return reads > 1 || budget == 0; }

    void countReads(const Statement& statement)
    {
        for (const RcLocal* local : valuesRead(statement))
            if (*local == target)
                ++reads;
    }

    // Walks block[start..] the way control runs through it; true when every
    // way through writes the target, so nothing after the block sees the
    // value asked about. A jump out ends the walk unwritten, and wherever it
    // lands is walked by the caller anyway.
    bool scanRest(const Block& block, std::size_t start)
    {
        for (std::size_t index = start; index < block.size() && !done(); ++index)
        {
            --budget;
            const Statement& statement = block[index];
            countReads(statement);
            if (const If* conditional = statement.as<If>())
            {
                const bool thenWrites = scanRest(*conditional->thenBlock, 0);
                if (scanRest(*conditional->elseBlock, 0) && thenWrites)
                    return true;
            }
            else if (const Do* scope = statement.as<Do>())
            {
                if (scanRest(*scope->block, 0))
                    return true;
            }
            else if (isLoop(statement))
                // the body may not run at all
                forEachNestedBlock(statement, [&](const Block& body) { scanRest(body, 0); });
            else if (statement.is<Break>() || statement.is<Continue>() || statement.is<Return>() || statement.is<Goto>())
                return false;
            else if (containsLocal(valuesWritten(statement), target))
                return true;
        }
        return false;
    }

    // the next trip through an enclosing loop: its header and its whole body
    void scanLoop(const Statement& loop)
    {
        if (done())
            return;
        --budget;
        countReads(loop);
        forEachNestedBlock(loop, [&](const Block& body) { scanRest(body, 0); });
    }
};

} // namespace

LocalReadFacts collectLocalReads(const Block& block)
{
    LocalReadFacts facts;
    collectLocalReadsInto(block, facts);
    return facts;
}

bool onlyReachableRead(
    const Block& block, std::size_t index, const RcLocal& target, const std::vector<EnclosingStatement>& enclosing, const LocalReadFacts& facts)
{
    // reads are only ever removed after the count, so one is still exact
    if (const auto it = facts.counts.find(target); it != facts.counts.end() && it->second == 1)
        return true;
    if (facts.hasGoto)
        return false;
    ReadScan scan{target};
    scan.scanRest(block, index + 1);
    for (std::size_t level = enclosing.size(); level-- > 0 && !scan.done();)
    {
        const Statement& statement = (*enclosing[level].block)[enclosing[level].index];
        if (isLoop(statement))
            scan.scanLoop(statement);
        scan.scanRest(*enclosing[level].block, enclosing[level].index + 1);
    }
    return !scan.done() && scan.reads == 1;
}

// ------------------------------------------------------------------ replace_locals.rs

void replaceLocals(Block& block, const std::unordered_map<RcLocal, RcLocal, RcLocalHash>& map)
{
    for (Statement& statement : block)
    {
        for (RcLocal* local : valuesReadMut(statement))
            if (const auto it = map.find(*local); it != map.end())
                *local = it->second;
        for (RcLocal* local : valuesWrittenMut(statement))
            if (const auto it = map.find(*local); it != map.end())
                *local = it->second;
        postTraverseValues<bool>(statement, [&](LValue*, RValue* rvalue) -> std::optional<bool> {
            if (rvalue)
                if (auto* closure = rvalue->as<Closure>(); closure && closure->function)
                    replaceLocals(closure->function->body, map);
            return std::nullopt;
        });
        forEachNestedBlockMut(statement, [&](Block& nested) { replaceLocals(nested, map); });
    }
}

// ------------------------------------------------------------------ alias_elimination.rs

namespace
{

bool isStructured(const Statement& statement)
{
    return statement.is<If>() || statement.is<While>() || statement.is<Repeat>() || statement.is<NumericFor>() ||
           statement.is<GenericFor>();
}

bool isCompilerImport(const RValue& value)
{
    const Global* global = value.as<Global>();
    return global && global->origin == GlobalOrigin::CompilerImport;
}

std::optional<std::pair<RcLocal, RcLocal>> aliasAssignment(const Statement& statement)
{
    const Assign* assign = statement.as<Assign>();
    if (!assign || assign->left.size() != 1 || assign->right.size() != 1)
        return std::nullopt;
    const RcLocal* alias = assign->left[0].as<RcLocal>();
    const RcLocal* source = assign->right[0].as<RcLocal>();
    if (!alias || !source)
        return std::nullopt;
    return std::make_pair(*alias, *source);
}

// The flat rest of the block is all this scans; onlyReachableRead covers the
// code that runs after the block.
std::optional<std::size_t> singleReadStatement(const Block& block, std::size_t start, const RcLocal& alias,
    const std::vector<EnclosingStatement>& enclosing, const LocalReadFacts& facts)
{
    std::optional<std::size_t> readAt;
    for (std::size_t index = start; index < block.size(); ++index)
    {
        const Statement& statement = block[index];
        if (isStructured(statement))
            return std::nullopt;
        if (containsLocal(valuesWritten(statement), alias))
            return std::nullopt;
        for (const RcLocal* read : valuesRead(statement))
        {
            if (*read != alias)
                continue;
            if (readAt)
                return std::nullopt;
            readAt = index;
        }
    }
    if (readAt && !onlyReachableRead(block, start - 1, alias, enclosing, facts))
        return std::nullopt;
    return readAt;
}

bool replaceAfterSafePrefix(Statement& statement, const RcLocal& alias, const RcLocal& source)
{
    bool crossedEffect = false;
    const auto result = traverseValues<bool>(statement, [&](PreOrPost position, LValue*, RValue* rvalue) -> std::optional<bool> {
        if (!rvalue || position != PreOrPost::Post)
            return std::nullopt;
        if (const RcLocal* local = rvalue->as<RcLocal>(); local && *local == alias)
        {
            if (crossedEffect)
                return false;
            *rvalue = RValue(source);
            return true;
        }
        if (hasSideEffects(*rvalue) && !isCompilerImport(*rvalue))
            crossedEffect = true;
        return std::nullopt;
    });
    return result.value_or(false);
}

std::size_t eliminateBlockOnce(
    Block& block, const LocalSet& protectedLocals, const std::vector<EnclosingStatement>& enclosing, const LocalReadFacts& facts)
{
    std::size_t removed = 0;
    std::size_t index = 0;
    while (index < block.size())
    {
        const auto alias = aliasAssignment(block[index]);
        if (!alias || protectedLocals.count(alias->first))
        {
            ++index;
            continue;
        }
        const auto readAt = singleReadStatement(block, index + 1, alias->first, enclosing, facts);
        if (!readAt)
        {
            ++index;
            continue;
        }
        bool blocked = false;
        for (std::size_t i = index + 1; i <= *readAt && !blocked; ++i)
            blocked = containsLocal(valuesWritten(block[i]), alias->second);
        for (std::size_t i = index + 1; i < *readAt && !blocked; ++i)
            blocked = hasSideEffects(block[i]);
        if (blocked || !replaceAfterSafePrefix(block[*readAt], alias->first, alias->second))
        {
            ++index;
            continue;
        }
        block.erase(block.begin() + static_cast<std::ptrdiff_t>(index));
        ++removed;
    }
    return removed;
}

std::size_t eliminateAliasesInTree(
    Block& block, const LocalSet& protectedLocals, std::vector<EnclosingStatement>& enclosing, const LocalReadFacts& facts)
{
    std::size_t removed = 0;
    while (true)
    {
        const std::size_t changed = eliminateBlockOnce(block, protectedLocals, enclosing, facts);
        removed += changed;
        if (changed == 0)
            break;
    }
    for (std::size_t index = 0; index < block.size(); ++index)
    {
        enclosing.push_back(EnclosingStatement{&block, index});
        forEachNestedBlockMut(block[index], [&](Block& nested) { removed += eliminateAliasesInTree(nested, protectedLocals, enclosing, facts); });
        enclosing.pop_back();
    }
    return removed;
}

} // namespace

void collectReferenceCaptures(Block& block, LocalSet& protectedLocals)
{
    for (Statement& statement : block)
    {
        traverseRvalues(statement, [&](RValue& rvalue) {
            if (const auto* closure = rvalue.as<Closure>())
                for (const Upvalue& upvalue : closure->upvalues)
                    if (upvalue.kind == Upvalue::Kind::Ref)
                        protectedLocals.insert(upvalue.local);
        });
        forEachNestedBlockMut(statement, [&](Block& nested) { collectReferenceCaptures(nested, protectedLocals); });
    }
}

std::size_t eliminateAliasesWithProtected(Block& block, const std::vector<RcLocal>& protectedLocals)
{
    LocalSet protectedSet(protectedLocals.begin(), protectedLocals.end());
    collectReferenceCaptures(block, protectedSet);
    std::vector<EnclosingStatement> enclosing;
    return eliminateAliasesInTree(block, protectedSet, enclosing, collectLocalReads(block));
}

// ------------------------------------------------------------------ slot_folding.rs

namespace
{

// How far forward a fold looks for its read.
constexpr std::size_t kSlotScanLimit = 64;
// The largest magnitude at which a double still counts integers exactly.
constexpr double kExactIntegerLimit = 9007199254740992.0;

// A constant slot key: an integral number or a string. Every other literal
// shape is deliberately absent, so a table indexed by one is not folded.
struct SlotKey
{
    bool isName = false;
    std::int64_t integer = 0;
    Bytes name;
    friend bool operator==(const SlotKey& a, const SlotKey& b)
    {
        return a.isName == b.isName && (a.isName ? a.name == b.name : a.integer == b.integer);
    }
    friend bool operator<(const SlotKey& a, const SlotKey& b)
    {
        if (a.isName != b.isName)
            return !a.isName;
        return a.isName ? a.name < b.name : a.integer < b.integer;
    }
};

std::optional<SlotKey> slotKey(const RValue& value)
{
    const Literal* literal = value.as<Literal>();
    if (!literal)
        return std::nullopt;
    if (literal->isNumber())
    {
        const double key = literal->number;
        if (std::isfinite(key) && key == std::trunc(key) && std::fabs(key) < kExactIntegerLimit)
        {
            SlotKey slot;
            slot.integer = static_cast<std::int64_t>(key);
            return slot;
        }
        return std::nullopt;
    }
    if (literal->isString())
    {
        SlotKey slot;
        slot.isName = true;
        slot.name = literal->string;
        return slot;
    }
    return std::nullopt;
}

bool isSlot(const Index& index, const RcLocal& table, const SlotKey& key)
{
    const RcLocal* local = index.left->as<RcLocal>();
    if (!local || *local != table)
        return false;
    const auto indexKey = slotKey(*index.right);
    return indexKey && *indexKey == key;
}

struct SlotWrite
{
    RcLocal table;
    SlotKey key;
    const RValue* value;
};

std::optional<SlotWrite> slotWrite(const Statement& statement)
{
    const Assign* assign = statement.as<Assign>();
    if (!assign || assign->prefix || assign->parallel || assign->left.size() != 1 || assign->right.size() != 1)
        return std::nullopt;
    const Index* index = assign->left[0].as<Index>();
    if (!index)
        return std::nullopt;
    const RcLocal* table = index->left->as<RcLocal>();
    if (!table)
        return std::nullopt;
    auto key = slotKey(*index->right);
    if (!key)
        return std::nullopt;
    return SlotWrite{*table, std::move(*key), &assign->right[0]};
}

// Whether the statement provably writes `table[key]`. Do not broaden this to
// a computed key: Medal's slot_folding.rs explains why that is unsound.
bool writesSlot(const Statement& statement, const RcLocal& table, const SlotKey& key)
{
    const Assign* assign = statement.as<Assign>();
    if (!assign)
        return false;
    for (const LValue& lvalue : assign->left)
        if (const Index* index = lvalue.as<Index>(); index && isSlot(*index, table, key))
            return true;
    return false;
}

struct TableBindings
{
    std::map<RcLocal, std::size_t> writes;
    LocalSet literalBindings;
};

void collectTableBindings(const Block& block, TableBindings& bindings)
{
    for (const Statement& statement : block)
    {
        for (const RcLocal* written : valuesWritten(statement))
            ++bindings.writes[*written];
        if (const Assign* assign = statement.as<Assign>();
            assign && !assign->parallel && assign->left.size() == 1 && assign->right.size() == 1)
        {
            const RcLocal* target = assign->left[0].as<RcLocal>();
            if (target && assign->right[0].is<Table>())
                bindings.literalBindings.insert(*target);
        }
        forEachNestedBlock(statement, [&](const Block& nested) { collectTableBindings(nested, bindings); });
    }
}

struct SlotUses
{
    LocalSet opaque;
    LocalSet metatableTargets;
    std::map<std::pair<RcLocal, SlotKey>, std::size_t> reads;
    void recordRead(const RcLocal& table, SlotKey key) { ++reads[{table, std::move(key)}]; }
};

bool isSetmetatable(const RValue& callee)
{
    if (const Global* global = callee.as<Global>())
        return global->name == "setmetatable";
    if (const Index* index = callee.as<Index>())
    {
        const Literal* name = index->right->as<Literal>();
        return name && name->isString() && name->string == "setmetatable";
    }
    return false;
}

void rejectMetatableTargets(const Call& call, const LocalSet& candidates, SlotUses& uses)
{
    if (!isSetmetatable(*call.value))
        return;
    for (const RValue& argument : call.arguments)
        if (const RcLocal* local = argument.as<RcLocal>(); local && candidates.count(*local))
            uses.metatableTargets.insert(*local);
}

void scanRvalue(const RValue& value, const LocalSet& candidates, SlotUses& uses)
{
    if (const RcLocal* local = value.as<RcLocal>())
    {
        if (candidates.count(*local))
            uses.opaque.insert(*local);
        return;
    }
    if (const Index* index = value.as<Index>())
    {
        if (const RcLocal* table = index->left->as<RcLocal>(); table && candidates.count(*table))
        {
            if (auto key = slotKey(*index->right))
                uses.recordRead(*table, std::move(*key));
            else
                uses.opaque.insert(*table);
            // The key may still name other tables.
            scanRvalue(*index->right, candidates, uses);
            return;
        }
    }
    else if (value.is<Closure>())
    {
        // A closure body is a separate function this pass never walks, so a
        // captured table's slots could be touched out of sight.
        for (const RcLocal* captured : valuesRead(value))
            if (candidates.count(*captured))
                uses.opaque.insert(*captured);
        return;
    }
    else if (const Call* call = value.as<Call>())
        rejectMetatableTargets(*call, candidates, uses);
    else if (const Select* select = value.as<Select>())
    {
        if (const Call* selected = std::get_if<Call>(select))
            rejectMetatableTargets(*selected, candidates, uses);
    }
    for (const RValue* child : rvalues(value))
        scanRvalue(*child, candidates, uses);
}

void scanLvalue(const LValue& lvalue, const LocalSet& candidates, SlotUses& uses)
{
    const Index* index = lvalue.as<Index>();
    if (!index)
        return;
    if (const RcLocal* table = index->left->as<RcLocal>(); table && candidates.count(*table))
    {
        // A computed-key write does not disqualify the table (see Medal's
        // module comment); a computed-key read does, through scanRvalue.
        scanRvalue(*index->right, candidates, uses);
        return;
    }
    scanRvalue(*index->left, candidates, uses);
    scanRvalue(*index->right, candidates, uses);
}

void rejectAllMentioned(const Statement& statement, const LocalSet& candidates, SlotUses& uses)
{
    for (const RcLocal* local : valuesRead(statement))
        if (candidates.count(*local))
            uses.opaque.insert(*local);
    for (const RcLocal* local : valuesWritten(statement))
        if (candidates.count(*local))
            uses.opaque.insert(*local);
}

void collectSlotUses(const Block& block, const LocalSet& candidates, SlotUses& uses)
{
    for (const Statement& statement : block)
    {
        if (const Assign* assign = statement.as<Assign>())
        {
            for (const LValue& lvalue : assign->left)
                scanLvalue(lvalue, candidates, uses);
            for (const RValue& value : assign->right)
                scanRvalue(value, candidates, uses);
        }
        else if (const Call* call = statement.as<Call>())
        {
            rejectMetatableTargets(*call, candidates, uses);
            for (const RValue* value : rvalues(statement))
                scanRvalue(*value, candidates, uses);
        }
        else if (statement.is<MethodCall>() || statement.is<Return>() || statement.is<If>() || statement.is<While>() ||
                 statement.is<Repeat>() || statement.is<NumericFor>() || statement.is<GenericFor>() || statement.is<Empty>() ||
                 statement.is<Comment>() || statement.is<Break>() || statement.is<Continue>() || statement.is<Goto>() ||
                 statement.is<Label>())
        {
            for (const RValue* value : rvalues(statement))
                scanRvalue(*value, candidates, uses);
        }
        else
            rejectAllMentioned(statement, candidates, uses);
        forEachNestedBlock(statement, [&](const Block& nested) { collectSlotUses(nested, candidates, uses); });
    }
}

std::pair<LocalSet, SlotUses> foldableTables(const Block& block, const LocalSet& protectedLocals)
{
    TableBindings bindings;
    collectTableBindings(block, bindings);
    LocalSet candidates;
    for (const RcLocal& table : bindings.literalBindings)
    {
        const auto it = bindings.writes.find(table);
        if (!protectedLocals.count(table) && it != bindings.writes.end() && it->second == 1)
            candidates.insert(table);
    }
    if (candidates.empty())
        return {};
    SlotUses uses;
    collectSlotUses(block, candidates, uses);
    LocalSet foldable;
    for (const RcLocal& table : candidates)
        if (!uses.opaque.count(table) && !uses.metatableTargets.count(table))
            foldable.insert(table);
    return {std::move(foldable), std::move(uses)};
}

// A whitelist: a statement kind added later blocks by default.
bool blocksWindow(const Statement& statement)
{
    if (statement.is<Empty>() || statement.is<Comment>())
        return false;
    if (const Assign* assign = statement.as<Assign>())
    {
        for (const LValue& lvalue : assign->left)
            if (!lvalue.is<RcLocal>())
                return true;
        return hasSideEffects(statement);
    }
    return true;
}

std::size_t countSlotReadsRvalue(const RValue& value, const RcLocal& table, const SlotKey& key)
{
    if (const Index* index = value.as<Index>(); index && isSlot(*index, table, key))
        return 1;
    std::size_t count = 0;
    for (const RValue* child : rvalues(value))
        count += countSlotReadsRvalue(*child, table, key);
    return count;
}

std::size_t countSlotReads(const Statement& statement, const RcLocal& table, const SlotKey& key)
{
    std::size_t count = 0;
    if (const Assign* assign = statement.as<Assign>())
    {
        for (const LValue& lvalue : assign->left)
        {
            const Index* index = lvalue.as<Index>();
            if (!index || isSlot(*index, table, key))
                continue; // writing the slot is not reading it
            count += countSlotReadsRvalue(*index->left, table, key);
            count += countSlotReadsRvalue(*index->right, table, key);
        }
        for (const RValue& value : assign->right)
            count += countSlotReadsRvalue(value, table, key);
        return count;
    }
    for (const RValue* value : rvalues(statement))
        count += countSlotReadsRvalue(*value, table, key);
    return count;
}

bool slotDeadAfter(const Statement& readStatement, const RcLocal& table, const SlotKey& key, const SlotUses& uses)
{
    if (writesSlot(readStatement, table, key))
        return true;
    const auto it = uses.reads.find({table, key});
    return it != uses.reads.end() && it->second == 1;
}

struct Fold
{
    std::size_t write = 0;
    std::size_t read = 0;
    RcLocal table;
    SlotKey key;
    RValue value;
};

std::optional<Fold> findFold(const Block& block, std::size_t start, const LocalSet& foldable, const SlotUses& uses)
{
    const auto write = slotWrite(block[start]);
    if (!write || !foldable.count(write->table))
        return std::nullopt;
    const RValue& value = *write->value;
    // A value that reads the slot it is written to cannot move.
    if (countSlotReadsRvalue(value, write->table, write->key) > 0)
        return std::nullopt;

    const bool effectful = hasSideEffects(value);
    const std::size_t limit = std::min(start + kSlotScanLimit, block.empty() ? 0 : block.size() - 1);
    std::optional<std::size_t> readAt;
    for (std::size_t index = start + 1; index <= limit; ++index)
    {
        const Statement& statement = block[index];
        if (isStructured(statement))
            break;
        const std::size_t reads = countSlotReads(statement, write->table, write->key);
        if (reads > 1)
            return std::nullopt;
        if (reads == 1)
        {
            readAt = index;
            break;
        }
        if (blocksWindow(statement))
            break;
        if (effectful && !values(statement).empty())
            return std::nullopt;
    }
    if (!readAt)
        return std::nullopt;
    const std::size_t read = *readAt;
    // The value is evaluated at the read instead, so every local it reads
    // must still hold the same thing there.
    const LocalRefs sources = valuesRead(value);
    if (!sources.empty())
    {
        for (std::size_t i = start + 1; i <= read; ++i)
            for (const RcLocal* written : valuesWritten(block[i]))
                if (containsLocal(sources, *written))
                    return std::nullopt;
    }
    if (!slotDeadAfter(block[read], write->table, write->key, uses))
        return std::nullopt;
    return Fold{start, read, write->table, write->key, value};
}

bool hasObservableEffect(const RValue& value, const LocalSet& foldable)
{
    if (const Index* index = value.as<Index>())
    {
        const RcLocal* table = index->left->as<RcLocal>();
        if (table && foldable.count(*table) && slotKey(*index->right))
            return false;
    }
    return hasSideEffects(value) && !isCompilerImport(value);
}

bool isOrderSensitive(const RValue& value)
{
    return hasSideEffects(value) || !valuesRead(value).empty();
}

std::optional<bool> placeValue(RValue& target, const Fold& fold, const LocalSet& foldable, bool guarded, bool& crossed)
{
    if (const Index* index = target.as<Index>(); index && isSlot(*index, fold.table, fold.key))
    {
        if (guarded && crossed)
            return false;
        target = fold.value;
        return true;
    }
    if (Binary* binary = target.as<Binary>();
        binary && (binary->operation == BinaryOperation::And || binary->operation == BinaryOperation::Or))
    {
        // the right operand may not be evaluated at all
        if (auto placed = placeValue(*binary->left, fold, foldable, guarded, crossed))
            return placed;
        crossed = true;
        return placeValue(*binary->right, fold, foldable, guarded, crossed);
    }
    if (Conditional* conditional = target.as<Conditional>())
    {
        if (auto placed = placeValue(*conditional->condition, fold, foldable, guarded, crossed))
            return placed;
        crossed = true;
        if (auto placed = placeValue(*conditional->thenValue, fold, foldable, guarded, crossed))
            return placed;
        return placeValue(*conditional->elseValue, fold, foldable, guarded, crossed);
    }
    MethodCall* methodCall = target.as<MethodCall>();
    if (!methodCall)
        if (Select* select = target.as<Select>())
            methodCall = std::get_if<MethodCall>(select);
    if (methodCall)
    {
        // the method lookup runs between the object and the arguments
        if (auto placed = placeValue(*methodCall->value, fold, foldable, guarded, crossed))
            return placed;
        crossed = true;
        for (RValue& argument : methodCall->arguments)
            if (auto placed = placeValue(argument, fold, foldable, guarded, crossed))
                return placed;
        return std::nullopt;
    }
    for (RValue* child : rvaluesMut(target))
        if (auto placed = placeValue(*child, fold, foldable, guarded, crossed))
            return placed;
    // the node's own effect happens after its children are evaluated
    if (hasObservableEffect(target, foldable))
        crossed = true;
    return std::nullopt;
}

bool applyFold(Block& block, const Fold& fold, const LocalSet& foldable)
{
    const bool guarded = isOrderSensitive(fold.value);
    bool crossed = false;
    Statement& statement = block[fold.read];
    std::optional<bool> placed;
    if (Assign* assign = statement.as<Assign>())
    {
        // Luau does not specify whether targets' subexpressions evaluate
        // before or after the values.
        bool inTarget = false;
        for (const LValue& lvalue : assign->left)
        {
            const Index* index = lvalue.as<Index>();
            if (index && !isSlot(*index, fold.table, fold.key) &&
                (countSlotReadsRvalue(*index->left, fold.table, fold.key) > 0 ||
                    countSlotReadsRvalue(*index->right, fold.table, fold.key) > 0))
                inTarget = true;
        }
        if (inTarget && guarded)
            return false;
        for (const LValue& lvalue : assign->left)
            if (const Index* index = lvalue.as<Index>();
                index && (hasObservableEffect(*index->left, foldable) || hasObservableEffect(*index->right, foldable)))
                crossed = true;
        if (inTarget)
        {
            for (LValue& lvalue : assign->left)
            {
                Index* index = lvalue.as<Index>();
                if (!index)
                    continue;
                auto result = placeValue(*index->left, fold, foldable, guarded, crossed);
                if (!result)
                    result = placeValue(*index->right, fold, foldable, guarded, crossed);
                if (result)
                {
                    placed = result;
                    break;
                }
            }
        }
        else
        {
            for (RValue& value : assign->right)
                if (auto result = placeValue(value, fold, foldable, guarded, crossed))
                {
                    placed = result;
                    break;
                }
        }
    }
    else
    {
        for (RValue* value : rvaluesMut(statement))
            if (auto result = placeValue(*value, fold, foldable, guarded, crossed))
            {
                placed = result;
                break;
            }
    }
    if (placed != true)
        return false;
    block.erase(block.begin() + static_cast<std::ptrdiff_t>(fold.write));
    return true;
}

std::size_t foldBlock(Block& block, const LocalSet& foldable, SlotUses& uses)
{
    std::size_t folds = 0;
    std::size_t index = block.size();
    // Backwards, retrying the same index after a fold: the merged read that
    // takes the removed write's place is often the next link of the chain.
    while (index > 0)
    {
        --index;
        while (index < block.size())
        {
            const auto fold = findFold(block, index, foldable, uses);
            if (!fold || !applyFold(block, *fold, foldable))
                break;
            if (const auto it = uses.reads.find({fold->table, fold->key}); it != uses.reads.end())
                --it->second;
            ++folds;
        }
    }
    return folds;
}

std::size_t foldTree(Block& block, const LocalSet& foldable, SlotUses& uses)
{
    std::size_t folds = 0;
    for (Statement& statement : block)
        forEachNestedBlockMut(statement, [&](Block& nested) { folds += foldTree(nested, foldable, uses); });
    return folds + foldBlock(block, foldable, uses);
}

} // namespace

std::size_t foldTableSlots(Block& block, const std::vector<RcLocal>& protectedLocals)
{
    LocalSet protectedSet(protectedLocals.begin(), protectedLocals.end());
    collectReferenceCaptures(block, protectedSet);
    auto [foldable, uses] = foldableTables(block, protectedSet);
    if (foldable.empty())
        return 0;
    return foldTree(block, foldable, uses);
}

} // namespace medal
