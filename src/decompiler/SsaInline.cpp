// Medal's cfg/src/ssa/inline.rs: single-use locals are inlined into the one
// expression that reads them, unused pure assignments go, `t = {} t.a = 1`
// folds into `t = { a = 1 }`, and SETLISTs fold into their constructor.
#include "Ssa.hpp"

#include <algorithm>
#include <unordered_set>

namespace medal::cfg
{

namespace
{

using LocalUsages = std::unordered_map<RcLocal, std::size_t, RcLocalHash>;
using LocalToGroup = std::unordered_map<RcLocal, std::size_t, RcLocalHash>;

bool hasOpenTableTail(const Table& table)
{
    if (table.fields.empty())
        return false;
    const TableField& last = table.fields.back();
    return !last.key && (last.value.is<VarArg>() || last.value.is<Call>() || last.value.is<MethodCall>());
}

bool readsLocal(const RValue& value, const RcLocal& local)
{
    for (const RcLocal* read : valuesRead(value))
        if (*read == local)
            return true;
    return false;
}

std::size_t foldTableFields(Block& block, const std::unordered_set<RcLocal, RcLocalHash>& effectObservableLocals)
{
    std::size_t folded = 0;
    std::size_t index = 0;
    while (index < block.size())
    {
        const Assign* assign = block[index].as<Assign>();
        const Table* table = assign && !assign->parallel && assign->left.size() == 1 && assign->right.size() == 1 ? assign->right[0].as<Table>()
                                                                                                                   : nullptr;
        const RcLocal* objectPtr = table && !hasOpenTableTail(*table) ? assign->left[0].as<RcLocal>() : nullptr;
        if (!objectPtr)
        {
            ++index;
            continue;
        }
        const std::size_t tableIndex = index;
        const RcLocal objectLocal = *objectPtr;
        ++index;
        while (index < block.size())
        {
            const Assign* field = block[index].as<Assign>();
            if (!field || field->prefix || field->parallel || field->left.size() != 1 || field->right.size() != 1)
                break;
            const Index* target = field->left[0].as<Index>();
            if (!target)
                break;
            const RcLocal* root = target->left->as<RcLocal>();
            if (!root || *root != objectLocal)
                break;
            RValue key = *target->right;
            RValue value = field->right[0];
            if ((effectObservableLocals.count(objectLocal) && (hasSideEffects(key) || hasSideEffects(value))) || readsLocal(key, objectLocal)
                || readsLocal(value, objectLocal))
                break;
            Table& constructor = *block[tableIndex].as<Assign>()->right[0].as<Table>();
            // A constructor template reserves a slot (holding nil) for every key
            // the author wrote; filling it keeps the field in place.
            TableField* reserved = nullptr;
            for (TableField& slot : constructor.fields)
                if (slot.key && *slot.key == key && slot.value.is<Literal>() && slot.value.as<Literal>()->kind == Literal::Kind::Nil)
                {
                    reserved = &slot;
                    break;
                }
            if (reserved)
                reserved->value = std::move(value);
            else
                constructor.fields.push_back(TableField{std::move(key), std::move(value)});
            block.erase(block.begin() + static_cast<std::ptrdiff_t>(index));
            ++folded;
        }
    }
    return folded;
}

std::size_t foldSetLists(Block& block, LocalUsages& localUsages)
{
    std::size_t folded = 0;
    for (std::size_t setIndex = 0; setIndex < block.size(); ++setIndex)
    {
        const SetList* setListPtr = block[setIndex].as<SetList>();
        if (!setListPtr || setListPtr->index == 0)
            continue;
        const SetList setList = *setListPtr;
        const std::size_t expectedValues = setList.index - 1;

        std::size_t searchBefore = setIndex;
        RcLocal definedLocal = setList.objectLocal;
        struct Alias
        {
            std::size_t index;
            RcLocal target;
            RcLocal source;
        };
        std::vector<Alias> aliases;
        std::optional<std::size_t> tableIndex;
        while (true)
        {
            std::optional<std::size_t> definition;
            for (std::size_t i = searchBefore; i-- > 0;)
            {
                bool writes = false;
                for (const RcLocal* written : valuesWritten(block[i]))
                    writes = writes || *written == definedLocal;
                if (writes)
                {
                    definition = i;
                    break;
                }
            }
            if (!definition)
                break;
            const Assign* assign = block[*definition].as<Assign>();
            if (!assign || assign->parallel || assign->left.size() != 1 || assign->right.size() != 1)
                break;
            const RcLocal* target = assign->left[0].as<RcLocal>();
            if (!target || *target != definedLocal)
                break;
            if (assign->right[0].is<Table>())
            {
                tableIndex = *definition;
                break;
            }
            const RcLocal* source = assign->right[0].as<RcLocal>();
            if (!source)
                break;
            const auto usage = localUsages.find(definedLocal);
            if (usage == localUsages.end() || usage->second != 1)
                break;
            aliases.push_back({*definition, definedLocal, *source});
            definedLocal = *source;
            searchBefore = *definition;
        }
        if (!tableIndex)
            continue;

        const Table& table = *block[*tableIndex].as<Assign>()->right[0].as<Table>();
        std::size_t positional = 0;
        for (const TableField& field : table.fields)
            positional += field.key ? 0 : 1;
        if (hasOpenTableTail(table) || positional != expectedValues)
            continue;
        std::vector<RcLocal> protectedLocals;
        for (const Alias& alias : aliases)
            protectedLocals.push_back(alias.target);
        protectedLocals.push_back(definedLocal);
        const auto isProtected = [&](const RcLocal& local) { return std::find(protectedLocals.begin(), protectedLocals.end(), local) != protectedLocals.end(); };
        bool readsCrossed = false;
        for (const RValue& value : setList.values)
            for (const RcLocal* read : valuesRead(value))
                readsCrossed = readsCrossed || isProtected(*read);
        if (setList.tail)
            for (const RcLocal* read : valuesRead(*setList.tail))
                readsCrossed = readsCrossed || isProtected(*read);
        const auto objectUsage = localUsages.find(setList.objectLocal);
        if (readsCrossed || objectUsage == localUsages.end() || objectUsage->second == 0)
            continue;

        std::unordered_set<std::size_t> aliasIndices;
        for (const Alias& alias : aliases)
            aliasIndices.insert(alias.index);
        bool keepInPlace = true;
        for (std::size_t i = *tableIndex + 1; i < setIndex; ++i)
            keepInPlace = keepInPlace && (aliasIndices.count(i) || block[i].is<Empty>());
        if (!keepInPlace)
        {
            bool movable = valuesRead(RValue(table)).empty();
            for (const TableField& field : table.fields)
                movable = movable && !(field.key && hasSideEffects(*field.key)) && !hasSideEffects(field.value);
            bool unobserved = true;
            for (std::size_t i = *tableIndex + 1; i < setIndex && unobserved; ++i)
            {
                if (aliasIndices.count(i))
                    continue;
                for (const RcLocal* read : valuesRead(block[i]))
                    unobserved = unobserved && !isProtected(*read);
                for (const RcLocal* written : valuesWritten(block[i]))
                    unobserved = unobserved && !isProtected(*written);
            }
            if (!movable || !unobserved)
                continue;
        }

        Assign tableAssign = *block[*tableIndex].as<Assign>();
        Table& constructor = *tableAssign.right[0].as<Table>();
        for (const RValue& value : setList.values)
            constructor.fields.push_back(TableField{std::nullopt, value});
        if (setList.tail)
            constructor.fields.push_back(TableField{std::nullopt, *setList.tail});
        --localUsages[setList.objectLocal];

        if (keepInPlace)
        {
            block[*tableIndex] = Statement(std::move(tableAssign));
            block[setIndex] = Empty{};
        }
        else
        {
            block[*tableIndex] = Empty{};
            for (const Alias& alias : aliases)
            {
                block[alias.index] = Empty{};
                --localUsages[alias.source];
            }
            block[setIndex] = Statement(std::move(tableAssign));
        }
        ++folded;
    }
    return folded;
}

BinaryOperation mirrorComparator(BinaryOperation op)
{
    switch (op)
    {
    case BinaryOperation::LessThanOrEqual: return BinaryOperation::GreaterThanOrEqual;
    case BinaryOperation::GreaterThanOrEqual: return BinaryOperation::LessThanOrEqual;
    case BinaryOperation::LessThan: return BinaryOperation::GreaterThan;
    case BinaryOperation::GreaterThan: return BinaryOperation::LessThan;
    default: return op;
    }
}

// Replaces the read of `read` in `node` with `newValue`, unless a side effect
// would be evaluated before it. Returns whether it did.
template<class F>
std::optional<bool> inlineCallback(PreOrPost order, RValue* rvalue, const RcLocal& read, std::optional<RValue>& newValue, bool newValueHasSideEffects,
    F&&)
{
    if (!rvalue)
        return std::nullopt;
    if (order == PreOrPost::Pre)
    {
        if (Binary* binary = rvalue->as<Binary>(); binary && isComparator(binary->operation) && hasSideEffects(*binary->left))
            if (const RcLocal* local = binary->right->as<RcLocal>(); local && *local == read)
            {
                *binary->right = std::move(*binary->left);
                *binary->left = std::move(*newValue);
                newValue.reset();
                binary->operation = mirrorComparator(binary->operation);
                return true;
            }
        return std::nullopt;
    }
    if (const RcLocal* local = rvalue->as<RcLocal>(); local && *local == read)
    {
        *rvalue = std::move(*newValue);
        newValue.reset();
        return true;
    }
    if (newValueHasSideEffects && hasSideEffects(*rvalue))
        return false;
    return std::nullopt;
}

bool tryInlineStatement(Statement& statement, const RcLocal& read, std::optional<RValue>& newValue, bool newValueHasSideEffects)
{
    auto callback = [&](PreOrPost order, LValue*, RValue* rvalue) -> std::optional<bool> {
        return inlineCallback(order, rvalue, read, newValue, newValueHasSideEffects, 0);
    };
    return traverseValues<bool>(statement, callback).value_or(false);
}

// Medal's TraverseSelf: the value itself is the single child visited.
bool tryInlineValue(RValue& value, const RcLocal& read, std::optional<RValue>& newValue, bool newValueHasSideEffects)
{
    auto callback = [&](PreOrPost order, LValue*, RValue* rvalue) -> std::optional<bool> {
        return inlineCallback(order, rvalue, read, newValue, newValueHasSideEffects, 0);
    };
    if (auto result = callback(PreOrPost::Pre, nullptr, &value))
        return *result;
    if (auto result = traverseValues<bool>(value, callback))
        return *result;
    if (auto result = callback(PreOrPost::Post, nullptr, &value))
        return *result;
    return false;
}

class Inliner
{
public:
    Inliner(Function& function, const LocalToGroup& localToGroup, const UpvalueGroups& upvalueToGroup, LocalUsages& localUsages)
        : function_(function)
        , localToGroup_(localToGroup)
        , upvalueToGroup_(upvalueToGroup)
        , localUsages_(localUsages)
    {
    }

