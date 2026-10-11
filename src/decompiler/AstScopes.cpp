// Ports of Medal's scope_narrowing.rs (over-budget blocks get `do ... end`
// scopes so their locals release registers early; Luau allows 200 per
// function) and local_grouping.rs (adjacent single declarations joined into
// one `local a, b = x, y`).
#include "AstPasses.hpp"

#include <algorithm>
#include <map>

namespace medal
{

namespace
{

constexpr std::size_t kFunctionBudget = 100;
constexpr std::size_t kMinScopeDeclarations = 2;
constexpr std::size_t kMinimumBudget = 8;
constexpr std::size_t kMaxAddedDepth = 16;

std::size_t saturatingSub(std::size_t a, std::size_t b)
{
    return a > b ? a - b : 0;
}

std::vector<RcLocal> declaredLocals(const Statement& statement)
{
    std::vector<RcLocal> out;
    if (const Assign* assign = statement.as<Assign>(); assign && assign->prefix)
    {
        for (const LValue& target : assign->left)
            if (const RcLocal* local = target.as<RcLocal>())
                out.push_back(*local);
    }
    else if (const Class* cls = statement.as<Class>())
        out.push_back(cls->target);
    return out;
}

void referencedInBlock(const Block& block, LocalSet& out);

void referencedInRvalue(const RValue& rvalue, LocalSet& out)
{
    for (const RcLocal* local : values(rvalue))
        out.insert(*local);
    if (const Closure* closure = rvalue.as<Closure>(); closure && closure->function)
        referencedInBlock(closure->function->body, out);
    for (const RValue* child : rvalues(rvalue))
        referencedInRvalue(*child, out);
}

// every local a statement mentions, nested blocks and closure bodies included
void referencedLocals(const Statement& statement, LocalSet& out)
{
    for (const RcLocal* local : values(statement))
        out.insert(*local);
    for (const RValue* rvalue : rvalues(statement))
        referencedInRvalue(*rvalue, out);
    forEachNestedBlock(statement, [&](const Block& nested) { referencedInBlock(nested, out); });
    if (const Do* scope = statement.as<Do>())
        referencedInBlock(*scope->block, out);
}

void referencedInBlock(const Block& block, LocalSet& out)
{
    for (const Statement& statement : block)
        referencedLocals(statement, out);
}

bool isTerminator(const Statement& statement)
{
    return statement.is<Return>() || statement.is<Break>() || statement.is<Continue>() || statement.is<Goto>();
}

bool resistsGrouping(const Block& block)
{
    const std::size_t last = block.empty() ? 0 : block.size() - 1;
    for (std::size_t index = 0; index < block.size(); ++index)
    {
        const Statement& statement = block[index];
        if (statement.is<Label>() || statement.is<Close>() || statement.is<NumForInit>() || statement.is<NumForNext>() ||
            statement.is<GenericForInit>() || statement.is<GenericForNext>() || (isTerminator(statement) && index != last))
            return true;
    }
    return false;
}

std::map<RcLocal, std::size_t> lastReferences(const Block& block)
{
    std::map<RcLocal, std::size_t> last;
    for (std::size_t index = 0; index < block.size(); ++index)
    {
        LocalSet referenced;
        referencedLocals(block[index], referenced);
        for (const RcLocal& local : referenced)
            last[local] = index;
    }
    return last;
}

using Run = std::pair<std::size_t, std::size_t>;

// runs that each hold the whole live range of every local they declare
std::vector<Run> partition(const std::vector<std::vector<RcLocal>>& declared, const std::map<RcLocal, std::size_t>& lastReference, const LocalSet& kept)
{
    std::vector<Run> runs;
    std::size_t start = 0;
    std::size_t openUntil = 0;
    for (std::size_t index = 0; index < declared.size(); ++index)
    {
        std::size_t reach = index;
        for (const RcLocal& local : declared[index])
        {
            if (kept.count(local))
                continue;
            if (const auto it = lastReference.find(local); it != lastReference.end())
                reach = std::max(reach, it->second);
        }
        openUntil = std::max(openUntil, reach);
        if (index >= openUntil)
        {
            runs.emplace_back(start, index);
            start = index + 1;
            openUntil = start;
        }
    }
    if (start < declared.size())
        runs.emplace_back(start, declared.size() - 1);
    return runs;
}

// `local x = f()` inside a run becomes `local x` before the scope and
// `x = f()` within it
std::optional<Statement> splitKeptDeclarations(Block& body, const LocalSet& kept)
{
    std::vector<RcLocal> hoisted;
    LocalSet seen;
    std::vector<std::size_t> emptied;
    for (std::size_t index = 0; index < body.size(); ++index)
    {
        Assign* assign = body[index].as<Assign>();
        if (!assign || !assign->prefix)
            continue;
        std::vector<RcLocal> declared;
        for (const LValue& target : assign->left)
            if (const RcLocal* local = target.as<RcLocal>())
                declared.push_back(*local);
        if (std::none_of(declared.begin(), declared.end(), [&](const RcLocal& local) { return kept.count(local) != 0; }))
            continue;
        for (const RcLocal& local : declared)
            if (seen.insert(local).second)
                hoisted.push_back(local);
        if (assign->right.empty())
            emptied.push_back(index);
        else
            assign->prefix = false;
    }
    for (auto it = emptied.rbegin(); it != emptied.rend(); ++it)
        body.erase(body.begin() + static_cast<std::ptrdiff_t>(*it));
    if (hoisted.empty())
        return std::nullopt;
    Assign declaration;
    for (const RcLocal& local : hoisted)
        declaration.left.push_back(LValue(local));
    declaration.prefix = true;
    return Statement(std::move(declaration));
}

std::size_t declarationsIn(const std::vector<std::size_t>& prefixCounts, Run run)
{
    return prefixCounts[run.second + 1] - prefixCounts[run.first];
}

std::vector<Run> mergeRuns(const std::vector<std::size_t>& prefixCounts, const std::vector<Run>& runs)
{
    std::vector<Run> merged;
    for (const Run& run : runs)
    {
        if (!merged.empty() && merged.back().second + 1 == run.first && declarationsIn(prefixCounts, merged.back()) < kMinScopeDeclarations)
            merged.back().second = run.second;
        else
            merged.push_back(run);
    }
    return merged;
}

std::size_t groupDeclarations(Block& block, std::size_t budget, const LocalSet& pinned)
{
    std::size_t total = 0;
    for (const Statement& statement : block)
        total += declaredLocals(statement).size();
    if (total <= budget || resistsGrouping(block))
        return total;

    std::vector<std::vector<RcLocal>> declared;
    for (const Statement& statement : block)
        declared.push_back(declaredLocals(statement));
    std::vector<std::size_t> prefixCounts{0};
    for (const auto& locals : declared)
        prefixCounts.push_back(prefixCounts.back() + locals.size());
    const auto lastReference = lastReferences(block);
    const auto worthWrapping = [&](const Run& run) {
        return declarationsIn(prefixCounts, run) >= kMinScopeDeclarations && (run.first > 0 || run.second + 1 < declared.size());
    };

    LocalSet unsplittable;
    for (const Statement& statement : block)
        if (const Class* cls = statement.as<Class>())
            unsplittable.insert(cls->target);
    for (const RcLocal& local : pinned)
        if (unsplittable.count(local))
            return total;

    struct Candidate
    {
        std::size_t reach;
        std::size_t order;
        RcLocal local;
    };
    std::vector<Candidate> candidates;
    std::size_t order = 0;
    for (std::size_t index = 0; index < declared.size(); ++index)
        for (const RcLocal& local : declared[index])
        {
            if (pinned.count(local) || unsplittable.count(local))
                continue;
            const auto it = lastReference.find(local);
            const std::size_t last = it == lastReference.end() ? index : it->second;
            candidates.push_back(Candidate{saturatingSub(last, index), order++, local});
        }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.reach != b.reach)
            return a.reach > b.reach;
        return a.order > b.order;
    });

    LocalSet kept = pinned;
    std::size_t nextCandidate = 0;
    std::size_t batch = 1;
    std::vector<Run> runs;
    while (true)
    {
        runs = mergeRuns(prefixCounts, partition(declared, lastReference, kept));
        std::optional<std::size_t> largest;
        for (const Run& run : runs)
            if (worthWrapping(run))
                largest = std::max(largest.value_or(0), declarationsIn(prefixCounts, run));
        if (largest && (*largest <= budget || kept.size() >= budget))
            break;
        const std::size_t available = saturatingSub(budget, kept.size());
        const std::size_t take = std::min({batch, available, saturatingSub(candidates.size(), nextCandidate)});
        if (take == 0)
            break;
        for (std::size_t i = nextCandidate; i < nextCandidate + take; ++i)
            kept.insert(candidates[i].local);
        nextCandidate += take;
        batch *= 2;
    }

    std::size_t relieved = 0;
    for (const Run& run : runs)
    {
        if (!worthWrapping(run))
            continue;
        for (std::size_t i = run.first; i <= run.second; ++i)
            if (std::none_of(declared[i].begin(), declared[i].end(), [&](const RcLocal& local) { return kept.count(local) != 0; }))
                relieved += declared[i].size();
    }
    for (auto it = runs.rbegin(); it != runs.rend(); ++it)
    {
        if (!worthWrapping(*it))
            continue;
        const auto begin = block.begin() + static_cast<std::ptrdiff_t>(it->first);
        const auto end = block.begin() + static_cast<std::ptrdiff_t>(it->second + 1);
        Block body(std::make_move_iterator(begin), std::make_move_iterator(end));
        block.erase(begin, end);
        auto hoisted = splitKeptDeclarations(body, kept);
        Do scope;
        scope.block = makeBlock(std::move(body));
        block.insert(block.begin() + static_cast<std::ptrdiff_t>(it->first), Statement(std::move(scope)));
        if (hoisted)
            block.insert(block.begin() + static_cast<std::ptrdiff_t>(it->first), std::move(*hoisted));
    }
    return total - relieved;
}

