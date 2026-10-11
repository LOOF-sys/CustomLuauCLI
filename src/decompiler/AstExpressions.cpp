// A port of Medal's expression_recovery.rs: conditional expressions from
// if/else assigning one local, `and`/`or` chains from guarded assignments, and
// single-use temporaries folded back into the expression that consumes them.
#include "AstPasses.hpp"

#include <algorithm>

namespace medal
{

namespace
{

ExpressionRecovery& operator+=(ExpressionRecovery& a, const ExpressionRecovery& b)
{
    a.conditionals += b.conditionals;
    a.shortCircuits += b.shortCircuits;
    a.inlinedTemporaries += b.inlinedTemporaries;
    return a;
}

bool isStructured(const Statement& statement)
{
    return statement.is<If>() || statement.is<While>() || statement.is<Repeat>() || statement.is<NumericFor>() ||
           statement.is<GenericFor>();
}

std::optional<std::pair<RcLocal, RValue>> singleLocalAssignment(const Block& block)
{
    if (block.size() != 1)
        return std::nullopt;
    const Assign* assign = block[0].as<Assign>();
    if (!assign || assign->prefix || assign->parallel || assign->left.size() != 1 || assign->right.size() != 1)
        return std::nullopt;
    const RcLocal* target = assign->left[0].as<RcLocal>();
    if (!target)
        return std::nullopt;
    return std::make_pair(*target, assign->right[0]);
}

// What every fold in one function body consults besides the block it works
// in: the protected locals, the read counts, and the statements enclosing the
// block, outermost first.
struct RecoveryScope
{
    const LocalSet& protectedLocals;
    const LocalReadFacts& facts;
    std::vector<EnclosingStatement> enclosing;
};

ExpressionRecovery recoverBlock(Block& block, RecoveryScope& scope, bool allowConditionalExpressions);

ExpressionRecovery recoverNested(Block& block, std::size_t index, RecoveryScope& scope, bool allowConditionalExpressions)
{
    ExpressionRecovery stats;
    scope.enclosing.push_back(EnclosingStatement{&block, index});
    forEachNestedBlockMut(block[index], [&](Block& nested) { stats += recoverBlock(nested, scope, allowConditionalExpressions); });
    scope.enclosing.pop_back();
    return stats;
}

bool tryRecoverConditional(Statement& statement)
{
    If* value = statement.as<If>();
    if (!value)
        return false;
    auto thenAssign = singleLocalAssignment(*value->thenBlock);
    if (!thenAssign)
        return false;
    auto elseAssign = singleLocalAssignment(*value->elseBlock);
    if (!elseAssign)
        return false;
    const RcLocal& target = thenAssign->first;
    if (target != elseAssign->first || containsLocal(valuesRead(value->condition), target) ||
        containsLocal(valuesRead(thenAssign->second), target) || containsLocal(valuesRead(elseAssign->second), target))
        return false;
    RValue condition = std::move(value->condition);
    const RcLocal targetCopy = target;
    statement = Assign({LValue(targetCopy)}, {RValue(Conditional(std::move(condition), std::move(thenAssign->second), std::move(elseAssign->second)))});
    return true;
}

std::optional<BinaryOperation> shortCircuitOperator(const RValue& condition, const RcLocal& target)
{
    if (const RcLocal* local = condition.as<RcLocal>(); local && *local == target)
        return BinaryOperation::And;
    if (const Unary* unary = condition.as<Unary>(); unary && unary->operation == UnaryOperation::Not)
        if (const RcLocal* local = unary->value->as<RcLocal>(); local && *local == target)
            return BinaryOperation::Or;
    return std::nullopt;
}

std::optional<std::pair<RcLocal, RValue>> inlineCandidate(const Statement& statement)
{
    const Assign* assign = statement.as<Assign>();
    if (!assign || assign->prefix || assign->parallel || assign->left.size() != 1 || assign->right.size() != 1)
        return std::nullopt;
    const RcLocal* target = assign->left[0].as<RcLocal>();
    if (!target)
        return std::nullopt;
    const RValue& value = assign->right[0];
    if (value.is<RcLocal>() || value.is<Call>() || value.is<MethodCall>() || value.is<Closure>() || value.is<Table>() ||
        value.is<VarArg>())
        return std::nullopt;
    if (const Select* select = value.as<Select>(); select && std::holds_alternative<VarArg>(*select))
        return std::nullopt;
    if (containsLocal(valuesRead(value), *target))
        return std::nullopt;
    return std::make_pair(*target, value);
}

// The flat rest of the block is all this scans; onlyReachableRead covers the
// code that runs after the block (see AstSlots.cpp).
std::optional<std::size_t> singleReadStatement(const Block& block, std::size_t start, const RcLocal& target, const RecoveryScope& scope)
{
    std::optional<std::size_t> readAt;
    for (std::size_t index = start; index < block.size(); ++index)
    {
        const Statement& statement = block[index];
        if (isStructured(statement) || containsLocal(valuesWritten(statement), target))
            return std::nullopt;
        for (const RcLocal* read : valuesRead(statement))
        {
            if (*read != target)
                continue;
            if (readAt)
                return std::nullopt;
            readAt = index;
        }
    }
    if (readAt && !onlyReachableRead(block, start - 1, target, scope.enclosing, scope.facts))
        return std::nullopt;
    return readAt;
}

bool hasObservableEffect(const RValue& value)
{
    if (!hasSideEffects(value))
        return false;
    const Global* global = value.as<Global>();
    return !(global && global->origin == GlobalOrigin::CompilerImport);
}

std::optional<bool> replaceInMethodCall(MethodCall& methodCall, const RcLocal& target, const RValue& replacement, bool& crossedEffect);

std::optional<bool> replaceLocalBeforeEffect(RValue& value, const RcLocal& target, const RValue& replacement, bool& crossedEffect)
{
    if (const RcLocal* local = value.as<RcLocal>(); local && *local == target)
    {
        if (crossedEffect)
            return false;
        value = replacement;
        return true;
    }
    const bool replacementEffect = hasSideEffects(replacement);
    if (Binary* binary = value.as<Binary>(); binary && (binary->operation == BinaryOperation::And || binary->operation == BinaryOperation::Or))
    {
        if (auto replaced = replaceLocalBeforeEffect(*binary->left, target, replacement, crossedEffect))
            return replaced;
        if (containsLocal(valuesRead(*binary->right), target))
            return false;
        if (hasSideEffects(value) || (replacementEffect && !valuesRead(value).empty()))
            crossedEffect = true;
        return std::nullopt;
    }
    if (Conditional* conditional = value.as<Conditional>())
    {
        if (auto replaced = replaceLocalBeforeEffect(*conditional->condition, target, replacement, crossedEffect))
            return replaced;
        if (containsLocal(valuesRead(*conditional->thenValue), target) || containsLocal(valuesRead(*conditional->elseValue), target))
            return false;
        if (hasSideEffects(value) || (replacementEffect && !valuesRead(value).empty()))
            crossedEffect = true;
        return std::nullopt;
    }
    if (MethodCall* methodCall = value.as<MethodCall>())
        return replaceInMethodCall(*methodCall, target, replacement, crossedEffect);
    if (Select* select = value.as<Select>())
        if (MethodCall* selected = std::get_if<MethodCall>(select))
            return replaceInMethodCall(*selected, target, replacement, crossedEffect);
    for (RValue* child : rvaluesMut(value))
        if (auto replaced = replaceLocalBeforeEffect(*child, target, replacement, crossedEffect))
            return replaced;
    if (hasObservableEffect(value) || (replacementEffect && !valuesRead(value).empty()))
        crossedEffect = true;
    return std::nullopt;
}

std::optional<bool> replaceInMethodCall(MethodCall& methodCall, const RcLocal& target, const RValue& replacement, bool& crossedEffect)
{
    if (auto replaced = replaceLocalBeforeEffect(*methodCall.value, target, replacement, crossedEffect))
        return replaced;
    crossedEffect = true;
    for (RValue& argument : methodCall.arguments)
        if (auto replaced = replaceLocalBeforeEffect(argument, target, replacement, crossedEffect))
            return replaced;
    return std::nullopt;
}

bool replaceInConsumer(Statement& statement, const RcLocal& target, const RValue& replacement)
{
    if (!statement.is<Assign>() && !statement.is<Call>() && !statement.is<MethodCall>() && !statement.is<Return>())
        return false;
    bool crossedEffect = false;
    if (Assign* assign = statement.as<Assign>())
    {
        const bool replacementEffect = hasSideEffects(replacement);
        for (const LValue& lvalue : assign->left)
            if (hasSideEffects(lvalue) || (replacementEffect && !valuesRead(lvalue).empty()))
                crossedEffect = true;
        for (RValue& value : assign->right)
            if (auto replaced = replaceLocalBeforeEffect(value, target, replacement, crossedEffect))
                return *replaced;
        return false;
    }
    if (MethodCall* methodCall = statement.as<MethodCall>())
        return replaceInMethodCall(*methodCall, target, replacement, crossedEffect).value_or(false);
    for (RValue* value : rvaluesMut(statement))
        if (auto replaced = replaceLocalBeforeEffect(*value, target, replacement, crossedEffect))
            return *replaced;
    return false;
}

std::size_t inlineBlockOnce(Block& block, const RecoveryScope& scope)
{
    std::size_t removed = 0;
    std::size_t index = 0;
    while (index < block.size())
    {
        auto candidate = inlineCandidate(block[index]);
        if (!candidate || scope.protectedLocals.count(candidate->first))
        {
            ++index;
            continue;
        }
        const auto readAt = singleReadStatement(block, index + 1, candidate->first, scope);
        if (!readAt)
        {
            ++index;
            continue;
        }
        const LocalRefs sourceReads = valuesRead(candidate->second);
        const bool valueEffect = hasSideEffects(candidate->second);
        bool blocked = false;
        for (std::size_t i = index + 1; i < *readAt && !blocked; ++i)
            blocked = hasSideEffects(block[i]) || (valueEffect && !values(block[i]).empty());
        for (std::size_t i = index + 1; i <= *readAt && !blocked; ++i)
            for (const RcLocal* written : valuesWritten(block[i]))
                if (containsLocal(sourceReads, *written))
                    blocked = true;
        if (blocked || !replaceInConsumer(block[*readAt], candidate->first, candidate->second))
        {
            ++index;
            continue;
        }
        block.erase(block.begin() + static_cast<std::ptrdiff_t>(index));
        ++removed;
    }
    return removed;
}

// A call's callee and a method call's object run before every argument; the
// arguments share their position with the temporaries being folded.
struct ConsumerOperands
{
    const RValue* prefix = nullptr;
    const std::vector<RValue>* arguments = nullptr;
};

std::optional<ConsumerOperands> consumerOperands(const Statement& statement)
{
    if (const Call* call = statement.as<Call>())
        return ConsumerOperands{call->value.get(), &call->arguments};
    if (const MethodCall* methodCall = statement.as<MethodCall>())
        return ConsumerOperands{methodCall->value.get(), &methodCall->arguments};
    if (const Return* ret = statement.as<Return>())
        return ConsumerOperands{nullptr, &ret->values};
    return std::nullopt;
}

struct GroupOrder
{
    const std::vector<RcLocal>& targets;
    std::size_t matched = 0;
    bool ordered = true;