    bool inlineRvalues()
    {
        for (NodeIndex node : function_.blockIndices())
        {
            inlineIntoStatements(node);
            inlineIntoEdges(node);
        }
        return changed_;
    }

private:
    std::size_t usage(const RcLocal& local) const
    {
        const auto it = localUsages_.find(local);
        return it == localUsages_.end() ? 0 : it->second;
    }

    void decrementUsages(const Statement& statement)
    {
        for (const RcLocal* local : valuesRead(statement))
        {
            auto& count = localUsages_[*local];
            if (count > 0)
                --count;
        }
    }

    std::vector<std::optional<RcLocal>> singleUseReads(const LocalRefs& reads) const
    {
        std::vector<std::optional<RcLocal>> out;
        for (const RcLocal* local : reads)
            if (usage(*local) == 1 && !upvalueToGroup_.contains(*local))
                out.emplace_back(*local);
        return out;
    }

    static bool anyCandidate(const std::vector<std::optional<RcLocal>>& candidates)
    {
        for (const auto& candidate : candidates)
            if (candidate)
                return true;
        return false;
    }

    bool readsWrittenGroup(const Statement& statement, const std::unordered_set<std::size_t>& groupsWritten) const
    {
        for (const RcLocal* local : valuesRead(statement))
        {
            const auto group = localToGroup_.find(*local);
            if (group != localToGroup_.end() && groupsWritten.count(group->second))
                return true;
        }
        return false;
    }