void narrow(Block& block, std::size_t budget, std::size_t depth, const LocalSet& pinned);

void narrowNested(Statement& statement, std::size_t budget, std::size_t depth)
{
    const LocalSet none;
    if (If* conditional = statement.as<If>())
    {
        narrow(*conditional->thenBlock, budget, depth, none);
        narrow(*conditional->elseBlock, budget, depth, none);
    }
    else if (Do* scope = statement.as<Do>())
        narrow(*scope->block, budget, depth + 1, none); // every `do` here is one this pass added
    else if (While* loop = statement.as<While>())
        narrow(*loop->block, budget, depth, none);
    else if (Repeat* repeat = statement.as<Repeat>())
    {
        // the `until` condition reads locals of the body's scope
        LocalSet condition;
        for (const RcLocal* local : valuesRead(repeat->condition))
            condition.insert(*local);
        narrow(*repeat->block, budget, depth, condition);
    }
    else if (NumericFor* numericFor = statement.as<NumericFor>())
        narrow(*numericFor->block, saturatingSub(budget, 1), depth, none);
    else if (GenericFor* genericFor = statement.as<GenericFor>())
        narrow(*genericFor->block, saturatingSub(budget, genericFor->resLocals.size()), depth, none);
    traverseRvalues(statement, [](RValue& rvalue) {
        if (Closure* closure = rvalue.as<Closure>(); closure && closure->function)
        {
            // a closure compiles into its own function, with its own registers
            Function& function = *closure->function;
            narrow(function.body, saturatingSub(kFunctionBudget, function.parameters.size() + function.implicitParameters.size()), 0, LocalSet());
        }
    });
}