    bool mentionsTarget(const RValue& value) const
    {
        for (const RcLocal* local : valuesRead(value))
            if (std::find(targets.begin(), targets.end(), *local) != targets.end())
                return true;
        return false;
    }

    void walk(const RValue& value, bool prefix)
    {
        if (!ordered)
            return;
        if (const RcLocal* local = value.as<RcLocal>())
        {
            const auto it = std::find(targets.begin(), targets.end(), *local);
            if (it != targets.end())
            {
                ordered = static_cast<std::size_t>(it - targets.begin()) == matched;
                ++matched;
                return;
            }
        }
        if (!mentionsTarget(value))
        {
            // operands after the last temporary keep their order
            if (!prefix && matched < targets.size() && hasSideEffects(value))
                ordered = false;
            return;
        }
        // a temporary evaluated unconditionally must not move into a branch
        // that may be skipped, or a body this pass cannot see
        if (const Binary* binary = value.as<Binary>();
            binary && (binary->operation == BinaryOperation::And || binary->operation == BinaryOperation::Or))
        {
            ordered = false;
            return;
        }
        if (value.is<Conditional>() || value.is<Closure>())
        {
            ordered = false;
            return;
        }
        for (const RValue* child : rvalues(value))
        {
            walk(*child, prefix);
            if (!ordered)
                return;
        }
    }
};

bool replaceSingleRead(RValue& value, const RcLocal& target, const RValue& replacement)
{
    if (const RcLocal* local = value.as<RcLocal>(); local && *local == target)
    {
        value = replacement;
        return true;
    }
    for (RValue* child : rvaluesMut(value))
        if (replaceSingleRead(*child, target, replacement))
            return true;
    return false;
}

// Folds the whole run of temporary definitions that ends at `consumer` into
// it; folding part of a run would invent an evaluation order.
std::optional<std::size_t> foldGroupAt(Block& block, std::size_t consumer, const RecoveryScope& scope)
{
    if (!consumerOperands(block[consumer]))
        return std::nullopt;
    std::size_t start = consumer;
    std::vector<std::pair<RcLocal, RValue>> definitions;
    while (start > 0)
    {
        auto candidate = inlineCandidate(block[start - 1]);
        if (!candidate || scope.protectedLocals.count(candidate->first))
            break;
        --start;
        definitions.push_back(std::move(*candidate));
    }
    std::reverse(definitions.begin(), definitions.end());
    if (definitions.size() < 2)
        return std::nullopt;

    std::size_t first = definitions.size();
    while (first > 0 && singleReadStatement(block, start + first, definitions[first - 1].first, scope) == consumer)
        --first;
    const std::size_t foldedCount = definitions.size() - first;
    if (foldedCount < 2)
        return std::nullopt;

    const LocalRefs consumerReads = valuesRead(block[consumer]);
    for (std::size_t i = 0; i < first; ++i)
        if (containsLocal(consumerReads, definitions[i].first))
            return std::nullopt;

    std::vector<RcLocal> targets;
    for (std::size_t i = first; i < definitions.size(); ++i)
        targets.push_back(definitions[i].first);
    GroupOrder order{targets};
    const auto operands = *consumerOperands(block[consumer]);
    if (operands.prefix)
        order.walk(*operands.prefix, true);
    for (const RValue& argument : *operands.arguments)
        order.walk(argument, false);
    if (!order.ordered || order.matched != targets.size())
        return std::nullopt;

    for (std::size_t i = first; i < definitions.size(); ++i)
    {
        for (RValue* operand : rvaluesMut(block[consumer]))
            if (replaceSingleRead(*operand, definitions[i].first, definitions[i].second))
                break;
    }
    const auto begin = block.begin() + static_cast<std::ptrdiff_t>(start + first);
    block.erase(begin, begin + static_cast<std::ptrdiff_t>(foldedCount));
    return foldedCount;
}

std::size_t foldGroupsOnce(Block& block, const RecoveryScope& scope)
{
    // `do` blocks hide reads from the single-read scan
    for (const Statement& statement : block)
        if (statement.is<Do>())
            return 0;
    std::size_t removed = 0;
    std::size_t consumer = 1;
    while (consumer < block.size())
    {
        if (const auto folded = foldGroupAt(block, consumer, scope))
        {
            removed += *folded;
            consumer = consumer - *folded + 1;
        }
        else
            ++consumer;
    }
    return removed;
}

bool tryExtendShortCircuit(Statement& first, const Statement& second, const LocalSet& protectedLocals)
{
    Assign* assign = first.as<Assign>();
    if (!assign || assign->prefix || assign->parallel || assign->left.size() != 1 || assign->right.size() != 1)
        return false;
    const RcLocal* target = assign->left[0].as<RcLocal>();
    if (!target || protectedLocals.count(*target) || containsLocal(valuesRead(assign->right[0]), *target))
        return false;
    const If* branch = second.as<If>();
    if (!branch)
        return false;
    const auto operation = shortCircuitOperator(branch->condition, *target);
    if (!operation || !branch->elseBlock->empty())
        return false;
    auto branchAssign = singleLocalAssignment(*branch->thenBlock);
    if (!branchAssign || branchAssign->first != *target || containsLocal(valuesRead(branchAssign->second), *target))
        return false;
    RValue prefix = std::move(assign->right.back());
    assign->right.pop_back();
    assign->right.push_back(Binary(std::move(prefix), std::move(branchAssign->second), *operation));
    return true;
}

ExpressionRecovery recoverBlock(Block& block, RecoveryScope& scope, bool allowConditionalExpressions)
{
    ExpressionRecovery stats;
    for (std::size_t statement = 0; statement < block.size(); ++statement)
    {
        stats += recoverNested(block, statement, scope, allowConditionalExpressions);
        if (allowConditionalExpressions && tryRecoverConditional(block[statement]))
            ++stats.conditionals;
    }
    std::size_t index = 0;
    while (index + 1 < block.size())
    {
        if (tryExtendShortCircuit(block[index], block[index + 1], scope.protectedLocals))
        {
            block.erase(block.begin() + static_cast<std::ptrdiff_t>(index + 1));
            ++stats.shortCircuits;
        }
        else
            ++index;
    }
    while (true)
    {
        const std::size_t inlined = inlineBlockOnce(block, scope) + foldGroupsOnce(block, scope);
        stats.inlinedTemporaries += inlined;
        if (inlined == 0)
            break;
    }
    return stats;
}

} // namespace

ExpressionRecovery recoverExpressionsWithProtected(Block& block, const std::vector<RcLocal>& protectedLocals)
{
    LocalSet protectedSet(protectedLocals.begin(), protectedLocals.end());
    collectReferenceCaptures(block, protectedSet);
    const LocalReadFacts facts = collectLocalReads(block);
    RecoveryScope scope{protectedSet, facts, {}};
    return recoverBlock(block, scope, true);
}

} // namespace medal