    void addWrittenGroups(const Statement& statement, std::unordered_set<std::size_t>& groupsWritten) const
    {
        for (const RcLocal* local : valuesWritten(statement))
        {
            const auto group = localToGroup_.find(*local);
            if (group != localToGroup_.end())
                groupsWritten.insert(group->second);
        }
    }

    bool newValueHasSideEffects(const RValue& value) const
    {
        if (hasSideEffects(value))
            return true;
        for (const RcLocal* read : valuesRead(value))
            if (upvalueToGroup_.contains(*read))
                return true;
        return false;
    }

    void inlineIntoStatements(NodeIndex node)
    {
        Block& block = *function_.block(node);
        std::vector<std::vector<std::optional<RcLocal>>> statToValuesRead;
        statToValuesRead.reserve(block.size());
        for (const Statement& statement : block)
            statToValuesRead.push_back(singleUseReads(valuesRead(statement)));

        std::size_t index = 0;
        while (index < block.size())
        {
            std::unordered_set<std::size_t> groupsWritten;
            bool allowSideEffects = true;
            bool restart = false;
            for (std::size_t statIndex = index; statIndex-- > 0;)
            {
                if (!anyCandidate(statToValuesRead[index]))
                    break;
                for (const RcLocal* written : valuesWritten(block[statIndex]))
                    if (upvalueToGroup_.contains(*written))
                        allowSideEffects = false;
                if (readsWrittenGroup(block[statIndex], groupsWritten))
                    continue;

                const Assign* assign = block[statIndex].as<Assign>();
                if (assign && assign->right.size() == 1)
                {
                    const bool sideEffects = newValueHasSideEffects(assign->right[0]);
                    if (!sideEffects || allowSideEffects)
                    {
                        const RcLocal* local = assign->left.size() == 1 ? assign->left[0].as<RcLocal>() : nullptr;
                        std::optional<RcLocal>* read = nullptr;
                        if (local)
                            for (auto& candidate : statToValuesRead[index])
                                if (candidate && *candidate == *local)
                                {
                                    read = &candidate;
                                    break;
                                }
                        if (read)
                        {
                            Assign& mutableAssign = *block[statIndex].as<Assign>();
                            std::optional<RValue> newValue = std::move(mutableAssign.right.back());
                            mutableAssign.right.pop_back();
                            const RcLocal readLocal = **read;
                            if (tryInlineStatement(block[index], readLocal, newValue, sideEffects))
                            {
                                for (RValue* rvalue : rvaluesMut(block[index]))
                                    *rvalue = reduce(std::move(*rvalue));
                                decrementUsages(block[statIndex]);
                                block[statIndex] = Empty{};
                                read->reset();
                                changed_ = true;
                                restart = true;
                                break;
                            }
                            block[statIndex].as<Assign>()->right.push_back(std::move(*newValue));
                        }
                        else if (GenericForInit* init = block[index].as<GenericForInit>(); init && genericForSuffixMatches(*init, *assign, statToValuesRead[index]))
                        {
                            const std::size_t startIndex = init->assign.right.size() - assign->left.size();
                            bool leadingSideEffects = false;
                            for (std::size_t i = 0; i < startIndex; ++i)
                                leadingSideEffects = leadingSideEffects || hasSideEffects(init->assign.right[i]);
                            if (!sideEffects || !leadingSideEffects)
                            {
                                Assign& mutableAssign = *block[statIndex].as<Assign>();
                                RValue newValue = std::move(mutableAssign.right.back());
                                mutableAssign.right.pop_back();
                                std::vector<RcLocal> oldLocals;
                                for (std::size_t i = startIndex; i < init->assign.right.size(); ++i)
                                    oldLocals.push_back(*init->assign.right[i].as<RcLocal>());
                                init->assign.right.erase(init->assign.right.begin() + static_cast<std::ptrdiff_t>(startIndex), init->assign.right.end());
                                init->assign.right.push_back(std::move(newValue));
                                decrementUsages(block[statIndex]);
                                block[statIndex] = Empty{};
                                for (const RcLocal& oldLocal : oldLocals)
                                    for (auto& candidate : statToValuesRead[index])
                                        if (candidate && *candidate == oldLocal)
                                        {
                                            candidate.reset();
                                            break;
                                        }
                                changed_ = true;
                                restart = true;
                                break;
                            }
                        }
                    }
                }
                addWrittenGroups(block[statIndex], groupsWritten);
                allowSideEffects = allowSideEffects && !hasSideEffects(block[statIndex]);
            }
            if (!restart)
                ++index;
        }
    }