void narrow(Block& block, std::size_t budget, std::size_t depth, const LocalSet& pinned)
{
    std::size_t held = 0;
    if (depth < kMaxAddedDepth)
        held = groupDeclarations(block, budget, pinned);
    else
        for (const Statement& statement : block)
            held += declaredLocals(statement).size();
    const std::size_t remaining = std::max(saturatingSub(budget, held), kMinimumBudget);
    for (Statement& statement : block)
        narrowNested(statement, remaining, depth);
}

// ------------------------------------------------------------------ local_grouping.rs

constexpr std::size_t kMaxGroup = 3;

std::optional<std::pair<const RcLocal*, const RValue*>> simpleDeclaration(const Statement& statement)
{
    const Assign* assign = statement.as<Assign>();
    if (!assign || !assign->prefix || assign->parallel || assign->left.size() != 1 || assign->right.size() != 1)
        return std::nullopt;
    const RcLocal* target = assign->left[0].as<RcLocal>();
    if (!target || assign->right[0].is<Select>())
        return std::nullopt;
    return std::make_pair(target, &assign->right[0]);
}

void reads(const RValue& rvalue, LocalSet& out)
{
    for (const RcLocal* local : valuesRead(rvalue))
        out.insert(*local);
    if (const Closure* closure = rvalue.as<Closure>(); closure && closure->function)
        for (const Statement& statement : closure->function->body)
        {
            for (const RcLocal* local : values(statement))
                out.insert(*local);
            for (const RValue* child : rvalues(statement))
                reads(*child, out);
        }
    for (const RValue* child : rvalues(rvalue))
        reads(*child, out);
}

