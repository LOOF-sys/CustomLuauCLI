// Ports of Medal's set_list_lowering.rs, function_recovery.rs and
// name_flow.rs.
#include "AstPasses.hpp"

#include <algorithm>
#include <map>

namespace medal
{

// ------------------------------------------------------------------ set_list_lowering.rs

// Drops constructor slots no later store filled: a field set to nil is
// indistinguishable from an absent one.
void dropUnfilledTableSlots(Block& block)
{
    for (Statement& statement : block)
    {
        traverseRvalues(statement, [](RValue& rvalue) {
            if (Table* table = rvalue.as<Table>())
                table->fields.erase(std::remove_if(table->fields.begin(), table->fields.end(),
                                        [](const TableField& field) {
                                            const Literal* literal = field.value.as<Literal>();
                                            return field.key && literal && literal->isNil();
                                        }),
                    table->fields.end());
        });
        forEachNestedBlockMut(statement, [](Block& nested) { dropUnfilledTableSlots(nested); });
        if (Do* scope = statement.as<Do>())
            dropUnfilledTableSlots(*scope->block);
        traverseRvalues(statement, [](RValue& rvalue) {
            if (Closure* closure = rvalue.as<Closure>(); closure && closure->function)
                dropUnfilledTableSlots(closure->function->body);
        });
    }
}

namespace
{

// Captures an open result list once, including nil holes, then copies the
// exact runtime arity into the destination table.
std::vector<Statement> lowerOpenSetList(const RcLocal& objectLocal, std::size_t firstIndex, std::vector<RValue> values, RValue tail)
{
    values.push_back(std::move(tail));
    const RcLocal packed = RcLocal::fresh();
    const RcLocal counter = RcLocal::fresh();
    Call count(Global("select"), {RValue(Literal::fromString("#")), RValue(VarArg{})});
    Table table;
    table.fields.push_back(TableField{RValue(Literal::fromString("n")), RValue(std::move(count))});
    table.fields.push_back(TableField{std::nullopt, RValue(VarArg{})});
    auto packFunction = std::make_shared<Function>();
    packFunction->isVariadic = true;
    Return packReturn;
    packReturn.values.push_back(std::move(table));
    packFunction->body.push_back(std::move(packReturn));
    Closure pack;
    pack.function = packFunction;
    Assign capture({LValue(packed)}, {RValue(Call(RValue(std::move(pack)), std::move(values)))});
    capture.prefix = true;

    const std::size_t offset = firstIndex == 0 ? 0 : firstIndex - 1;
    RValue targetIndex = offset == 0 ? RValue(counter)
                                     : RValue(Binary(counter, Literal::fromNumber(static_cast<double>(offset)), BinaryOperation::Add));
    Assign copy({LValue(Index(objectLocal, std::move(targetIndex)))}, {RValue(Index(packed, counter))});
    NumericFor copyAll;
    copyAll.initial = Literal::fromNumber(1.0);
    copyAll.limit = Index(packed, Literal::fromString("n"));
    copyAll.step = Literal::fromNumber(1.0);
    copyAll.counter = counter;
    Block body;
    body.push_back(std::move(copy));
    copyAll.block = makeBlock(std::move(body));
    std::vector<Statement> out;
    out.push_back(std::move(capture));
    out.push_back(std::move(copyAll));
    return out;
}

std::size_t lowerResidualSetListsCounted(Block& block);

void lowerNested(Statement& statement, std::size_t& lowered)
{
    forEachNestedBlockMut(statement, [&](Block& nested) { lowered += lowerResidualSetListsCounted(nested); });
    if (Do* scope = statement.as<Do>())
        lowered += lowerResidualSetListsCounted(*scope->block);
    traverseRvalues(statement, [&](RValue& rvalue) {
        if (Closure* closure = rvalue.as<Closure>(); closure && closure->function)
            lowered += lowerResidualSetListsCounted(closure->function->body);
    });
}

// A SetList table-constructor folding could not absorb has no Luau spelling;
// it is written out as the indexed assignments it stands for.
std::size_t lowerResidualSetListsCounted(Block& block)
{
    std::size_t lowered = 0;
    std::size_t index = 0;
    while (index < block.size())
    {
        lowerNested(block[index], lowered);
        SetList* setList = block[index].as<SetList>();
        if (!setList)
        {
            ++index;
            continue;
        }
        SetList taken = std::move(*setList);
        std::vector<Statement> replacement;
        if (taken.tail)
            replacement = lowerOpenSetList(taken.objectLocal, taken.index, std::move(taken.values), std::move(*taken.tail));
        else
        {
            for (std::size_t offset = 0; offset < taken.values.size(); ++offset)
            {
                Index target(taken.objectLocal, Literal::fromNumber(static_cast<double>(taken.index + offset)));
                replacement.push_back(Assign({LValue(std::move(target))}, {std::move(taken.values[offset])}));
            }
        }
        block.erase(block.begin() + static_cast<std::ptrdiff_t>(index));
        block.insert(block.begin() + static_cast<std::ptrdiff_t>(index), std::make_move_iterator(replacement.begin()),
            std::make_move_iterator(replacement.end()));
        ++lowered;
    }
    return lowered;
}

} // namespace

void lowerResidualSetLists(Block& block)
{
    lowerResidualSetListsCounted(block);
}

// ------------------------------------------------------------------ function_recovery.rs

namespace
{

bool isLocal(const RValue& value, const RcLocal& local)
{
    const RcLocal* candidate = value.as<RcLocal>();
    return candidate && *candidate == local;
}

std::size_t receiverScoreBlock(const Block& block, const RcLocal& receiver);

std::size_t receiverScoreRvalue(const RValue& value, const RcLocal& receiver)
{
    std::size_t score = 0;
    if (const MethodCall* methodCall = value.as<MethodCall>(); methodCall && isLocal(*methodCall->value, receiver))
        score = 2;
    else if (const Index* index = value.as<Index>(); index && isLocal(*index->left, receiver))
        score = 1;
    else if (const Closure* closure = value.as<Closure>(); closure && closure->function)
        score = receiverScoreBlock(closure->function->body, receiver);
    for (const RValue* child : rvalues(value))
        score += receiverScoreRvalue(*child, receiver);
    return score;
}

std::size_t receiverScoreLvalue(const LValue& value, const RcLocal& receiver)
{
    const Index* index = value.as<Index>();
    if (!index)
        return 0;
    return (isLocal(*index->left, receiver) ? 1 : 0) + receiverScoreRvalue(*index->left, receiver) +
           receiverScoreRvalue(*index->right, receiver);
}

std::size_t receiverScoreBlock(const Block& block, const RcLocal& receiver)
{
    std::size_t total = 0;
    for (const Statement& statement : block)
    {
        for (const RValue* value : rvalues(statement))
            total += receiverScoreRvalue(*value, receiver);
        if (const Assign* assign = statement.as<Assign>())
        {
            for (const LValue& value : assign->left)
                total += receiverScoreLvalue(value, receiver);
        }
        else if (const Return* ret = statement.as<Return>())
        {
            if (std::any_of(ret->values.begin(), ret->values.end(), [&](const RValue& v) { return isLocal(v, receiver); }))
                total += 1;
        }
        else if (const MethodCall* methodCall = statement.as<MethodCall>(); methodCall && isLocal(*methodCall->value, receiver))
            total += 2;
        forEachNestedBlock(statement, [&](const Block& nested) { total += receiverScoreBlock(nested, receiver); });
    }
    return total;
}

std::optional<RcLocal> isNilDeclaration(const Statement& statement)
{
    const Assign* assign = statement.as<Assign>();
    if (!assign || !assign->prefix || assign->left.size() != 1)
        return std::nullopt;
    const RcLocal* local = assign->left[0].as<RcLocal>();
    if (!local)
        return std::nullopt;
    if (assign->right.empty())
        return *local;
    if (assign->right.size() == 1)
        if (const Literal* literal = assign->right[0].as<Literal>(); literal && literal->isNil())
            return *local;
    return std::nullopt;
}

std::size_t collapseLocalFunctions(Block& block)
{
    std::size_t recovered = 0;
    std::size_t index = 0;
    while (index + 1 < block.size())
    {
        const auto local = isNilDeclaration(block[index]);
        if (!local)
        {
            ++index;
            continue;
        }
        const Assign* assign = block[index + 1].as<Assign>();
        bool closureAssignment = assign && !assign->prefix && !assign->parallel && assign->left.size() == 1 && assign->right.size() == 1 &&
                                 assign->left[0].is<RcLocal>() && *assign->left[0].as<RcLocal>() == *local;
        if (closureAssignment)
        {
            const Closure* closure = assign->right[0].as<Closure>();
            closureAssignment = closure && closure->function && closure->function->name.has_value();
        }
        if (!closureAssignment)
        {
            ++index;
            continue;
        }
        block.erase(block.begin() + static_cast<std::ptrdiff_t>(index));
        block[index].as<Assign>()->prefix = true;
        ++recovered;
    }
    return recovered;
}

std::size_t expandNamedReturnedFunctions(Block& block)
{
    std::size_t recovered = 0;
    std::size_t index = 0;
    while (index < block.size())
    {
        const Return* ret = block[index].as<Return>();
        const Closure* closure = ret && ret->values.size() == 1 ? ret->values[0].as<Closure>() : nullptr;
        if (!closure || !closure->function || !closure->function->name || !isValidIdentifier(*closure->function->name))
        {
            ++index;
            continue;
        }
        const Closure closureCopy = *closure;
        const RcLocal local = RcLocal::fresh(*closure->function->name);
        Assign declaration({LValue(local)}, {RValue(closureCopy)});
        declaration.prefix = true;
        block[index].as<Return>()->values[0] = RValue(local);
        block.insert(block.begin() + static_cast<std::ptrdiff_t>(index), Statement(std::move(declaration)));
        ++recovered;
        index += 2;
    }
    return recovered;
}

void collectMethodNamesBlock(const Block& block, std::set<std::string>& names);

void collectMethodNamesRvalue(const RValue& value, std::set<std::string>& names)
{
    if (const MethodCall* methodCall = value.as<MethodCall>())
        names.insert(methodCall->method);
    else if (const Select* select = value.as<Select>())
    {
        if (const MethodCall* selected = std::get_if<MethodCall>(select))
            names.insert(selected->method);
    }
    else if (const Closure* closure = value.as<Closure>(); closure && closure->function)
        collectMethodNamesBlock(closure->function->body, names);
    for (const RValue* child : rvalues(value))
        collectMethodNamesRvalue(*child, names);
}

void collectMethodNamesBlock(const Block& block, std::set<std::string>& names)
{
    for (const Statement& statement : block)
    {
        if (const MethodCall* methodCall = statement.as<MethodCall>())
            names.insert(methodCall->method);
        for (const RValue* value : rvalues(statement))
            collectMethodNamesRvalue(*value, names);
        forEachNestedBlock(statement, [&](const Block& nested) { collectMethodNamesBlock(nested, names); });
    }
}

bool markMethod(Assign& assign, const std::set<std::string>& calledMethods)
{
    if (assign.prefix || assign.parallel || assign.left.size() != 1 || assign.right.size() != 1)
        return false;
    const Index* target = assign.left[0].as<Index>();
    if (!target)
        return false;
    const Literal* method = target->right->as<Literal>();
    if (!method || !method->isString() || !isValidIdentifierIn(method->string, IdentifierContext::MethodName))
        return false;
    const Closure* closure = assign.right[0].as<Closure>();
    if (!closure || !closure->function)
        return false;
    Function& function = *closure->function;
    if (!function.name || *function.name != method->string)
        return false;
    if (function.parameters.empty())
        return false;
    const RcLocal receiver = function.parameters.front();
    const std::size_t score = receiverScoreBlock(function.body, receiver);
    const bool calledWithColon = calledMethods.count(method->string) != 0;
    if (score < 2 && !(score >= 1 && calledWithColon))
        return false;
    receiver.name() = "self";
    function.isMethod = true;
    return true;
}

void recoverFunctionBlock(Block& block, const std::set<std::string>& calledMethods)
{
    expandNamedReturnedFunctions(block);
    collapseLocalFunctions(block);
    for (Statement& statement : block)
    {
        if (Assign* assign = statement.as<Assign>())
            markMethod(*assign, calledMethods);
        traverseRvalues(statement, [&](RValue& value) {
            if (Closure* closure = value.as<Closure>(); closure && closure->function)
                recoverFunctionBlock(closure->function->body, calledMethods);
        });
        forEachNestedBlockMut(statement, [&](Block& nested) { recoverFunctionBlock(nested, calledMethods); });
    }
}

} // namespace

void recoverFunctionSyntax(Block& block)
{
    std::set<std::string> calledMethods;
    collectMethodNamesBlock(block, calledMethods);
    recoverFunctionBlock(block, calledMethods);
}

// ------------------------------------------------------------------ name_flow.rs

namespace
{

using Callees = std::unordered_map<RcLocal, std::vector<std::optional<std::string>>, RcLocalHash>;
// nullopt marks call sites that disagreed
using Proposals = std::map<RcLocal, std::optional<std::string>>;

std::vector<std::optional<std::string>> parameterNames(const Closure& closure)
{
    std::vector<std::optional<std::string>> names;
    if (!closure.function)
        return names;
    for (const RcLocal& parameter : closure.function->parameters)
    {
        const auto& name = parameter.name();
        names.push_back(name && isValidIdentifier(*name) ? name : std::nullopt);
    }
    return names;
}

void visitClosureBodies(const RValue& value, const std::function<void(const Block&)>& visit)
{
    if (const Closure* closure = value.as<Closure>(); closure && closure->function)
        visit(closure->function->body);
    for (const RValue* child : rvalues(value))
        visitClosureBodies(*child, visit);
}

// every block nested inside a statement, closure bodies included: a helper
// declared at the top is usually called from inside other functions
void forEachChildBlock(const Statement& statement, const std::function<void(const Block&)>& visit)
{
    forEachNestedBlock(statement, visit);
    for (const RValue* value : rvalues(statement))
        visitClosureBodies(*value, visit);
}

void collectCallees(const Block& block, Callees& callees)
{
    for (const Statement& statement : block)
    {
        if (const Assign* assign = statement.as<Assign>(); assign && assign->left.size() == 1 && assign->right.size() == 1)
        {
            const RcLocal* target = assign->left[0].as<RcLocal>();
            const Closure* closure = assign->right[0].as<Closure>();
            if (target && closure)
                callees[*target] = parameterNames(*closure);
        }
        forEachChildBlock(statement, [&](const Block& child) { collectCallees(child, callees); });
    }
}

void recordCall(const Call& call, const Callees& callees, Proposals& proposals)
{
    const RcLocal* callee = call.value->as<RcLocal>();
    if (!callee)
        return;
    const auto it = callees.find(*callee);
    if (it == callees.end())
        return;
    const std::size_t count = std::min(call.arguments.size(), it->second.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        const RcLocal* argument = call.arguments[i].as<RcLocal>();
        const auto& name = it->second[i];
        if (!argument || !name || argument->name())
            continue;
        const auto existing = proposals.find(*argument);
        if (existing == proposals.end())
            proposals.emplace(*argument, *name);
        else if (existing->second && *existing->second != *name)
            existing->second.reset();
    }
}

void recordRvalue(const RValue& value, const Callees& callees, Proposals& proposals)
{
    if (const Call* call = value.as<Call>())
        recordCall(*call, callees, proposals);
    else if (const Select* select = value.as<Select>())
        if (const Call* selected = std::get_if<Call>(select))
            recordCall(*selected, callees, proposals);
    for (const RValue* child : rvalues(value))
        recordRvalue(*child, callees, proposals);
}

void collectProposals(const Block& block, const Callees& callees, Proposals& proposals)
{
    for (const Statement& statement : block)
    {
        if (const Call* call = statement.as<Call>())
            recordCall(*call, callees, proposals);
        for (const RValue* value : rvalues(statement))
            recordRvalue(*value, callees, proposals);
        forEachChildBlock(statement, [&](const Block& child) { collectProposals(child, callees, proposals); });
    }
}

} // namespace

// Names unnamed locals after the parameters they are passed to; name_locals
// applies uniqueness and scoping afterwards.
void propagateParameterNames(Block& block)
{
    Callees callees;
    collectCallees(block, callees);
    if (callees.empty())
        return;
    Proposals proposals;
    collectProposals(block, callees, proposals);
    for (const auto& [local, proposal] : proposals)
        if (proposal && !local.name())
            local.name() = *proposal;
}

} // namespace medal