    // The trailing locals of the generic-for init are exactly what the
    // assignment wrote, in order, and each is a single-use read there.
    static bool genericForSuffixMatches(const GenericForInit& init, const Assign& assign, const std::vector<std::optional<RcLocal>>& candidates)
    {
        std::vector<const RcLocal*> suffix;
        for (auto it = init.assign.right.rbegin(); it != init.assign.right.rend(); ++it)
        {
            const RcLocal* local = it->as<RcLocal>();
            if (!local)
                break;
            suffix.push_back(local);
        }
        if (suffix.size() != assign.left.size())
            return false;
        for (std::size_t i = 0; i < suffix.size(); ++i)
        {
            const RcLocal* left = assign.left[assign.left.size() - 1 - i].as<RcLocal>();
            if (!left || *left != *suffix[i])
                return false;
        }
        for (const LValue& lvalue : assign.left)
        {
            const RcLocal* local = lvalue.as<RcLocal>();
            bool found = false;
            if (local)
                for (const auto& candidate : candidates)
                    found = found || (candidate && *candidate == *local);
            if (!found)
                return false;
        }
        return true;
    }

    void inlineIntoEdges(NodeIndex node)
    {
        std::vector<EdgeIndex> edgeIds;
        for (const CfgEdgeRef& edge : function_.edges(node))
            edgeIds.push_back(edge.id);
        for (EdgeIndex edge : edgeIds)
        {
            std::vector<std::vector<std::optional<RcLocal>>> argToValuesRead;
            for (const auto& [param, argument] : function_.graph().edgeWeight(edge)->arguments)
                argToValuesRead.push_back(singleUseReads(valuesRead(argument)));
            std::size_t index = 0;
            while (index < argToValuesRead.size())
            {
                std::unordered_set<std::size_t> groupsWritten;
                bool restart = false;
                bool skip = false;
                Block& block = *function_.block(node);
                for (std::size_t statIndex = block.size(); statIndex-- > 0;)
                {
                    if (!anyCandidate(argToValuesRead[index]))
                        break;
                    for (const RcLocal* written : valuesWritten(block[statIndex]))
                        if (upvalueToGroup_.contains(*written))
                            skip = true;
                    if (skip)
                        break;
                    if (readsWrittenGroup(block[statIndex], groupsWritten))
                        continue;
                    const Assign* assign = block[statIndex].as<Assign>();
                    if (assign && assign->right.size() == 1)
                    {
                        const bool sideEffects = newValueHasSideEffects(assign->right[0]);
                        const RcLocal* local = assign->left.size() == 1 ? assign->left[0].as<RcLocal>() : nullptr;
                        std::optional<RcLocal>* read = nullptr;
                        if (!sideEffects && local)
                            for (auto& candidate : argToValuesRead[index])
                                if (candidate && *candidate == *local)
                                {
                                    read = &candidate;
                                    break;
                                }
                        if (read)
                        {
                            Assign& mutableAssign = *block[statIndex].as<Assign>();
                            std::optional<RValue> newValue = std::move(mutableAssign.right.back());
                            mutableAssign.right.pop_back();
                            const RcLocal readLocal = **read;
                            RValue& argument = function_.graph().edgeWeight(edge)->arguments[index].second;
                            if (tryInlineValue(argument, readLocal, newValue, sideEffects))
                            {
                                decrementUsages(block[statIndex]);
                                block[statIndex] = Empty{};
                                read->reset();
                                changed_ = true;
                                restart = true;
                                break;
                            }
                            block[statIndex].as<Assign>()->right.push_back(std::move(*newValue));
                        }
                    }
                    addWrittenGroups(block[statIndex], groupsWritten);
                }
                if (!restart)
                    ++index;
            }
        }
    }