bool runsProgramCode(const RValue& rvalue)
{
    if (rvalue.is<Call>() || rvalue.is<MethodCall>() || rvalue.is<Select>())
        return true;
    for (const RValue* child : rvalues(rvalue))
        if (runsProgramCode(*child))
            return true;
    return false;
}

std::size_t groupEnd(const Block& block, std::size_t start)
{
    if (start >= block.size())
        return start;
    const auto first = simpleDeclaration(block[start]);
    if (!first)
        return start;
    LocalSet firstReads;
    reads(*first->second, firstReads);
    if (firstReads.count(*first->first))
        return start;
    std::vector<RcLocal> declared{*first->first};
    std::set<std::string> names{first->first->display()};
    std::size_t effectful = runsProgramCode(*first->second) ? 1 : 0;
    std::size_t end = start + 1;
    while (end < block.size() && declared.size() < kMaxGroup)
    {
        const auto next = simpleDeclaration(block[end]);
        if (!next)
            break;
        const RcLocal& target = *next->first;
        if (std::find(declared.begin(), declared.end(), target) != declared.end() || !names.insert(target.display()).second)
            break;
        effectful += runsProgramCode(*next->second) ? 1 : 0;
        if (effectful > 1)
            break;
        LocalSet read;
        reads(*next->second, read);
        if (read.count(target) || std::any_of(declared.begin(), declared.end(), [&](const RcLocal& local) { return read.count(local) != 0; }))
            break;
        declared.push_back(target);
        ++end;
    }
    return end;
}

void combineBlockDeclarations(Block& block)
{
    Block combined;
    std::size_t index = 0;
    while (index < block.size())
    {
        const std::size_t end = std::max(groupEnd(block, index), index + 1);
        if (end == index + 1)
            combined.push_back(std::move(block[index]));
        else
        {
            Assign joined;
            for (std::size_t i = index; i < end; ++i)
            {
                Assign& assign = *block[i].as<Assign>();
                for (LValue& left : assign.left)
                    joined.left.push_back(std::move(left));
                for (RValue& right : assign.right)
                    joined.right.push_back(std::move(right));
            }
            joined.prefix = true;
            combined.push_back(std::move(joined));
        }
        index = end;
    }
    block = std::move(combined);
}

} // namespace

void narrowLocalScopes(Block& block)
{
    narrow(block, kFunctionBudget, 0, LocalSet());
}

void combineLocalDeclarations(Block& block)
{
    combineBlockDeclarations(block);
    for (Statement& statement : block)
    {
        forEachNestedBlockMut(statement, [](Block& nested) { combineLocalDeclarations(nested); });
        if (Do* scope = statement.as<Do>())
            combineLocalDeclarations(*scope->block);
        traverseRvalues(statement, [](RValue& rvalue) {
            if (Closure* closure = rvalue.as<Closure>(); closure && closure->function)
                combineLocalDeclarations(closure->function->body);
        });
    }
}

} // namespace medal