    Function& function_;
    const LocalToGroup& localToGroup_;
    const UpvalueGroups& upvalueToGroup_;
    LocalUsages& localUsages_;
    bool changed_ = false;
};

void removeEmpty(Block& block)
{
    block.erase(std::remove_if(block.begin(), block.end(), [](const Statement& s) { return s.is<Empty>(); }), block.end());
}

} // namespace

bool inlineFunction(Function& function, const LocalToGroup& localToGroup, const UpvalueGroups& upvalueToGroup)
{
    std::unordered_set<std::size_t> observableGroups;
    std::unordered_set<RcLocal, RcLocalHash> effectObservableLocals;
    for (const auto& [upvalue, group] : upvalueToGroup.entries())
        for (const RcLocal* local : {&upvalue, &group})
        {
            effectObservableLocals.insert(*local);
            if (const auto found = localToGroup.find(*local); found != localToGroup.end())
                observableGroups.insert(found->second);
        }
    for (const auto& [local, group] : localToGroup)
        if (observableGroups.count(group))
            effectObservableLocals.insert(local);

    LocalUsages localUsages;
    for (NodeIndex node : function.blockIndices())
        for (const RcLocal* read : function.valuesRead(node))
            ++localUsages[*read];

    bool anyChange = false;
    bool changed = true;
    while (changed)
    {
        changed = false;
        anyChange = Inliner(function, localToGroup, upvalueToGroup, localUsages).inlineRvalues() || anyChange;

        // remove unused locals
        for (NodeIndex node : function.blockIndices())
        {
            Block& block = *function.block(node);
            for (Statement& statement : block)
            {
                const Assign* assign = statement.as<Assign>();
                if (!assign || assign->left.size() != 1 || assign->right.size() != 1)
                    continue;
                const RcLocal* local = assign->left[0].as<RcLocal>();
                if (!local || upvalueToGroup.contains(*local))
                    continue;
                const auto usage = localUsages.find(*local);
                if (usage != localUsages.end() && usage->second != 0)
                    continue;
                const RValue& value = assign->right[0];
                if (hasSideEffects(value))
                {
                    std::optional<Statement> replacement;
                    if (const Call* call = value.as<Call>())
                        replacement = Statement(*call);
                    else if (const MethodCall* methodCall = value.as<MethodCall>())
                        replacement = Statement(*methodCall);
                    else if (const Select* select = value.as<Select>())
                    {
                        if (const Call* selectedCall = std::get_if<Call>(select))
                            replacement = Statement(*selectedCall);
                        else if (const MethodCall* selectedMethod = std::get_if<MethodCall>(select))
                            replacement = Statement(*selectedMethod);
                    }
                    if (replacement)
                    {
                        statement = std::move(*replacement);
                        changed = true;
                    }
                }
                else
                {
                    statement = Empty{};
                    changed = true;
                }
            }
        }

        for (NodeIndex node : function.blockIndices())
        {
            Block& block = *function.block(node);
            removeEmpty(block);
            changed = foldTableFields(block, effectObservableLocals) != 0 || changed;
            changed = foldSetLists(block, localUsages) != 0 || changed;
        }
        anyChange = anyChange || changed;
    }
    for (NodeIndex node : function.blockIndices())
        removeEmpty(*function.block(node));
    return anyChange;
}

} // namespace medal::cfg
