// A port of Medal's restructure crate (lib.rs, jump.rs, conditional.rs,
// loop.rs). Where Medal iterates a hash set whose order changes the result,
// this iterates in node-index order instead, so a decompile is reproducible.
// Where Medal unwraps a value that can be absent on a malformed graph, the
// absence is either a DecompileFailure or, when the surrounding test only
// asks whether a relation holds, a "no".
#include "Restructure.hpp"

#include "AstPasses.hpp"

#include <algorithm>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <unordered_set>

namespace medal::restructure
{

using cfg::BlockEdge;
using cfg::BranchType;
using cfg::DecompileFailure;

namespace
{

// Whether control can leave the function from inside this block: a return in
// a nested if or loop (closure bodies are separate functions).
bool blockContainsReturn(const Block& block)
{
    for (const Statement& statement : block)
    {
        if (statement.is<Return>())
            return true;
        if (const If* conditional = statement.as<If>())
        {
            if (blockContainsReturn(*conditional->thenBlock) || blockContainsReturn(*conditional->elseBlock))
                return true;
        }
        else if (const Do* scope = statement.as<Do>())
        {
            if (blockContainsReturn(*scope->block))
                return true;
        }
        else if (const While* loop = statement.as<While>())
        {
            if (blockContainsReturn(*loop->block))
                return true;
        }
        else if (const Repeat* repeat = statement.as<Repeat>())
        {
            if (blockContainsReturn(*repeat->block))
                return true;
        }
        else if (const NumericFor* numericFor = statement.as<NumericFor>())
        {
            if (blockContainsReturn(*numericFor->block))
                return true;
        }
        else if (const GenericFor* genericFor = statement.as<GenericFor>())
        {
            if (blockContainsReturn(*genericFor->block))
                return true;
        }
    }
    return false;
}

} // namespace

Dominators postDominators(cfg::CfgGraph& graph)
{
    std::vector<NodeIndex> exits;
    for (NodeIndex node : graph.nodeIndices())
        if (graph.neighbors(node).empty())
            exits.push_back(node);
    const NodeIndex fakeExit = graph.addNode(Block());
    for (NodeIndex exit : exits)
        graph.addEdge(exit, fakeExit, BlockEdge());
    Dominators result = simpleFastDominators(graph, fakeExit, true);
    // Upgrade over Medal: once structuring folds a loop's only return into
    // an if inside the loop, nothing in the loop reaches an exit and every
    // post-dominator query answers "unknown", which stops continue and break
    // recovery cold. A block that can still return is where control leaves,
    // so it becomes an exit for the blocks nothing else post-dominates.
    std::vector<NodeIndex> virtualExits;
    for (NodeIndex node : cfg::upgradeDisabled("vexit") ? std::vector<NodeIndex>() : graph.nodeIndices())
        if (node != fakeExit && !result.reachable(node) && blockContainsReturn(*graph.nodeWeight(node)))
            virtualExits.push_back(node);
    if (!virtualExits.empty())
    {
        for (NodeIndex exit : virtualExits)
            graph.addEdge(exit, fakeExit, BlockEdge());
        result = simpleFastDominators(graph, fakeExit, true);
    }
    if (!graph.removeNode(fakeExit))
        throw DecompileFailure("restructure: the fake exit vanished");
    return result;
}

namespace
{

constexpr std::size_t kMaxCollapseNodePairs = 100'000'000;

[[noreturn]] void fail(const std::string& what)
{
    throw DecompileFailure("restructure: " + what);
}

bool chainContains(const std::optional<std::vector<NodeIndex>>& chain, NodeIndex node)
{
    return chain && std::find(chain->begin(), chain->end(), node) != chain->end();
}

bool contains(const std::vector<NodeIndex>& nodes, NodeIndex node)
{
    return std::find(nodes.begin(), nodes.end(), node) != nodes.end();
}

std::optional<NodeIndex> exactlyOne(const std::vector<NodeIndex>& nodes)
{
    if (nodes.size() != 1)
        return std::nullopt;
    return nodes[0];
}

RValue negateCondition(RValue condition)
{
    return reduceCondition(RValue(Unary(std::move(condition), UnaryOperation::Not)));
}

Block singleStatement(Statement statement)
{
    Block block;
    block.push_back(std::move(statement));
    return block;
}

bool isTrueLiteral(const RValue& value)
{
    const Literal* literal = value.as<Literal>();
    return literal && literal->isBoolean() && literal->boolean;
}

bool isSingleBreak(const Block& block)
{
    return block.size() == 1 && block[0].is<Break>();
}

Statement makeWhile(RValue condition, Block body)
{
    While result;
    result.condition = std::move(condition);
    result.block = makeBlock(std::move(body));
    return result;
}

Statement makeRepeat(RValue condition, Block body)
{
    Repeat result;
    result.condition = std::move(condition);
    result.block = makeBlock(std::move(body));
    return result;
}

// The body of a loop statement, if this statement is a loop.
const BlockPtr* loopBody(const Statement& statement)
{
    if (const auto* loop = statement.as<While>())
        return &loop->block;
    if (const auto* loop = statement.as<Repeat>())
        return &loop->block;
    if (const auto* loop = statement.as<NumericFor>())
        return &loop->block;
    if (const auto* loop = statement.as<GenericFor>())
        return &loop->block;
    return nullptr;
}

// Builds the for statement a NumForNext/GenericForNext closes, consuming the
// matching init statement at `initIndex` in `initBlock`.
Statement makeForStatement(Statement next, Block& initBlock, std::size_t initIndex, Block body)
{
    if (initIndex >= initBlock.size())
        fail("for init index out of range");
    if (auto* numNext = next.as<NumForNext>())
    {
        auto* init = initBlock[initIndex].as<NumForInit>();
        if (!init)
            fail("numeric for without a numeric for init");
        NumForInit forInit = std::move(*init);
        initBlock.erase(initBlock.begin() + static_cast<std::ptrdiff_t>(initIndex));
        const RcLocal* counter = numNext->counter.first.as<RcLocal>();
        if (!counter)
            fail("numeric for counter is not a local");
        NumericFor result;
        result.initial = std::move(forInit.counter.second);
        result.limit = std::move(forInit.limit.second);
        result.step = std::move(forInit.step.second);
        result.counter = *counter;
        result.block = makeBlock(std::move(body));
        return result;
    }
    if (auto* genericNext = next.as<GenericForNext>())
    {
        auto* init = initBlock[initIndex].as<GenericForInit>();
        if (!init)
            fail("generic for without a generic for init");
        GenericForInit forInit = std::move(*init);
        initBlock.erase(initBlock.begin() + static_cast<std::ptrdiff_t>(initIndex));
        GenericFor result;
        for (const LValue& value : genericNext->resLocals)
        {
            const RcLocal* local = value.as<RcLocal>();
            if (!local)
                fail("generic for result is not a local");
            result.resLocals.push_back(*local);
        }
        result.right = std::move(forInit.assign.right);
        result.block = makeBlock(std::move(body));
        return result;
    }
    fail("for loop header does not end in a for next");
}

class GraphStructurer
{
public:
    GraphStructurer(cfg::Function function, const cfg::RecoveryFacts& recovery, const std::vector<RcLocal>& externalLocals);
    Block structure();
    const std::vector<RcLocal>& dispatchCarried() const { return dispatchCarried_; }

private:
    cfg::Function function_;
    // parameters and upvalues: bound outside the body, never redeclared
    std::vector<RcLocal> externalLocals_;
    // locals the dispatcher fallback carries from one case to another
    std::vector<RcLocal> dispatchCarried_;
    std::unordered_set<NodeIndex, NodeIndexHash> loopHeaders_;
    std::unordered_set<NodeIndex, NodeIndexHash> recoveryRegionHeaders_;
    std::vector<Return> reachableTerminalReturns_;

    NodeIndex entryNode() const
    {
        if (!function_.entry())
            fail("function has no entry");
        return *function_.entry();
    }
    bool isEntry(NodeIndex node) const { return function_.entry() && *function_.entry() == node; }
    Block& blockOf(NodeIndex node)
    {
        Block* block = function_.block(node);
        if (!block)
            fail("block " + std::to_string(node.index()) + " does not exist");
        return *block;
    }
    Block takeBlock(NodeIndex node)
    {
        std::optional<Block> block = function_.removeBlock(node);
        if (!block)
            fail("block " + std::to_string(node.index()) + " was already removed");
        return std::move(*block);
    }
    std::pair<NodeIndex, NodeIndex> conditionalTargets(NodeIndex node) const
    {
        const auto edges = function_.conditionalEdges(node);
        if (!edges)
            fail("block " + std::to_string(node.index()) + " is not a two-way branch");
        return {edges->first.target, edges->second.target};
    }
    // The incoming edges of `node` move to `target`; a source left with two
    // edges to the same block loses its condition.
    void redirectIncoming(NodeIndex node, NodeIndex target)
    {
        std::vector<std::pair<NodeIndex, EdgeIndex>> incoming;
        for (const auto& edge : function_.incomingEdges(node))
            incoming.emplace_back(edge.source, edge.id);
        for (const auto& [source, edgeId] : incoming)
        {
            std::optional<BlockEdge> weight = function_.graph().removeEdge(edgeId);
            if (!weight)
                fail("incoming edge vanished");
            function_.graph().addEdge(source, target, std::move(*weight));
            tryRemoveUnnecessaryCondition(source);
        }
    }

    void findLoopHeaders();
    static bool collapseWithinBudget(std::size_t nodeCount)
    {
        if (nodeCount != 0 && nodeCount > kMaxCollapseNodePairs / nodeCount)
            return false;
        return nodeCount * nodeCount <= kMaxCollapseNodePairs;
    }
    static bool blockIsNoOp(const Block& block)
    {
        return std::all_of(block.begin(), block.end(), [](const Statement& s) { return s.is<Comment>(); });
    }
    bool tryMatchPattern(NodeIndex node, const Dominators& dominators, const Dominators& postDom);
    bool matchBlocks();
    bool collapse();

    // jump.rs
    bool tryRemoveUnnecessaryCondition(NodeIndex node);
    bool matchJump(NodeIndex node, std::optional<NodeIndex> target);

    // conditional.rs
    static void simplifyIf(If& ifStat);
    static std::optional<Block> expandIf(If& ifStat);
    bool matchDiamondConditional(NodeIndex entry, NodeIndex thenNode, NodeIndex elseNode);
    bool matchTriangleConditionalOnce(NodeIndex entry, NodeIndex thenNode, NodeIndex elseNode, bool inverted);
    bool matchTriangleConditional(NodeIndex entry, NodeIndex thenNode, NodeIndex elseNode);
    bool refineVirtualEdgeJump(const Dominators& postDom, NodeIndex entry, NodeIndex node, NodeIndex header, std::optional<NodeIndex> next);
    bool refineVirtualEdgeConditional(const Dominators& postDom, NodeIndex entry, NodeIndex thenNode, NodeIndex elseNode, NodeIndex header,
        std::optional<NodeIndex> next);
    bool matchConditional(NodeIndex entry, NodeIndex thenNode, NodeIndex elseNode);

    // loop.rs
    bool isLoopHeader(NodeIndex node) const { return loopHeaders_.count(node) != 0; }
    bool isForNext(NodeIndex node);
    std::pair<NodeIndex, std::size_t> findForInit(NodeIndex forLoop);
    bool tryCollapseLoop(NodeIndex header, const Dominators& dominators, const Dominators& postDom);
    bool tryCollapseRepeatLatch(NodeIndex header);
    std::set<NodeIndex> loopMembers(NodeIndex header, const Dominators& dominators) const;

    // tail duplication, when collapsing stalls
    bool duplicateSharedTail();
    static void renameDeclaredLocals(Block& block);
    std::size_t duplications_ = 0;
    std::size_t duplicatedStatements_ = 0;

    // the dispatcher fallback
    static void appendDispatchTransfer(Block& block, const RcLocal& state, NodeIndex target, const BlockEdge& edge);
    static void lowerDispatchPseudoStatements(Block& block);
    static RValue numericForDispatchCondition(const NumForNext& next);
    static bool dispatchBlockTerminates(const Block& block);
    static void appendDispatchExit(Block& block);
    static If takeDispatchConditional(Block& block, std::size_t functionId, NodeIndex node);
    static Block dispatchTree(const RcLocal& state, std::vector<std::pair<NodeIndex, Block>> cases);
    static void collectDispatchWrites(Block& block, const LocalSet& hoist, std::vector<RcLocal>& out, LocalSet& seen);
    static void collectReferences(const Block& block, std::vector<std::pair<RcLocal, bool>>& out);
    void spillCarriedLocals(Block& tree, std::vector<RcLocal>& carried, Block& prologue);
    static void snapshotCopyCaptures(Block& block, const LocalSet& carried);
    void recordDispatchCarried(const std::vector<std::pair<NodeIndex, Block>>& cases);
    static void detachNestedBlocks(Block& block);
    static cfg::Function detachedFunctionClone(const cfg::Function& function);
    static bool containsInvalidStructure(const Block& block, std::size_t loopDepth);
    Block dispatchRemainingCfg();
};

// ------------------------------------------------------------------ helpers
// over structured blocks (lib.rs free functions)

std::vector<Return> collectRegionTerminalReturns(const cfg::Function& function, const cfg::RecoveryFacts& recovery);
void recoverLoopExitBreaks(Block& block);
void collectReferencedLabels(const Block& block, std::set<Label>& referenced);
void removeUnreferencedLabels(Block& block, const std::set<Label>& referenced);
bool recoverTerminalBackedgeLoop(Block& block);
std::size_t flattenSingleIterationLoops(Block& block);
void relocateUnreachableTerminalReturns(Block& block, const std::vector<Return>& templates);

void cleanupLabels(Block& block)
{
    std::set<Label> referenced;
    collectReferencedLabels(block, referenced);
    removeUnreferencedLabels(block, referenced);
}

// ------------------------------------------------------------------ lib.rs

GraphStructurer::GraphStructurer(cfg::Function function, const cfg::RecoveryFacts& recovery, const std::vector<RcLocal>& externalLocals)
    : function_(std::move(function))
    , externalLocals_(externalLocals)
{
    reachableTerminalReturns_ = collectRegionTerminalReturns(function_, recovery);
    for (const auto& region : recovery.candidateRegions)
        recoveryRegionHeaders_.insert(region.header);
    findLoopHeaders();
}

void GraphStructurer::findLoopHeaders()
{
    loopHeaders_.clear();
    for (NodeIndex header : dfsBackEdgeTargets(function_.graph(), entryNode()))
        loopHeaders_.insert(header);
}

bool GraphStructurer::tryMatchPattern(NodeIndex node, const Dominators& dominators, const Dominators& postDom)
{
    const std::vector<NodeIndex> successors = function_.successorBlocks(node);
    if (tryCollapseLoop(node, dominators, postDom))
    {
        findLoopHeaders();
        return true;
    }
    if (tryRemoveUnnecessaryCondition(node))
        return true;
    switch (successors.size())
    {
    case 0:
        return false;
    case 1:
        // remove unnecessary jumps to allow pattern matching
        return matchJump(node, successors[0]);
    case 2:
    {
        const auto [thenTarget, elseTarget] = conditionalTargets(node);
        return matchConditional(node, thenTarget, elseTarget);
    }
    default:
        fail("block " + std::to_string(node.index()) + " has more than two successors");
    }
}

bool GraphStructurer::matchBlocks()
{
    const NodeIndex entry = entryNode();
    std::unordered_set<NodeIndex, NodeIndexHash> reachable;
    {
        Dfs<cfg::CfgGraph> dfs(function_.graph(), entry);
        while (auto node = dfs.next())
            reachable.insert(*node);
    }
    DfsPostOrder<cfg::CfgGraph> postOrder(function_.graph(), entry);
    Dominators dominators = simpleFastDominators(function_.graph(), entry);
    Dominators postDom = postDominators(function_.graph());

    bool changed = false;
    while (auto node = postOrder.next())
    {
        // Medal unwraps the block here; a node a previous match removed while
        // it waited on the DFS stack has nothing left to match.
        if (!function_.hasBlock(*node))
            continue;
        const bool matched = tryMatchPattern(*node, dominators, postDom);
        if (matched)
        {
            dominators = simpleFastDominators(function_.graph(), entryNode());
            postDom = postDominators(function_.graph());
        }
        changed |= matched;
    }

    for (NodeIndex node : function_.graph().nodeIndices())
    {
        if (reachable.count(node))
            continue;
        // block may have been removed in a previous iteration
        if (!function_.hasBlock(node) || !function_.predecessorBlocks(node).empty())
            continue;
        const Block& block = blockOf(node);
        if (block.empty() || !block.front().is<Label>())
            function_.removeBlock(node);
        else
            changed |= tryMatchPattern(node, dominators, postDom);
    }
    return changed;
}

bool GraphStructurer::collapse()
{
    // Medal loops until a round changes nothing. A pattern pair that keeps
    // undoing each other would never stop, so the rounds are bounded and an
    // over-long collapse takes the dispatcher instead.
    const std::size_t maxRounds = 1024 + 16 * function_.graph().nodeCount();
    std::size_t rounds = 0;
    while (true)
    {
        while (matchBlocks())
        {
            if (++rounds > maxRounds)
                return false;
        }
        if (function_.graph().nodeCount() == 1)
            return true;
        // Upgrade over Medal: a stalled graph is often one small block
        // shared by two paths no nested if can express, such as the fallback
        // of `(a and f()) or g()` once f is inlined. A copy of it per path
        // makes the graph structurable; the dispatcher is the last resort.
        if (cfg::upgradeDisabled("dup") || !duplicateSharedTail())
            return false;
    }
}

namespace
{

constexpr std::size_t kMaxTailStatements = 8;
constexpr std::size_t kMaxDuplications = 32;
constexpr std::size_t kMaxDuplicatedStatements = 256;

// Statements counted through nested blocks; nullopt when the block holds
// something a copy would change the meaning of. A closure would be shared by
// both copies (later passes rewrite its body in place), and labels, gotos and
// loop pseudo-statements are tied to one place in the graph.
std::optional<std::size_t> duplicableSize(const Block& block)
{
    std::size_t size = 0;
    for (const Statement& statement : block)
    {
        if (statement.is<Label>() || statement.is<Goto>() || statement.is<Class>() || statement.is<NumForInit>() ||
            statement.is<NumForNext>() || statement.is<GenericForInit>() || statement.is<GenericForNext>() || statement.is<Close>())
            return std::nullopt;
        bool closure = false;
        Statement& mutableStatement = const_cast<Statement&>(statement);
        traverseRvalues(mutableStatement, [&](RValue& value) { closure |= value.is<Closure>(); });
        if (closure)
            return std::nullopt;
        ++size;
        std::optional<std::size_t> nested = 0;
        const auto add = [&](const Block& inner) {
            if (!nested)
                return;
            const auto innerSize = duplicableSize(inner);
            if (!innerSize)
                nested.reset();
            else
                *nested += *innerSize;
        };
        if (const If* conditional = statement.as<If>())
        {
            add(*conditional->thenBlock);
            add(*conditional->elseBlock);
        }
        else if (const BlockPtr* body = loopBody(statement))
            add(**body);
        else if (const Do* scope = statement.as<Do>())
            add(*scope->block);
        if (!nested)
            return std::nullopt;
        size += *nested;
    }
    return size;
}

} // namespace

// A `local` a copied block declares gets a fresh identity in the copy, so
// the original and the copy never declare one local twice.
void GraphStructurer::renameDeclaredLocals(Block& block)
{
    std::unordered_map<RcLocal, RcLocal, RcLocalHash> renames;
    const std::function<void(const Block&)> collect = [&](const Block& inner) {
        for (const Statement& statement : inner)
        {
            if (const Assign* assign = statement.as<Assign>(); assign && assign->prefix)
                for (const LValue& target : assign->left)
                    if (const RcLocal* local = target.as<RcLocal>(); local && !renames.count(*local))
                        renames.emplace(*local, RcLocal::fresh(local->name()));
            forEachNestedBlock(statement, collect);
            if (const Do* scope = statement.as<Do>())
                collect(*scope->block);
        }
    };
    collect(block);
    if (!renames.empty())
        replaceLocals(block, renames);
}

bool GraphStructurer::duplicateSharedTail()
{
    if (duplications_ >= kMaxDuplications || duplicatedStatements_ >= kMaxDuplicatedStatements)
        return false;
    std::optional<std::pair<std::size_t, NodeIndex>> best;
    for (NodeIndex node : function_.blockIndices())
    {
        if (isEntry(node) || isLoopHeader(node) || isForNext(node))
            continue;
        std::vector<NodeIndex> predecessors = function_.predecessorBlocks(node);
        std::sort(predecessors.begin(), predecessors.end());
        predecessors.erase(std::unique(predecessors.begin(), predecessors.end()), predecessors.end());
        if (predecessors.size() < 2 || std::find(predecessors.begin(), predecessors.end(), node) != predecessors.end())
            continue;
        const std::vector<NodeIndex> successors = function_.successorBlocks(node);
        if (successors.size() > 1 || (successors.size() == 1 && (isLoopHeader(successors[0]) || successors[0] == node)))
            continue;
        const auto size = duplicableSize(blockOf(node));
        if (!size || *size == 0 || *size > kMaxTailStatements)
            continue;
        if (duplicatedStatements_ + *size * (predecessors.size() - 1) > kMaxDuplicatedStatements)
            continue;
        if (!best || *size < best->first)
            best = std::make_pair(*size, node);
    }
    if (!best)
        return false;
    const NodeIndex node = best->second;
    std::vector<NodeIndex> predecessors = function_.predecessorBlocks(node);
    std::sort(predecessors.begin(), predecessors.end());
    predecessors.erase(std::unique(predecessors.begin(), predecessors.end()), predecessors.end());
    std::vector<std::pair<NodeIndex, BlockEdge>> outgoing;
    for (const auto& edge : function_.edges(node))
        outgoing.emplace_back(edge.target, *edge.weight);
    // re-added oldest first, so the copy's edges iterate like the original's
    std::reverse(outgoing.begin(), outgoing.end());
    for (std::size_t i = 1; i < predecessors.size(); ++i)
    {
        const NodeIndex predecessor = predecessors[i];
        const NodeIndex copy = function_.newBlock();
        Block clone = blockOf(node);
        detachNestedBlocks(clone);
        renameDeclaredLocals(clone);
        blockOf(copy) = std::move(clone);
        for (const auto& [target, edge] : outgoing)
            function_.graph().addEdge(copy, target, edge);
        std::vector<EdgeIndex> redirected;
        for (const auto& edge : function_.edges(predecessor))
            if (edge.target == node)
                redirected.push_back(edge.id);
        std::reverse(redirected.begin(), redirected.end());
        for (EdgeIndex edgeId : redirected)
        {
            std::optional<BlockEdge> weight = function_.graph().removeEdge(edgeId);
            if (!weight)
                fail("a duplicated tail lost an incoming edge");
            function_.graph().addEdge(predecessor, copy, std::move(*weight));
        }
    }
    ++duplications_;
    duplicatedStatements_ += best->first * (predecessors.size() - 1);
    if (cfg::traceEnabled())
        std::cerr << "== restructure function " << function_.id << " duplicated tail block " << node.index() << " for "
                  << predecessors.size() - 1 << " predecessor(s)" << std::endl;
    findLoopHeaders();
    return true;
}

void GraphStructurer::appendDispatchTransfer(Block& block, const RcLocal& state, NodeIndex target, const BlockEdge& edge)
{
    if (!edge.arguments.empty())
    {
        Assign arguments;
        for (const auto& [parameter, argument] : edge.arguments)
        {
            arguments.left.push_back(LValue(parameter));
            arguments.right.push_back(argument);
        }
        arguments.parallel = true;
        block.push_back(std::move(arguments));
    }
    block.push_back(Assign({LValue(state)}, {RValue(Literal::fromNumber(static_cast<double>(target.index())))}));
}

namespace
{

RValue callGlobal(const char* name, std::vector<RValue> arguments)
{
    return Call(Global(name), std::move(arguments));
}

RValue stringLiteral(const char* text)
{
    return Literal::fromString(text);
}

// A generic for over something that is not a function does what FORGPREP
// does: __iter supplies the iterator, a __call metamethod is called as is, a
// plain table iterates like next, anything else errors on the first call.
// Without this the dispatcher would call a table directly.
Statement generalizedIterationSetup(const LValue& generatorTarget, const LValue& stateTarget, const LValue& controlTarget)
{
    const RcLocal* generatorLocal = generatorTarget.as<RcLocal>();
    if (!generatorLocal)
        return Empty{};
    const RValue generator = RValue(*generatorLocal);
    const RcLocal metatable = RcLocal::fresh();
    const RValue mt = RValue(metatable);
    const auto isTable = [](RValue value) {
        return RValue(Binary(callGlobal("type", {std::move(value)}), stringLiteral("table"), BinaryOperation::Equal));
    };
    const auto rawField = [&](const char* name) { return callGlobal("rawget", {mt, stringLiteral(name)}); };

    Block body;
    Assign fetch({LValue(metatable)}, {callGlobal("getmetatable", {generator})});
    fetch.prefix = true;
    body.push_back(std::move(fetch));

    Assign viaIter({generatorTarget, stateTarget, controlTarget}, {RValue(Call(rawField("__iter"), {generator}))});
    Assign viaNext({generatorTarget, stateTarget, controlTarget}, {RValue(Global("next")), generator, RValue(Literal::nil())});
    viaNext.parallel = true;

    RValue hasIter = Binary(isTable(mt), RValue(Binary(rawField("__iter"), Literal::nil(), BinaryOperation::NotEqual)), BinaryOperation::And);
    RValue hasCall = Binary(isTable(mt), RValue(Binary(rawField("__call"), Literal::nil(), BinaryOperation::NotEqual)), BinaryOperation::And);
    RValue plainTable = Binary(isTable(generator), RValue(Unary(std::move(hasCall), UnaryOperation::Not)), BinaryOperation::And);

    Block nextBlock;
    nextBlock.push_back(std::move(viaNext));
    Block elseBlock;
    elseBlock.push_back(makeIf(std::move(plainTable), std::move(nextBlock), Block()));
    Block iterBlock;
    iterBlock.push_back(std::move(viaIter));
    body.push_back(makeIf(std::move(hasIter), std::move(iterBlock), std::move(elseBlock)));

    RValue notFunction = Binary(callGlobal("type", {generator}), stringLiteral("function"), BinaryOperation::NotEqual);
    return makeIf(std::move(notFunction), std::move(body), Block());
}

} // namespace

void GraphStructurer::lowerDispatchPseudoStatements(Block& block)
{
    for (std::size_t index = 0; index < block.size(); ++index)
    {
        Statement& statement = block[index];
        if (auto* init = statement.as<NumForInit>())
        {
            Assign assignment(
                {init->counter.first, init->limit.first, init->step.first},
                {RValue(Binary(init->counter.second, init->step.second, BinaryOperation::Sub)), init->limit.second, init->step.second});
            assignment.parallel = true;
            statement = std::move(assignment);
        }
        else if (auto* genericInit = statement.as<GenericForInit>())
        {
            Assign assignment = std::move(genericInit->assign);
            std::optional<Statement> setup;
            if (assignment.left.size() == 3)
                setup = generalizedIterationSetup(assignment.left[0], assignment.left[1], assignment.left[2]);
            statement = std::move(assignment);
            if (setup && !setup->is<Empty>())
            {
                block.insert(block.begin() + static_cast<std::ptrdiff_t>(index + 1), std::move(*setup));
                ++index;
            }
        }
    }
}

RValue GraphStructurer::numericForDispatchCondition(const NumForNext& next)
{
    const RcLocal* counterLocal = next.counter.first.as<RcLocal>();
    if (!counterLocal)
        fail("numeric-for counter must be a local");
    const RcLocal counter = *counterLocal;
    RValue zero = Literal::fromNumber(0.0);
    RValue positiveStep = Binary(next.step, zero, BinaryOperation::GreaterThan);
    RValue positiveLimit = Binary(counter, next.limit, BinaryOperation::LessThanOrEqual);
    RValue nonpositiveStep = Binary(next.step, zero, BinaryOperation::LessThanOrEqual);
    RValue nonpositiveLimit = Binary(counter, next.limit, BinaryOperation::GreaterThanOrEqual);
    return Binary(RValue(Binary(std::move(positiveStep), std::move(positiveLimit), BinaryOperation::And)),
        RValue(Binary(std::move(nonpositiveStep), std::move(nonpositiveLimit), BinaryOperation::And)), BinaryOperation::Or);
}

bool GraphStructurer::dispatchBlockTerminates(const Block& block)
{
    for (auto it = block.rbegin(); it != block.rend(); ++it)
    {
        if (it->is<Comment>() || it->is<Empty>())
            continue;
        if (it->is<Return>() || it->is<Break>() || it->is<Continue>() || it->is<Goto>())
            return true;
        if (const auto* conditional = it->as<If>())
            return !conditional->elseBlock->empty() && dispatchBlockTerminates(*conditional->thenBlock) &&
                   dispatchBlockTerminates(*conditional->elseBlock);
        return false;
    }
    return false;
}

void GraphStructurer::appendDispatchExit(Block& block)
{
    if (!dispatchBlockTerminates(block))
        block.push_back(Break{});
}

If GraphStructurer::takeDispatchConditional(Block& block, std::size_t functionId, NodeIndex node)
{
    if (block.empty())
        fail("function " + std::to_string(functionId) + " conditional dispatcher node " + std::to_string(node.index()) + " is empty");
    Statement tail = std::move(block.back());
    block.pop_back();
    if (auto* conditional = tail.as<If>())
        return std::move(*conditional);
    if (auto* next = tail.as<NumForNext>())
    {
        block.push_back(Assign({next->counter.first}, {RValue(Binary(next->counter.second, next->step, BinaryOperation::Add))}));
        return makeIf(numericForDispatchCondition(*next), Block(), Block());
    }
    if (auto* next = tail.as<GenericForNext>())
    {
        const RcLocal* control = next->resLocals.empty() ? nullptr : next->resLocals.front().as<RcLocal>();
        if (!control)
            fail("generic-for control result must be a local");
        const RcLocal controlLocal = *control;
        Assign results(next->resLocals, {RValue(Call(next->generator, {next->state, next->internalControl.second}))});
        results.parallel = true;
        block.push_back(std::move(results));
        block.push_back(Assign({next->internalControl.first}, {RValue(controlLocal)}));
        return makeIf(Binary(controlLocal, Literal::nil(), BinaryOperation::NotEqual), Block(), Block());
    }
    fail("function " + std::to_string(functionId) + " conditional dispatcher node " + std::to_string(node.index()) +
         " has no branch condition");
}

void GraphStructurer::detachNestedBlocks(Block& block)
{
    const auto detach = [](BlockPtr& nested) {
        Block copy = nested ? *nested : Block();
        detachNestedBlocks(copy);
        nested = makeBlock(std::move(copy));
    };
    for (Statement& statement : block)
    {
        if (auto* conditional = statement.as<If>())
        {
            detach(conditional->thenBlock);
            detach(conditional->elseBlock);
        }
        else if (auto* scope = statement.as<Do>())
            detach(scope->block);
        else if (auto* loop = statement.as<While>())
            detach(loop->block);
        else if (auto* repeat = statement.as<Repeat>())
            detach(repeat->block);
        else if (auto* numericFor = statement.as<NumericFor>())
            detach(numericFor->block);
        else if (auto* genericFor = statement.as<GenericFor>())
            detach(genericFor->block);
    }
}

cfg::Function GraphStructurer::detachedFunctionClone(const cfg::Function& function)
{
    cfg::Function detached = function;
    for (NodeIndex node : detached.blockIndices())
        detachNestedBlocks(*detached.block(node));
    return detached;
}

bool GraphStructurer::containsInvalidStructure(const Block& block, std::size_t loopDepth)
{
    bool terminated = false;
    for (const Statement& statement : block)
    {
        if (statement.is<Comment>() || statement.is<Empty>())
            continue;
        if (terminated)
            return true;
        bool invalid = false;
        if (statement.is<Break>() || statement.is<Continue>())
            invalid = loopDepth == 0;
        else if (statement.is<Goto>() || statement.is<Label>() || statement.is<NumForInit>() || statement.is<NumForNext>() ||
                 statement.is<GenericForInit>() || statement.is<GenericForNext>())
            invalid = true;
        else if (const auto* conditional = statement.as<If>())
            invalid = containsInvalidStructure(*conditional->thenBlock, loopDepth) ||
                      containsInvalidStructure(*conditional->elseBlock, loopDepth);
        else if (const auto* scope = statement.as<Do>())
            invalid = containsInvalidStructure(*scope->block, loopDepth);
        else if (const BlockPtr* body = loopBody(statement))
            invalid = containsInvalidStructure(**body, loopDepth + 1);
        if (invalid)
            return true;
        terminated = statement.is<Return>() || statement.is<Break>() || statement.is<Continue>();
    }
    return false;
}

Block GraphStructurer::dispatchTree(const RcLocal& state, std::vector<std::pair<NodeIndex, Block>> cases)
{
    if (cases.empty())
        return singleStatement(Break{});
    if (cases.size() == 1)
    {
        auto [node, block] = std::move(cases.back());
        RValue condition = Binary(state, Literal::fromNumber(static_cast<double>(node.index())), BinaryOperation::Equal);
        return singleStatement(makeIf(std::move(condition), std::move(block), singleStatement(Break{})));
    }
    const std::size_t half = cases.size() / 2;
    std::vector<std::pair<NodeIndex, Block>> right(
        std::make_move_iterator(cases.begin() + static_cast<std::ptrdiff_t>(half)), std::make_move_iterator(cases.end()));
    cases.resize(half);
    const NodeIndex pivot = cases.back().first;
    RValue condition = Binary(state, Literal::fromNumber(static_cast<double>(pivot.index())), BinaryOperation::LessThanOrEqual);
    return singleStatement(makeIf(std::move(condition), dispatchTree(state, std::move(cases)), dispatchTree(state, std::move(right))));
}

// Lowers any graph that cannot be expressed with structured statements to a
// bounded state machine. A balanced decision tree keeps later passes and the
// runtime dispatch logarithmic in the block count.
// The locals a dispatched block assigns, in first-write order. A for loop's
// own control locals are declared by the loop and stay there. A `local`
// statement inside a case becomes a plain assignment: the hoisted declaration
// is the one that binds it.
void GraphStructurer::collectDispatchWrites(Block& block, const LocalSet& hoist, std::vector<RcLocal>& out, LocalSet& seen)
{
    const auto add = [&](const RcLocal& local) {
        if (hoist.count(local) && seen.insert(local).second)
            out.push_back(local);
    };
    for (Statement& statement : block)
    {
        if (Assign* assign = statement.as<Assign>())
        {
            bool anyHoisted = false;
            for (const LValue& target : assign->left)
                if (const RcLocal* local = target.as<RcLocal>())
                {
                    add(*local);
                    anyHoisted |= hoist.count(*local) != 0;
                }
            // the declaration placement pass declares the others where used
            if (assign->prefix && anyHoisted)
                assign->prefix = false;
        }
        else if (const Class* cls = statement.as<Class>())
            add(cls->target);
        else if (If* conditional = statement.as<If>())
        {
            collectDispatchWrites(*conditional->thenBlock, hoist, out, seen);
            collectDispatchWrites(*conditional->elseBlock, hoist, out, seen);
        }
        else if (Do* scope = statement.as<Do>())
            collectDispatchWrites(*scope->block, hoist, out, seen);
        else if (While* loop = statement.as<While>())
            collectDispatchWrites(*loop->block, hoist, out, seen);
        else if (Repeat* repeat = statement.as<Repeat>())
            collectDispatchWrites(*repeat->block, hoist, out, seen);
        else if (NumericFor* numericFor = statement.as<NumericFor>())
        {
            seen.insert(numericFor->counter);
            collectDispatchWrites(*numericFor->block, hoist, out, seen);
        }
        else if (GenericFor* genericFor = statement.as<GenericFor>())
        {
            seen.insert(genericFor->resLocals.begin(), genericFor->resLocals.end());
            collectDispatchWrites(*genericFor->block, hoist, out, seen);
        }
    }
}

// Every local reference in evaluation order, paired with whether it writes.
void GraphStructurer::collectReferences(const Block& block, std::vector<std::pair<RcLocal, bool>>& out)
{
    const auto reads = [&](const LocalRefs& locals) {
        for (const RcLocal* local : locals)
            out.emplace_back(*local, false);
    };
    for (const Statement& statement : block)
    {
        if (const If* conditional = statement.as<If>())
        {
            reads(valuesRead(conditional->condition));
            collectReferences(*conditional->thenBlock, out);
            collectReferences(*conditional->elseBlock, out);
            continue;
        }
        if (const While* loop = statement.as<While>())
        {
            reads(valuesRead(loop->condition));
            collectReferences(*loop->block, out);
            continue;
        }
        if (const Repeat* repeat = statement.as<Repeat>())
        {
            collectReferences(*repeat->block, out);
            reads(valuesRead(repeat->condition));
            continue;
        }
        if (const Do* scope = statement.as<Do>())
        {
            collectReferences(*scope->block, out);
            continue;
        }
        reads(valuesRead(statement));
        for (const RcLocal* local : valuesWritten(statement))
            out.emplace_back(*local, true);
        if (const NumericFor* numericFor = statement.as<NumericFor>())
            collectReferences(*numericFor->block, out);
        else if (const GenericFor* genericFor = statement.as<GenericFor>())
            collectReferences(*genericFor->block, out);
    }
}

// The expression passes assume every use of a local defined in a block is
// nested after the definition, which structured code guarantees and a
// dispatcher does not: a value one case writes and another reads, or that a
// case reads before writing it (left by the previous trip through the loop),
// must not be inlined or folded away.
void GraphStructurer::recordDispatchCarried(const std::vector<std::pair<NodeIndex, Block>>& cases)
{
    std::map<RcLocal, std::size_t> caseCount;
    LocalSet readFirst;
    for (const auto& [node, block] : cases)
    {
        std::vector<std::pair<RcLocal, bool>> references;
        collectReferences(block, references);
        LocalSet seenHere;
        for (const auto& [local, isWrite] : references)
        {
            if (!seenHere.insert(local).second)
                continue;
            ++caseCount[local];
            if (!isWrite)
                readFirst.insert(local);
        }
    }
    // Parameters and upvalues are included: they are never redeclared, but
    // a parameter one case reassigns and another reads must not be inlined.
    for (const auto& [local, count] : caseCount)
        if (count > 1 || readFirst.count(local))
            dispatchCarried_.push_back(local);
}

namespace
{

// Luau allows 200 locals per function; a dispatcher keeps this many carried
// values as locals and moves the rest into a table.
constexpr std::size_t kMaxHoistedLocals = 150;

// Locals whose position in the AST cannot hold an index expression.
void collectPinnedLocals(const Block& block, LocalSet& pinned)
{
    for (const Statement& statement : block)
    {
        if (const NumericFor* numericFor = statement.as<NumericFor>())
            pinned.insert(numericFor->counter);
        else if (const GenericFor* genericFor = statement.as<GenericFor>())
            pinned.insert(genericFor->resLocals.begin(), genericFor->resLocals.end());
        else if (const Class* cls = statement.as<Class>())
            pinned.insert(cls->target);
        else if (const SetList* setList = statement.as<SetList>())
            pinned.insert(setList->objectLocal);
        else if (const Close* close = statement.as<Close>())
            pinned.insert(close->locals.begin(), close->locals.end());
        Statement& mutableStatement = const_cast<Statement&>(statement);
        traverseRvalues(mutableStatement, [&](RValue& value) {
            if (const Closure* closure = value.as<Closure>())
                for (const Upvalue& upvalue : closure->upvalues)
                    pinned.insert(upvalue.local);
        });
        forEachNestedBlock(statement, [&](const Block& nested) { collectPinnedLocals(nested, pinned); });
        if (const Do* scope = statement.as<Do>())
            collectPinnedLocals(*scope->block, pinned);
    }
}

using SpillMap = std::unordered_map<RcLocal, RValue, RcLocalHash>;

void spillRvalue(RValue& value, const SpillMap& spills)
{
    if (const RcLocal* local = value.as<RcLocal>())
    {
        if (const auto it = spills.find(*local); it != spills.end())
            value = it->second;
        return;
    }
    if (value.is<Closure>())
        return;
    for (RValue* child : rvaluesMut(value))
        spillRvalue(*child, spills);
}

void spillBlock(Block& block, const SpillMap& spills)
{
    for (Statement& statement : block)
    {
        if (Assign* assign = statement.as<Assign>())
        {
            for (LValue& target : assign->left)
            {
                if (const RcLocal* local = target.as<RcLocal>())
                {
                    if (const auto it = spills.find(*local); it != spills.end())
                    {
                        const Index* index = it->second.as<Index>();
                        target = LValue(Index(*index->left, *index->right));
                    }
                }
                else if (Index* index = target.as<Index>())
                {
                    spillRvalue(*index->left, spills);
                    spillRvalue(*index->right, spills);
                }
            }
            for (RValue& value : assign->right)
                spillRvalue(value, spills);
        }
        else
        {
            for (LValue* target : lvaluesMut(statement))
                if (Index* index = target->as<Index>())
                {
                    spillRvalue(*index->left, spills);
                    spillRvalue(*index->right, spills);
                }
            for (RValue* value : rvaluesMut(statement))
                spillRvalue(*value, spills);
        }
        forEachNestedBlockMut(statement, [&](Block& nested) { spillBlock(nested, spills); });
        if (Do* scope = statement.as<Do>())
            spillBlock(*scope->block, spills);
    }
}

} // namespace

// A carried local lives outside the dispatch loop, so one binding serves
// every pass through it. Where the source had a fresh binding each time (a
// loop variable, a local declared in a loop body) a closure that captured it
// by value would now share the last value. A by-value capture is one the
// compiler proved is never written after the capture, so a fresh local holding
// the value at the closure's creation is exactly what it saw.
void GraphStructurer::snapshotCopyCaptures(Block& block, const LocalSet& carried)
{
    for (std::size_t index = 0; index < block.size(); ++index)
    {
        forEachNestedBlockMut(block[index], [&](Block& nested) { snapshotCopyCaptures(nested, carried); });
        if (Do* scope = block[index].as<Do>())
            snapshotCopyCaptures(*scope->block, carried);
        LocalSet written;
        for (const RcLocal* local : valuesWritten(block[index]))
            written.insert(*local);
        std::vector<Statement> snapshots;
        std::unordered_map<RcLocal, RcLocal, RcLocalHash> fresh;
        traverseRvalues(block[index], [&](RValue& value) {
            Closure* closure = value.as<Closure>();
            if (!closure)
                return;
            for (Upvalue& upvalue : closure->upvalues)
            {
                if (upvalue.kind == Upvalue::Kind::Ref && carried.count(upvalue.local) && cfg::traceEnabled())
                    std::cerr << "== dispatcher: by-reference capture of carried local " << upvalue.local.display() << std::endl;
                if (upvalue.kind != Upvalue::Kind::Copy || !carried.count(upvalue.local) || written.count(upvalue.local))
                    continue;
                auto it = fresh.find(upvalue.local);
                if (it == fresh.end())
                {
                    const RcLocal snapshot = RcLocal::fresh(upvalue.local.name());
                    Assign assign({LValue(snapshot)}, {RValue(upvalue.local)});
                    assign.prefix = true;
                    snapshots.push_back(std::move(assign));
                    it = fresh.emplace(upvalue.local, snapshot).first;
                }
                upvalue.local = it->second;
            }
        });
        if (snapshots.empty())
            continue;
        block.insert(block.begin() + static_cast<std::ptrdiff_t>(index), std::make_move_iterator(snapshots.begin()),
            std::make_move_iterator(snapshots.end()));
        index += snapshots.size();
    }
}

// A dispatcher can carry more values than Luau has locals for. The excess
// moves into slots of one table, R[1], R[2], ...; a local a closure captures,
// or one in a position only a local can take (a loop control variable, a
// class target), always stays a local.
void GraphStructurer::spillCarriedLocals(Block& tree, std::vector<RcLocal>& carried, Block& prologue)
{
    // CUSTOM_LUAU_DECOMPILE_DISABLE=spillall spills everything it can, which
    // is how the spill path is tested on programs small enough to check
    const std::size_t limit = cfg::upgradeDisabled("spillall") ? 1 : kMaxHoistedLocals;
    if (carried.size() <= limit || cfg::upgradeDisabled("spill"))
        return;
    LocalSet pinned;
    collectPinnedLocals(tree, pinned);
    std::vector<RcLocal> kept;
    std::vector<RcLocal> spilled;
    for (const RcLocal& local : carried)
    {
        if (pinned.count(local) || kept.size() < limit - 1)
            kept.push_back(local);
        else
            spilled.push_back(local);
    }
    if (spilled.empty())
        return;
    const RcLocal registers = RcLocal::fresh(std::string("R"));
    SpillMap spills;
    for (std::size_t i = 0; i < spilled.size(); ++i)
        spills.emplace(spilled[i], RValue(Index(registers, Literal::fromNumber(static_cast<double>(i + 1)))));
    spillBlock(tree, spills);
    Assign table({LValue(registers)}, {RValue(Table{})});
    table.prefix = true;
    prologue.push_back(std::move(table));
    carried = std::move(kept);
    // the table is shared by every case; nothing may inline or fold it
    dispatchCarried_.push_back(registers);
    if (cfg::traceEnabled())
        std::cerr << "== restructure function " << function_.id << " dispatcher spilled " << spilled.size() << " carried locals into a table"
                  << std::endl;
}

Block GraphStructurer::dispatchRemainingCfg()
{
    const NodeIndex entry = entryNode();
    std::vector<NodeIndex> nodes;
    {
        Dfs<cfg::CfgGraph> dfs(function_.graph(), entry);
        while (auto node = dfs.next())
            nodes.push_back(*node);
    }
    std::sort(nodes.begin(), nodes.end());

    struct Pending
    {
        NodeIndex node;
        Block block;
        std::vector<std::pair<NodeIndex, BlockEdge>> edges;
    };
    std::vector<Pending> blocks;
    blocks.reserve(nodes.size());
    // Every edge is read before any block is removed: removing a block also
    // removes the edges INTO it, which Medal reads afterwards, so a block
    // dispatched after its successor lost the transfer to it.
    for (NodeIndex node : nodes)
    {
        Pending pending;
        pending.node = node;
        for (const auto& edge : function_.edges(node))
            pending.edges.emplace_back(edge.target, *edge.weight);
        blocks.push_back(std::move(pending));
    }
    for (Pending& pending : blocks)
    {
        pending.block = takeBlock(pending.node);
        lowerDispatchPseudoStatements(pending.block);
    }

    const RcLocal state = RcLocal::fresh();
    std::vector<std::pair<NodeIndex, Block>> cases;
    cases.reserve(blocks.size());
    for (Pending& pending : blocks)
    {
        Block& block = pending.block;
        const auto& edges = pending.edges;
        if (edges.empty())
            appendDispatchExit(block);
        else if (edges.size() == 1)
        {
            const auto& [target, edge] = edges[0];
            if (edge.branchType == BranchType::Unconditional)
                appendDispatchTransfer(block, state, target, edge);
            else
            {
                If conditional = takeDispatchConditional(block, function_.id, pending.node);
                const bool thenTaken = edge.branchType == BranchType::Then;
                appendDispatchTransfer(thenTaken ? *conditional.thenBlock : *conditional.elseBlock, state, target, edge);
                appendDispatchExit(thenTaken ? *conditional.elseBlock : *conditional.thenBlock);
                block.push_back(std::move(conditional));
            }
        }
        else if (edges.size() == 2)
        {
            const auto* thenEdge = &edges[0];
            const auto* elseEdge = &edges[1];
            if (thenEdge->second.branchType == BranchType::Else && elseEdge->second.branchType == BranchType::Then)
                std::swap(thenEdge, elseEdge);
            else if (thenEdge->second.branchType != BranchType::Then || elseEdge->second.branchType != BranchType::Else)
                fail("conditional dispatcher node must have then and else edges");
            If conditional = takeDispatchConditional(block, function_.id, pending.node);
            appendDispatchTransfer(*conditional.thenBlock, state, thenEdge->first, thenEdge->second);
            appendDispatchTransfer(*conditional.elseBlock, state, elseEdge->first, elseEdge->second);
            block.push_back(std::move(conditional));
        }
        else
            fail("dispatcher node has more than two successors");
        cases.emplace_back(pending.node, std::move(block));
    }
    recordDispatchCarried(cases);
    {
        const LocalSet carriedSet(dispatchCarried_.begin(), dispatchCarried_.end());
        for (auto& dispatched : cases)
            snapshotCopyCaptures(dispatched.second, carriedSet);
    }
    Block tree = dispatchTree(state, std::move(cases));

    Assign initialize({LValue(state)}, {RValue(Literal::fromNumber(static_cast<double>(entry.index())))});
    initialize.prefix = true;
    Block result;
    result.push_back(std::move(initialize));
    // A value carried from one dispatched block to another crosses an
    // iteration of the dispatch loop, so it is declared before the loop;
    // declaring it where it is first used would put it inside the loop and
    // lose it at the next iteration. A local one case writes and then uses
    // stays declared in that case, which keeps big dispatchers under the
    // local and register limits.
    std::vector<RcLocal> carried;
    LocalSet seen(externalLocals_.begin(), externalLocals_.end());
    seen.insert(state);
    const LocalSet hoist(dispatchCarried_.begin(), dispatchCarried_.end());
    collectDispatchWrites(tree, hoist, carried, seen);
    for (const RcLocal& local : dispatchCarried_)
        if (seen.insert(local).second)
            carried.push_back(local);
    spillCarriedLocals(tree, carried, result);
    if (!carried.empty())
    {
        Assign declaration;
        for (const RcLocal& local : carried)
            declaration.left.push_back(LValue(local));
        declaration.prefix = true;
        result.push_back(std::move(declaration));
    }
    result.push_back(makeWhile(Literal::fromBool(true), std::move(tree)));
    return result;
}

Block GraphStructurer::structure()
{
    std::optional<cfg::Function> collapsedFallback;
    Block result;
    cfg::traceGraph("restructure input", function_);
    if (collapseWithinBudget(function_.graph().nodeCount()) && !cfg::upgradeDisabled("collapse"))
    {
        cfg::Function fallback = detachedFunctionClone(function_);
        const bool collapsed = collapse();
        if (!collapsed)
            cfg::traceGraph("restructure did not collapse", function_);
        if (collapsed)
        {
            collapsedFallback = std::move(fallback);
            result = takeBlock(entryNode());
            if (!result.empty())
                if (const auto* last = result.back().as<Return>(); last && last->values.empty())
                    result.pop_back();
        }
        else
        {
            function_ = std::move(fallback);
            findLoopHeaders();
            result = dispatchRemainingCfg();
        }
    }
    else
        result = dispatchRemainingCfg();

    const auto finish = [this](Block& block) {
        // Loop exits first: an unrecovered `goto` in the interior disqualifies
        // the whole block from terminal back-edge recovery below.
        recoverLoopExitBreaks(block);
        cleanupLabels(block);
        recoverTerminalBackedgeLoop(block);
        flattenSingleIterationLoops(block);
        relocateUnreachableTerminalReturns(block, reachableTerminalReturns_);
        cleanupLabels(block);
    };
    finish(result);
    if (containsInvalidStructure(result, 0) && collapsedFallback)
    {
        if (cfg::traceEnabled())
            std::cerr << "== restructure function " << function_.id << " collapsed to invalid structure:\n" << toString(result) << '\n';
        function_ = std::move(*collapsedFallback);
        dispatchCarried_.clear();
        result = dispatchRemainingCfg();
        finish(result);
    }
    return result;
}

// ------------------------------------------------------------------ jump.rs

bool GraphStructurer::tryRemoveUnnecessaryCondition(NodeIndex node)
{
    Block& block = blockOf(node);
    if (block.empty() || !block.back().is<If>())
        return false;
    const auto edges = function_.conditionalEdges(node);
    if (!edges || edges->first.target != edges->second.target)
        return false;
    const NodeIndex target = edges->first.target;
    RValue condition = std::move(block.back().as<If>()->condition);
    block.pop_back();
    if (auto* call = condition.as<Call>())
        block.push_back(std::move(*call));
    else if (auto* methodCall = condition.as<MethodCall>())
        block.push_back(std::move(*methodCall));
    else if (hasSideEffects(condition))
    {
        Assign assign({LValue(RcLocal::fresh())}, {std::move(condition)});
        assign.prefix = true;
        block.push_back(std::move(assign));
    }
    function_.setEdges(node, {{target, BlockEdge(BranchType::Unconditional)}});
    return true;
}

bool GraphStructurer::matchJump(NodeIndex node, std::optional<NodeIndex> target)
{
    if (target)
    {
        if (node == *target)
            return false;
        if (isForNext(node))
            return false;
        if (!function_.unconditionalEdge(node))
            fail("jump from block " + std::to_string(node.index()) + " is not unconditional");
        if (blockIsNoOp(blockOf(node)) && !isEntry(node) && !isLoopHeader(node))
        {
            redirectIncoming(node, *target);
            function_.removeBlock(node);
            return true;
        }
        const auto edgesFromTarget = [&](NodeIndex to) {
            for (const auto& [source, edge] : function_.edgesToBlock(to))
                if (source == *target)
                    return true;
            return false;
        };
        if (function_.predecessorBlocks(*target).size() == 1 &&
            (!edgesFromTarget(node) || (isLoopHeader(node) && function_.successorBlocks(*target).size() == 2)) &&
            !edgesFromTarget(*target))
        {
            if (!isEntry(*target) && !isLoopHeader(*target) && !isForNext(*target))
            {
                auto edges = function_.removeEdges(*target);
                Block moved = takeBlock(*target);
                Block& block = blockOf(node);
                block.insert(block.end(), std::make_move_iterator(moved.begin()), std::make_move_iterator(moved.end()));
                function_.setEdges(node, std::move(edges));
                return true;
            }
            if (!isEntry(node) && !isLoopHeader(node))
            {
                redirectIncoming(node, *target);
                Block block = takeBlock(node);
                Block& targetBlock = blockOf(*target);
                block.insert(block.end(), std::make_move_iterator(targetBlock.begin()), std::make_move_iterator(targetBlock.end()));
                targetBlock = std::move(block);
                return true;
            }
        }
        return false;
    }
    // node is terminating
    if (!blockIsNoOp(blockOf(node)) || isEntry(node) || isLoopHeader(node) || isForNext(node))
        return false;
    for (NodeIndex predecessor : function_.predecessorBlocks(node))
        if (function_.successorBlocks(predecessor).size() != 1)
            return false;
    std::vector<EdgeIndex> incoming;
    for (const auto& edge : function_.incomingEdges(node))
        incoming.push_back(edge.id);
    for (EdgeIndex edge : incoming)
    {
        std::optional<BlockEdge> weight = function_.graph().removeEdge(edge);
        if (!weight || weight->branchType != BranchType::Unconditional)
            fail("a lone jump into a terminating block was not unconditional");
    }
    function_.removeBlock(node);
    return true;
}

// ------------------------------------------------------------------ conditional.rs

void GraphStructurer::simplifyIf(If& ifStat)
{
    if (auto* unary = ifStat.condition.as<Unary>(); unary && unary->operation == UnaryOperation::Not)
    {
        RValue inner = *unary->value;
        ifStat.condition = std::move(inner);
        std::swap(ifStat.thenBlock, ifStat.elseBlock);
    }
}

std::optional<Block> GraphStructurer::expandIf(If& ifStat)
{
    Block& thenBlock = *ifStat.thenBlock;
    Block& elseBlock = *ifStat.elseBlock;
    const Return* thenReturn = thenBlock.empty() ? nullptr : thenBlock.back().as<Return>();
    const Return* elseReturn = elseBlock.empty() ? nullptr : elseBlock.back().as<Return>();
    if (!thenReturn || !elseReturn)
        return std::nullopt;
    const bool thenEmpty = thenReturn->values.empty();
    const bool elseEmpty = elseReturn->values.empty();
    // the then block moves out and the else block takes its place
    const auto hoistThen = [&]() {
        Block previousThen = std::move(thenBlock);
        thenBlock = std::move(elseBlock);
        elseBlock = Block();
        ifStat.condition = negateCondition(ifStat.condition);
        return previousThen;
    };
    if (thenEmpty && elseEmpty)
    {
        thenBlock.pop_back();
        elseBlock.pop_back();
        return std::nullopt;
    }
    if (!thenEmpty && elseEmpty)
    {
        Block taken = std::move(elseBlock);
        elseBlock = Block();
        return taken;
    }
    if (thenEmpty && !elseEmpty)
        return hoistThen();
    if (thenBlock.size() < elseBlock.size())
    {
        Block taken = std::move(elseBlock);
        elseBlock = Block();
        return taken;
    }
    if (thenBlock.size() > elseBlock.size())
        return hoistThen();
    return std::nullopt;
}

// a -> b -> d + a -> c -> d results in a -> d
bool GraphStructurer::matchDiamondConditional(NodeIndex entry, NodeIndex thenNode, NodeIndex elseNode)
{
    std::vector<NodeIndex> thenSuccessors = function_.successorBlocks(thenNode);
    std::vector<NodeIndex> elseSuccessors = function_.successorBlocks(elseNode);

    if (thenSuccessors.size() > 1 || elseSuccessors.size() > 1)
    {
        if (!isLoopHeader(entry))
            return false;
        const auto swapRemove = [entry](std::vector<NodeIndex>& nodes) {
            const auto it = std::find(nodes.begin(), nodes.end(), entry);
            if (it == nodes.end())
                return false;
            *it = nodes.back();
            nodes.pop_back();
            return true;
        };
        const bool t = swapRemove(thenSuccessors);
        const bool e = swapRemove(elseSuccessors);
        if ((!t && thenSuccessors.size() != 1) || (!e && elseSuccessors.size() != 1))
            return false;
        if (thenSuccessors != elseSuccessors)
            return false;

        const auto refine = [this, entry](NodeIndex n) {
            const auto [thenTarget, elseTarget] = conditionalTargets(n);
            Block& block = blockOf(n);
            if (block.empty())
                fail("a loop-header diamond arm is empty");
            If* ifStat = block.back().as<If>();
            if (!ifStat)
                return false;
            if (thenTarget == entry)
            {
                ifStat->thenBlock = makeBlock(singleStatement(Continue{}));
                return true;
            }
            if (elseTarget == entry)
            {
                ifStat->elseBlock = makeBlock(singleStatement(Continue{}));
                return true;
            }
            return false;
        };
        const bool thenChanged = t && refine(thenNode);
        const bool elseChanged = e && refine(elseNode);
        if (!thenChanged && !elseChanged)
            return false;
        if (t && e && !(thenChanged && elseChanged))
            fail("a loop-header diamond refined one arm of two");
    }
    else if (thenSuccessors != elseSuccessors)
        return false;

    if (function_.predecessorBlocks(thenNode).size() != 1 || function_.predecessorBlocks(elseNode).size() != 1)
        return false;

    Block thenBlock = takeBlock(thenNode);
    Block elseBlock = takeBlock(elseNode);

    std::optional<Block> after;
    {
        Block& block = blockOf(entry);
        If* ifStat = block.empty() ? nullptr : block.back().as<If>();
        if (!ifStat)
            fail("a diamond entry does not end in an if");
        ifStat->thenBlock = makeBlock(std::move(thenBlock));
        ifStat->elseBlock = makeBlock(std::move(elseBlock));
        simplifyIf(*ifStat);
        after = expandIf(*ifStat);
        if (ifStat->thenBlock->empty())
        {
            ifStat->condition = negateCondition(ifStat->condition);
            std::swap(ifStat->thenBlock, ifStat->elseBlock);
        }
        if (after)
            block.insert(block.end(), std::make_move_iterator(after->begin()), std::make_move_iterator(after->end()));
    }

    const std::optional<NodeIndex> exit = thenSuccessors.empty() ? std::nullopt : std::optional<NodeIndex>(thenSuccessors.front());
    if (exit)
        function_.setEdges(entry, {{*exit, BlockEdge(BranchType::Unconditional)}});
    else
        function_.removeEdges(entry);
    matchJump(entry, exit);
    return true;
}

bool GraphStructurer::matchTriangleConditionalOnce(NodeIndex entry, NodeIndex thenNode, NodeIndex elseNode, bool inverted)
{
    const std::vector<NodeIndex> thenSuccessors = function_.successorBlocks(thenNode);
    if (thenSuccessors.size() > 1)
        return false;
    if (function_.predecessorBlocks(thenNode).size() != 1)
        return false;
    if (!thenSuccessors.empty() && thenSuccessors[0] != elseNode)
        return false;

    Block thenBlock = takeBlock(thenNode);
    {
        Block& block = blockOf(entry);
        If* ifStat = block.empty() ? nullptr : block.back().as<If>();
        if (!ifStat)
            fail("a triangle entry does not end in an if");
        ifStat->thenBlock = makeBlock(std::move(thenBlock));
        if (inverted)
            ifStat->condition = negateCondition(ifStat->condition);
    }
    function_.setEdges(entry, {{elseNode, BlockEdge(BranchType::Unconditional)}});
    matchJump(entry, elseNode);
    return true;
}

// a -> b -> c + a -> c results in a -> c
bool GraphStructurer::matchTriangleConditional(NodeIndex entry, NodeIndex thenNode, NodeIndex elseNode)
{
    return matchTriangleConditionalOnce(entry, thenNode, elseNode, false) || matchTriangleConditionalOnce(entry, elseNode, thenNode, true);
}

bool GraphStructurer::refineVirtualEdgeJump(
    const Dominators& postDom, NodeIndex entry, NodeIndex node, NodeIndex header, std::optional<NodeIndex> next)
{
    if (node == header)
    {
        bool mainContinue = false;
        const auto entryPostDominators = postDom.dominators(entry);
        for (NodeIndex predecessor : function_.predecessorBlocks(header))
            if (predecessor != entry && chainContains(entryPostDominators, predecessor))
                mainContinue = true;
        if (!mainContinue)
            return false;
        blockOf(entry).push_back(Continue{});
    }
    else if (next && node == *next)
        blockOf(entry).push_back(Break{});
    function_.setEdges(entry, {});
    return true;
}

bool GraphStructurer::refineVirtualEdgeConditional(const Dominators& postDom, NodeIndex entry, NodeIndex thenNode, NodeIndex elseNode,
    NodeIndex header, std::optional<NodeIndex> next)
{
    const auto mainContinue = [&](NodeIndex arm) {
        const auto armPostDominators = postDom.dominators(arm);
        for (NodeIndex predecessor : function_.predecessorBlocks(header))
            if (predecessor != entry && chainContains(armPostDominators, predecessor))
                return true;
        return false;
    };
    const bool thenMainCont = mainContinue(thenNode);
    const bool elseMainCont = mainContinue(elseNode);

    bool changed = false;
    const std::vector<NodeIndex> headerSuccessors = function_.successorBlocks(header);
    Block& block = blockOf(entry);
    if (block.empty())
        fail("a loop exit block is empty");
    If* ifStat = block.back().as<If>();
    if (!ifStat)
        return false;
    if (thenNode == header && !contains(headerSuccessors, entry) && thenMainCont)
    {
        ifStat->thenBlock = makeBlock(singleStatement(Continue{}));
        changed = true;
    }
    else if (next && thenNode == *next)
    {
        ifStat->thenBlock = makeBlock(singleStatement(Break{}));
        changed = true;
    }
    if (elseNode == header && !contains(headerSuccessors, entry) && elseMainCont)
    {
        ifStat->elseBlock = makeBlock(singleStatement(Continue{}));
        changed = true;
    }
    else if (next && elseNode == *next)
    {
        ifStat->elseBlock = makeBlock(singleStatement(Break{}));
        changed = true;
    }
    const bool thenEmpty = ifStat->thenBlock->empty();
    const bool elseEmpty = ifStat->elseBlock->empty();
    if (!thenEmpty && elseEmpty)
    {
        function_.setEdges(entry, {{elseNode, BlockEdge(BranchType::Unconditional)}});
        changed = true;
    }
    else if (thenEmpty && !elseEmpty)
    {
        ifStat->condition = negateCondition(ifStat->condition);
        std::swap(ifStat->thenBlock, ifStat->elseBlock);
        function_.setEdges(entry, {{thenNode, BlockEdge(BranchType::Unconditional)}});
        changed = true;
    }
    else if (!thenEmpty && !elseEmpty)
    {
        function_.removeEdges(entry);
        changed = true;
    }
    return changed;
}

bool GraphStructurer::matchConditional(NodeIndex entry, NodeIndex thenNode, NodeIndex elseNode)
{
    const Block& block = blockOf(entry);
    if (block.empty())
        fail("a conditional block is empty");
    if (!block.back().is<If>())
        return false; // for loops
    return matchDiamondConditional(entry, thenNode, elseNode) || matchTriangleConditional(entry, thenNode, elseNode);
}

// ------------------------------------------------------------------ loop.rs

bool GraphStructurer::isForNext(NodeIndex node)
{
    const Block& block = blockOf(node);
    return !block.empty() && (block.front().is<GenericForNext>() || block.front().is<NumForNext>());
}

std::pair<NodeIndex, std::size_t> GraphStructurer::findForInit(NodeIndex forLoop)
{
    std::optional<std::pair<NodeIndex, std::size_t>> found;
    std::size_t count = 0;
    for (NodeIndex predecessor : function_.predecessorBlocks(forLoop))
    {
        if (predecessor == forLoop)
            continue;
        const Block& block = blockOf(predecessor);
        for (std::size_t i = block.size(); i-- > 0;)
        {
            const Statement& statement = block[i];
            const bool isInit = statement.is<NumForInit>() || statement.is<GenericForInit>();
            if (isInit || hasSideEffects(statement))
            {
                if (isInit)
                {
                    found = std::make_pair(predecessor, i);
                    ++count;
                }
                break;
            }
        }
    }
    if (count != 1)
        fail("for loop at block " + std::to_string(forLoop.index()) + " has " + std::to_string(count) + " init blocks");
    return *found;
}

bool GraphStructurer::tryCollapseLoop(NodeIndex header, const Dominators& dominators, const Dominators& postDom)
{
    if (!isLoopHeader(header))
    {
        if (!isForNext(header))
            return false;
        // https://github.com/luau-lang/luau/issues/679: a for loop whose body
        // never loops back is still a for loop.
        const auto [thenNode, elseNode] = conditionalTargets(header);
        const std::vector<NodeIndex> thenSuccessors = function_.successorBlocks(thenNode);
        if (thenSuccessors.size() > 1)
            return false;

        const auto [initBlock, initIndex] = findForInit(header);
        if (thenNode != elseNode && function_.predecessorBlocks(thenNode).size() != 1)
            return false;

        const std::vector<NodeIndex> elseSuccessors = function_.successorBlocks(elseNode);
        if (!thenSuccessors.empty())
        {
            const NodeIndex thenSuccessor = thenSuccessors.front();
            if (thenSuccessor != elseNode && !(elseSuccessors.size() == 1 && thenSuccessor == elseSuccessors[0]) &&
                !(thenSuccessor == header && elseNode == initBlock))
                return false;
        }
        else
        {
            // A body with no successors leaves the loop for good. Only a block
            // that ends in a return does so at the source level; any other dead
            // end came from an unstructured jump the for patterns cannot express.
            const Block* thenBlock = function_.block(thenNode);
            if (!thenBlock || thenBlock->empty() || !thenBlock->back().is<Return>())
                return false;
        }

        Block& headerBlock = blockOf(header);
        Statement statement = std::move(headerBlock.back());
        headerBlock.pop_back();
        Block statements = std::move(headerBlock);
        headerBlock = Block();

        Block body;
        if (thenNode == initBlock)
            body = singleStatement(Break{});
        else
        {
            body = takeBlock(thenNode);
            body.insert(body.end(), statements.begin(), statements.end());
            if (body.empty() || !body.back().is<Return>())
                body.push_back(Break{});
        }
        Block& initAst = blockOf(initBlock);
        initAst.insert(initAst.end(), std::make_move_iterator(statements.begin()), std::make_move_iterator(statements.end()));
        Statement forStatement = makeForStatement(std::move(statement), initAst, initIndex, std::move(body));
        initAst.push_back(std::move(forStatement));
        function_.removeBlock(header);
        function_.setEdges(initBlock, {{elseNode, BlockEdge(BranchType::Unconditional)}});
        matchJump(initBlock, elseNode);
        return true;
    }

    if (tryCollapseRepeatLatch(header))
        return true;

    const std::vector<NodeIndex> successors = function_.successorBlocks(header);
    if (contains(successors, header))
    {
        if (!isForNext(header))
        {
            if (successors.size() == 2)
            {
                Block& headerBlock = blockOf(header);
                If* ifStat = headerBlock.empty() ? nullptr : headerBlock.back().as<If>();
                if (!ifStat)
                    fail("a self-looping header does not end in an if");
                RValue condition = std::move(ifStat->condition);
                headerBlock.pop_back();
                const auto edges = function_.conditionalEdges(header);
                if (!edges)
                    fail("a self-looping header is not a two-way branch");
                NodeIndex next;
                if (edges->first.target == header)
                {
                    condition = negateCondition(std::move(condition));
                    next = edges->second.target;
                }
                else
                    next = edges->first.target;
                Block& block = blockOf(header);
                Block loopBlock = block;
                if (block.empty())
                    block = singleStatement(makeWhile(negateCondition(std::move(condition)), std::move(loopBlock)));
                else
                    block = singleStatement(makeRepeat(std::move(condition), std::move(loopBlock)));
                function_.setEdges(header, {{next, BlockEdge(BranchType::Unconditional)}});
                matchJump(header, next);
            }
            else
            {
                Block& block = blockOf(header);
                Block loopBlock = block;
                block = singleStatement(makeWhile(Literal::fromBool(true), std::move(loopBlock)));
                function_.removeEdges(header);
                matchJump(header, std::nullopt);
            }
        }
        else
        {
            std::optional<NodeIndex> next;
            if (successors.size() == 2)
            {
                const auto [thenTarget, elseTarget] = conditionalTargets(header);
                if (thenTarget != header)
                    fail("a self-looping for does not loop on its then edge");
                next = elseTarget;
            }
            else if (successors.size() != 1)
                fail("a self-looping for has more than two successors");
            Block& headerBlock = blockOf(header);
            Statement statement = std::move(headerBlock.back());
            headerBlock.pop_back();
            Block statements = std::move(headerBlock);
            headerBlock = Block();

            const auto [initBlock, initIndex] = findForInit(header);
            Block body = statements;
            Block& initAst = blockOf(initBlock);
            initAst.insert(initAst.end(), std::make_move_iterator(statements.begin()), std::make_move_iterator(statements.end()));
            Statement forStatement = makeForStatement(std::move(statement), initAst, initIndex, std::move(body));
            initAst.push_back(std::move(forStatement));
            function_.removeBlock(header);
            if (next)
                function_.setEdges(initBlock, {{*next, BlockEdge(BranchType::Unconditional)}});
            else
                function_.removeEdges(initBlock);
            matchJump(initBlock, next);
        }
        return true;
    }

    if (successors.size() == 2)
    {
        NodeIndex next = successors[0];
        NodeIndex body = successors[1];
        if (postDom.immediateDominator(header) == body)
            std::swap(next, body);
        if (body == header)
            fail("a loop body is its own header");

        const auto predecessorsBesidesSelf = [this](NodeIndex node) {
            std::size_t count = 0;
            for (NodeIndex predecessor : function_.predecessorBlocks(node))
                if (predecessor != node)
                    ++count;
            return count;
        };
        if (predecessorsBesidesSelf(body) != 1)
        {
            std::swap(next, body);
            if (predecessorsBesidesSelf(body) != 1)
                return false;
        }

        // TODO in Medal: excluding the header itself fixes `for i = 1, 10 do end`
        std::vector<NodeIndex> continues;
        for (NodeIndex predecessor : function_.predecessorBlocks(header))
            if (predecessor != header && chainContains(dominators.dominators(predecessor), header))
                continues.push_back(predecessor);

        bool changed = false;
        std::vector<NodeIndex> commonPostDoms;
        {
            const auto bodyChain = postDom.dominators(body);
            const auto nextChain = postDom.dominators(next);
            if (bodyChain && nextChain)
                for (NodeIndex node : *bodyChain)
                    if (contains(*nextChain, node))
                        commonPostDoms.push_back(node);
        }
        if (!isForNext(header))
        {
            // Upgrade over Medal: the exit found here must be outside the
            // loop. A virtual exit can make a loop's own latch the common
            // post-dominator, and treating that as the exit would turn the
            // rest of the loop body into code after the loop.
            const std::set<NodeIndex> members = loopMembers(header, dominators);
            std::optional<NodeIndex> newNext;
            for (NodeIndex candidate : commonPostDoms)
            {
                if (!function_.hasBlock(candidate) || (members.count(candidate) && !cfg::upgradeDisabled("loopexit")))
                    continue;
                bool all = true;
                for (NodeIndex continueNode : continues)
                    if (!chainContains(postDom.dominators(continueNode), candidate))
                    {
                        all = false;
                        break;
                    }
                if (all)
                {
                    newNext = candidate;
                    break;
                }
            }
            if (newNext && *newNext != next)
            {
                next = *newNext;
                const NodeIndex conditionBlock = function_.newBlock();
                body = conditionBlock;
                Block newHeaderBlock = singleStatement(makeIf(Literal::fromBool(true), Block(), Block()));
                Block previousHeader = std::move(blockOf(header));
                blockOf(header) = std::move(newHeaderBlock);
                blockOf(conditionBlock) = std::move(previousHeader);
                auto edges = function_.removeEdges(header);
                function_.setEdges(conditionBlock, std::move(edges));
                function_.setEdges(header, {{body, BlockEdge(BranchType::Then)}, {next, BlockEdge(BranchType::Else)}});
                changed = true;
            }
        }

        std::vector<NodeIndex> breaks;
        for (NodeIndex predecessor : function_.predecessorBlocks(next))
            if (predecessor != header && chainContains(dominators.dominators(predecessor), body))
                breaks.push_back(predecessor);

        const std::optional<NodeIndex> bodySuccessor = exactlyOne(function_.successorBlocks(body));
        const bool bodyLoopsBack = bodySuccessor && *bodySuccessor == header;

        // TODO in Medal: is this needed?
        if (!bodyLoopsBack)
        {
            for (NodeIndex predecessor : function_.predecessorBlocks(header))
            {
                if (predecessor == header)
                    continue;
                const auto chain = dominators.dominators(predecessor);
                if (!chainContains(chain, body) && chainContains(chain, header) && chainContains(chain, next))
                    return changed;
            }
        }

        const std::optional<NodeIndex> loopNext =
            bodyLoopsBack || chainContains(postDom.dominators(header), next) ? std::optional<NodeIndex>(next) : std::nullopt;

        std::set<NodeIndex> refine(breaks.begin(), breaks.end());
        refine.insert(continues.begin(), continues.end());
        for (NodeIndex node : refine)
        {
            if (const auto edges = function_.conditionalEdges(node))
                changed |= refineVirtualEdgeConditional(postDom, node, edges->first.target, edges->second.target, header, loopNext);
            else if (const auto edge = function_.unconditionalEdge(node))
                changed |= refineVirtualEdgeJump(postDom, node, edge->target, header, loopNext);
            else
                fail("a loop break or continue block has no successor");
        }

        const std::optional<NodeIndex> bodySuccessorNow = exactlyOne(function_.successorBlocks(body));
        if (bodySuccessorNow && *bodySuccessorNow == header && loopNext)
        {
            Block& headerBlock = blockOf(header);
            if (headerBlock.empty())
                fail("a loop header is empty");
            Statement statement = std::move(headerBlock.back());
            headerBlock.pop_back();
            if (auto* ifStat = statement.as<If>())
            {
                RValue ifCondition = std::move(ifStat->condition);
                const NodeIndex headerElseTarget = conditionalTargets(header).second;
                Block loopBlock = takeBlock(body);

                Statement whileStatement;
                Block& remaining = blockOf(header);
                if (!remaining.empty())
                {
                    Block bodyBlock = std::move(remaining);
                    remaining = Block();
                    if (headerElseTarget != body)
                        ifCondition = negateCondition(std::move(ifCondition));
                    bodyBlock.push_back(makeIf(std::move(ifCondition), singleStatement(Break{}), Block()));
                    bodyBlock.insert(bodyBlock.end(), std::make_move_iterator(loopBlock.begin()), std::make_move_iterator(loopBlock.end()));
                    whileStatement = makeWhile(Literal::fromBool(true), std::move(bodyBlock));
                }
                else
                {
                    if (headerElseTarget == body)
                        ifCondition = negateCondition(std::move(ifCondition));
                    whileStatement = makeWhile(std::move(ifCondition), std::move(loopBlock));
                }
                blockOf(header).push_back(std::move(whileStatement));
                function_.setEdges(header, {{*loopNext, BlockEdge(BranchType::Unconditional)}});
                matchJump(header, *loopNext);
                return true;
            }

            Block statements = std::move(blockOf(header));
            blockOf(header) = Block();
            const auto [initBlock, initIndex] = findForInit(header);
            Block forBody = takeBlock(body);
            forBody.insert(forBody.end(), statements.begin(), statements.end());
            Block& initAst = blockOf(initBlock);
            initAst.insert(initAst.end(), std::make_move_iterator(statements.begin()), std::make_move_iterator(statements.end()));
            Statement forStatement = makeForStatement(std::move(statement), initAst, initIndex, std::move(forBody));
            initAst.push_back(std::move(forStatement));
            function_.removeBlock(header);
            function_.setEdges(initBlock, {{*loopNext, BlockEdge(BranchType::Unconditional)}});
            matchJump(initBlock, *loopNext);
            return true;
        }
        return changed;
    }

    if (const auto body = exactlyOne(successors))
    {
        const auto bodySuccessor = exactlyOne(function_.successorBlocks(*body));
        if (bodySuccessor && *bodySuccessor == header)
        {
            Block loopBlock = takeBlock(*body);
            Block& headerBlock = blockOf(header);
            Block bodyBlock = std::move(headerBlock);
            headerBlock = Block();
            bodyBlock.insert(bodyBlock.end(), std::make_move_iterator(loopBlock.begin()), std::make_move_iterator(loopBlock.end()));
            blockOf(header).push_back(makeWhile(Literal::fromBool(true), std::move(bodyBlock)));
            function_.setEdges(header, {});
            return true;
        }
    }
    return false;
}

// The natural loop of `header`: the header and every block that reaches one
// of its back edges without passing through it.
std::set<NodeIndex> GraphStructurer::loopMembers(NodeIndex header, const Dominators& dominators) const
{
    std::set<NodeIndex> members{header};
    std::vector<NodeIndex> stack;
    for (NodeIndex predecessor : function_.predecessorBlocks(header))
        if (predecessor != header && chainContains(dominators.dominators(predecessor), header))
            stack.push_back(predecessor);
    while (!stack.empty())
    {
        const NodeIndex node = stack.back();
        stack.pop_back();
        if (!members.insert(node).second)
            continue;
        for (NodeIndex predecessor : function_.predecessorBlocks(node))
            if (!members.count(predecessor))
                stack.push_back(predecessor);
    }
    return members;
}

bool GraphStructurer::tryCollapseRepeatLatch(NodeIndex header)
{
    if (!recoveryRegionHeaders_.count(header))
        return false;
    const auto edges = function_.conditionalEdges(header);
    if (!edges)
        return false;
    const NodeIndex thenTarget = edges->first.target;
    const NodeIndex elseTarget = edges->second.target;
    const auto loopsBack = [&](NodeIndex node) {
        const auto successor = exactlyOne(function_.successorBlocks(node));
        return successor && *successor == header;
    };
    const Block& headerBlock = blockOf(header);
    const If* lastIf = headerBlock.empty() ? nullptr : headerBlock.back().as<If>();
    NodeIndex latch;
    NodeIndex exit;
    std::optional<RValue> condition;
    if (loopsBack(thenTarget))
    {
        latch = thenTarget;
        exit = elseTarget;
        if (lastIf)
            condition = negateCondition(lastIf->condition);
    }
    else if (loopsBack(elseTarget))
    {
        latch = elseTarget;
        exit = thenTarget;
        if (lastIf)
            condition = lastIf->condition;
    }
    else
        return false;
    if (!condition)
        return false;
    if (function_.predecessorBlocks(latch).size() != 1 || function_.predecessorBlocks(exit).size() != 1)
        return false;

    const Block& latchBlock = blockOf(latch);
    if (latchBlock.size() != 1)
        return false;
    const Assign* latchAssignPtr = latchBlock.front().as<Assign>();
    if (!latchAssignPtr || latchAssignPtr->prefix || latchAssignPtr->parallel || latchAssignPtr->left.size() != 1 ||
        latchAssignPtr->right.size() != 1)
        return false;
    const Assign latchAssign = *latchAssignPtr;
    const RcLocal* carriedPtr = latchAssign.left[0].as<RcLocal>();
    const RcLocal* nextValuePtr = latchAssign.right[0].as<RcLocal>();
    if (!carriedPtr || !nextValuePtr)
        return false;
    const RcLocal carried = *carriedPtr;
    const RcLocal nextValue = *nextValuePtr;
    bool readsCarried = false;
    bool readsNext = false;
    for (const RcLocal* read : valuesRead(*condition))
    {
        readsCarried |= *read == carried;
        readsNext |= *read == nextValue;
    }
    if (!readsCarried || !readsNext)
        return false;

    const RcLocal snapshot = function_.newSyntheticLocal(carried);
    snapshot.name() = "previous";
    replaceValuesRead(*condition, carried, snapshot);
    Block body = std::move(blockOf(header));
    blockOf(header) = Block();
    body.pop_back();
    body.insert(body.begin(), Statement(Assign({LValue(snapshot)}, {RValue(carried)})));
    body.push_back(latchAssign);

    function_.removeBlock(latch);
    for (Statement& statement : blockOf(exit))
        replaceValuesRead(statement, nextValue, carried);
    blockOf(header) = singleStatement(makeRepeat(std::move(*condition), std::move(body)));
    function_.setEdges(header, {{exit, BlockEdge(BranchType::Unconditional)}});
    matchJump(header, exit);
    return true;
}

// ------------------------------------------------------------------ lib.rs free functions

// Rewrites `goto L` as `break` inside one loop level. Nested loops are not
// descended into: `break` binds to the innermost loop. Closures are separate
// functions and are not descended into either.
bool replaceExitGotosWithBreak(Block& block, const Label& label)
{
    bool changed = false;
    for (Statement& statement : block)
    {
        if (const auto* jump = statement.as<Goto>(); jump && jump->label == label)
        {
            statement = Break{};
            changed = true;
        }
        else if (auto* conditional = statement.as<If>())
        {
            changed |= replaceExitGotosWithBreak(*conditional->thenBlock, label);
            changed |= replaceExitGotosWithBreak(*conditional->elseBlock, label);
        }
        else if (auto* scope = statement.as<Do>())
            changed |= replaceExitGotosWithBreak(*scope->block, label);
    }
    return changed;
}

// Rewrites jumps to the statement immediately after a loop as `break`.
void recoverLoopExitBreaks(Block& block)
{
    for (Statement& statement : block)
    {
        if (auto* conditional = statement.as<If>())
        {
            recoverLoopExitBreaks(*conditional->thenBlock);
            recoverLoopExitBreaks(*conditional->elseBlock);
        }
        else if (auto* scope = statement.as<Do>())
            recoverLoopExitBreaks(*scope->block);
        else if (const BlockPtr* body = loopBody(statement))
            recoverLoopExitBreaks(**body);
    }
    for (std::size_t index = 0; index + 1 < block.size(); ++index)
    {
        const Label* label = block[index + 1].as<Label>();
        if (!label)
            continue;
        const BlockPtr* body = loopBody(block[index]);
        if (!body)
            continue;
        const Label copy = *label;
        replaceExitGotosWithBreak(**body, copy);
    }
}

void collectReferencedLabels(const Block& block, std::set<Label>& referenced)
{
    for (const Statement& statement : block)
    {
        if (const auto* jump = statement.as<Goto>())
            referenced.insert(jump->label);
        else if (const auto* conditional = statement.as<If>())
        {
            collectReferencedLabels(*conditional->thenBlock, referenced);
            collectReferencedLabels(*conditional->elseBlock, referenced);
        }
        else if (const auto* scope = statement.as<Do>())
            collectReferencedLabels(*scope->block, referenced);
        else if (const BlockPtr* body = loopBody(statement))
            collectReferencedLabels(**body, referenced);
    }
}

void removeUnreferencedLabels(Block& block, const std::set<Label>& referenced)
{
    for (Statement& statement : block)
    {
        if (auto* conditional = statement.as<If>())
        {
            removeUnreferencedLabels(*conditional->thenBlock, referenced);
            removeUnreferencedLabels(*conditional->elseBlock, referenced);
        }
        else if (auto* scope = statement.as<Do>())
            removeUnreferencedLabels(*scope->block, referenced);
        else if (const BlockPtr* body = loopBody(statement))
            removeUnreferencedLabels(**body, referenced);
    }
    block.erase(std::remove_if(block.begin(), block.end(),
                    [&](const Statement& statement) {
                        const Label* label = statement.as<Label>();
                        return label && !referenced.count(*label);
                    }),
        block.end());
}

bool containsUnstructuredJump(const Block& block, std::size_t begin, std::size_t end)
{
    for (std::size_t i = begin; i < end; ++i)
    {
        const Statement& statement = block[i];
        if (statement.is<Goto>() || statement.is<Label>())
            return true;
        if (const auto* conditional = statement.as<If>())
        {
            if (containsUnstructuredJump(*conditional->thenBlock, 0, conditional->thenBlock->size()) ||
                containsUnstructuredJump(*conditional->elseBlock, 0, conditional->elseBlock->size()))
                return true;
        }
        else if (const auto* scope = statement.as<Do>())
        {
            if (containsUnstructuredJump(*scope->block, 0, scope->block->size()))
                return true;
        }
        else if (const BlockPtr* body = loopBody(statement))
        {
            if (containsUnstructuredJump(**body, 0, (*body)->size()))
                return true;
        }
    }
    return false;
}

bool recoverTerminalBackedgeLoop(Block& block)
{
    if (block.empty())
        return false;
    const Label* label = block.front().as<Label>();
    const Goto* jump = block.back().as<Goto>();
    if (!label || !jump || block.size() < 2)
        return false;
    if (jump->label != *label || containsUnstructuredJump(block, 1, block.size() - 1))
        return false;
    Block statements(std::make_move_iterator(block.begin() + 1), std::make_move_iterator(block.end() - 1));
    block.clear();
    block.push_back(makeWhile(Literal::fromBool(true), std::move(statements)));
    return true;
}

bool containsOuterLoopTransfer(const Block& block, std::size_t begin, std::size_t end)
{
    for (std::size_t i = begin; i < end; ++i)
    {
        const Statement& statement = block[i];
        if (statement.is<Break>() || statement.is<Continue>())
            return true;
        // break and continue inside a nested loop target that nested loop
        if (const auto* conditional = statement.as<If>())
            if (containsOuterLoopTransfer(*conditional->thenBlock, 0, conditional->thenBlock->size()) ||
                containsOuterLoopTransfer(*conditional->elseBlock, 0, conditional->elseBlock->size()))
                return true;
    }
    return false;
}

bool statementMayChangeLocal(const Statement& statement, const RcLocal& local);

bool blockMayChangeLocal(const Block& block, const RcLocal& local)
{
    return std::any_of(block.begin(), block.end(), [&](const Statement& s) { return statementMayChangeLocal(s, local); });
}

bool statementMayChangeLocal(const Statement& statement, const RcLocal& local)
{
    for (const RcLocal* written : valuesWritten(statement))
        if (*written == local)
            return true;
    if (const auto* conditional = statement.as<If>())
        return blockMayChangeLocal(*conditional->thenBlock, local) || blockMayChangeLocal(*conditional->elseBlock, local);
    if (const BlockPtr* body = loopBody(statement))
        return blockMayChangeLocal(**body, local);
    return false;
}

bool rvalueMayInvokeCallback(const RValue& value)
{
    if (value.is<Call>() || value.is<MethodCall>())
        return true;
    if (const auto* select = value.as<Select>(); select && (std::holds_alternative<Call>(*select) || std::holds_alternative<MethodCall>(*select)))
        return true;
    for (const RValue* child : rvalues(value))
        if (rvalueMayInvokeCallback(*child))
            return true;
    return false;
}

bool statementMayInvokeCallback(const Statement& statement);

bool blockMayInvokeCallback(const Block& block)
{
    return std::any_of(block.begin(), block.end(), [](const Statement& s) { return statementMayInvokeCallback(s); });
}

bool statementMayInvokeCallback(const Statement& statement)
{
    if (statement.is<Call>() || statement.is<MethodCall>())
        return true;
    for (const RValue* value : rvalues(statement))
        if (rvalueMayInvokeCallback(*value))
            return true;
    if (const auto* conditional = statement.as<If>())
        return blockMayInvokeCallback(*conditional->thenBlock) || blockMayInvokeCallback(*conditional->elseBlock);
    if (const BlockPtr* body = loopBody(statement))
        return blockMayInvokeCallback(**body);
    return false;
}

bool conditionProvenTrue(const RValue& condition, const Block& statements, std::size_t end)
{
    const Binary* binary = condition.as<Binary>();
    if (!binary || binary->operation != BinaryOperation::Equal)
        return false;
    const RcLocal* local = nullptr;
    const Literal* literal = nullptr;
    if ((local = binary->left->as<RcLocal>()) != nullptr)
        literal = binary->right->as<Literal>();
    else if ((literal = binary->left->as<Literal>()) != nullptr)
        local = binary->right->as<RcLocal>();
    if (!local || !literal)
        return false;
    for (std::size_t i = end; i-- > 0;)
    {
        const Statement& statement = statements[i];
        bool writes = false;
        for (const RcLocal* written : valuesWritten(statement))
            writes |= *written == *local;
        if (writes)
        {
            const Assign* assign = statement.as<Assign>();
            if (!assign || assign->left.size() != 1 || assign->right.size() != 1)
                return false;
            const RcLocal* target = assign->left[0].as<RcLocal>();
            const Literal* value = assign->right[0].as<Literal>();
            return target && *target == *local && value && *value == *literal;
        }
        if (statementMayChangeLocal(statement, *local) || statementMayInvokeCallback(statement))
            return false;
    }
    return false;
}

bool stripGuaranteedLoopExit(Block& block)
{
    if (!block.empty() && block.back().is<Break>())
    {
        block.pop_back();
        return true;
    }
    const If* conditional = block.empty() ? nullptr : block.back().as<If>();
    if (!conditional)
        return false;
    if (!conditional->elseBlock->empty() || !isSingleBreak(*conditional->thenBlock) ||
        !conditionProvenTrue(conditional->condition, block, block.size() - 1))
        return false;
    block.pop_back();
    return true;
}

std::optional<std::vector<Statement>> singleIterationLoopReplacement(const While& loop)
{
    if (!isTrueLiteral(loop.condition))
        return std::nullopt;
    const Block& body = *loop.block;
    std::optional<std::size_t> guardIndex;
    std::optional<RValue> executeSuffixCondition;
    for (std::size_t index = 0; index < body.size(); ++index)
    {
        const If* conditional = body[index].as<If>();
        if (!conditional)
            continue;
        if (isSingleBreak(*conditional->thenBlock) && conditional->elseBlock->empty())
        {
            guardIndex = index;
            executeSuffixCondition = negateCondition(conditional->condition);
            break;
        }
        if (isSingleBreak(*conditional->elseBlock) && conditional->thenBlock->empty())
        {
            guardIndex = index;
            executeSuffixCondition = conditional->condition;
            break;
        }
    }
    if (!guardIndex)
        return std::nullopt;
    if (containsOuterLoopTransfer(body, 0, *guardIndex))
        return std::nullopt;
    Block suffix(body.begin() + static_cast<std::ptrdiff_t>(*guardIndex + 1), body.end());
    if (!stripGuaranteedLoopExit(suffix))
        return std::nullopt;
    if (containsOuterLoopTransfer(suffix, 0, suffix.size()))
        return std::nullopt;
    std::vector<Statement> replacement(body.begin(), body.begin() + static_cast<std::ptrdiff_t>(*guardIndex));
    if (!suffix.empty())
        replacement.push_back(makeIf(std::move(*executeSuffixCondition), std::move(suffix), Block()));
    return replacement;
}

std::size_t flattenSingleIterationLoops(Block& block)
{
    std::size_t changed = 0;
    for (Statement& statement : block)
    {
        if (auto* conditional = statement.as<If>())
            changed += flattenSingleIterationLoops(*conditional->thenBlock) + flattenSingleIterationLoops(*conditional->elseBlock);
        else if (const BlockPtr* body = loopBody(statement))
            changed += flattenSingleIterationLoops(**body);
    }
    std::size_t index = 0;
    while (index < block.size())
    {
        const While* loop = block[index].as<While>();
        std::optional<std::vector<Statement>> replacement = loop ? singleIterationLoopReplacement(*loop) : std::nullopt;
        if (!replacement)
        {
            ++index;
            continue;
        }
        block.erase(block.begin() + static_cast<std::ptrdiff_t>(index));
        block.insert(block.begin() + static_cast<std::ptrdiff_t>(index), std::make_move_iterator(replacement->begin()),
            std::make_move_iterator(replacement->end()));
        ++changed;
    }
    return changed;
}

std::vector<Return> collectRegionTerminalReturns(const cfg::Function& function, const cfg::RecoveryFacts& recovery)
{
    std::vector<Return> returns;
    for (const auto& region : recovery.candidateRegions)
    {
        for (const auto& edge : recovery.edges)
        {
            if (!region.members.count(edge.source) || region.members.count(edge.target))
                continue;
            NodeIndex target = edge.target;
            std::unordered_set<NodeIndex, NodeIndexHash> visited;
            while (function.hasBlock(target) && visited.insert(target).second)
            {
                const Block& block = *function.block(target);
                const Return* found = nullptr;
                for (const Statement& statement : block)
                    if ((found = statement.as<Return>()) != nullptr)
                        break;
                if (found)
                {
                    if (std::find(returns.begin(), returns.end(), *found) == returns.end())
                        returns.push_back(*found);
                    break;
                }
                if (std::any_of(block.begin(), block.end(), [](const Statement& s) { return !s.is<Comment>() && !s.is<Empty>(); }))
                    break;
                const auto next = exactlyOne(function.successorBlocks(target));
                if (!next)
                    break;
                target = *next;
            }
        }
    }
    return returns;
}

std::pair<bool, bool> armReachability(const If& conditional, bool reachable)
{
    if (const Literal* literal = conditional.condition.as<Literal>(); literal && literal->isBoolean())
        return {reachable && literal->boolean, reachable && !literal->boolean};
    return {reachable, reachable};
}

void removeUnreachableReturnCopies(Block& block, const Return& templ, bool reachable, std::size_t& removed)
{
    if (!reachable)
    {
        block.erase(std::remove_if(block.begin(), block.end(),
                        [&](const Statement& statement) {
                            const Return* ret = statement.as<Return>();
                            if (ret && *ret == templ)
                            {
                                ++removed;
                                return true;
                            }
                            return false;
                        }),
            block.end());
    }
    for (Statement& statement : block)
    {
        if (auto* conditional = statement.as<If>())
        {
            const auto [thenReachable, elseReachable] = armReachability(*conditional, reachable);
            removeUnreachableReturnCopies(*conditional->thenBlock, templ, thenReachable, removed);
            removeUnreachableReturnCopies(*conditional->elseBlock, templ, elseReachable, removed);
        }
        else if (const BlockPtr* body = loopBody(statement))
            removeUnreachableReturnCopies(**body, templ, reachable, removed);
    }
}

bool containsReachableReturn(const Block& block, const Return& templ, bool reachable)
{
    for (const Statement& statement : block)
    {
        if (const Return* ret = statement.as<Return>(); reachable && ret && *ret == templ)
            return true;
        if (const auto* conditional = statement.as<If>())
        {
            const auto [thenReachable, elseReachable] = armReachability(*conditional, reachable);
            if (containsReachableReturn(*conditional->thenBlock, templ, thenReachable) ||
                containsReachableReturn(*conditional->elseBlock, templ, elseReachable))
                return true;
        }
        else if (const BlockPtr* body = loopBody(statement))
        {
            if (containsReachableReturn(**body, templ, reachable))
                return true;
        }
    }
    return false;
}

void relocateUnreachableTerminalReturns(Block& block, const std::vector<Return>& templates)
{
    for (const Return& templ : templates)
    {
        std::size_t removed = 0;
        removeUnreachableReturnCopies(block, templ, true, removed);
        if (removed > 0 && !containsReachableReturn(block, templ, true))
            block.push_back(templ);
    }
}

} // namespace

Block lift(cfg::Function function, const cfg::RecoveryFacts& recovery, const std::vector<RcLocal>& externalLocals,
    std::vector<RcLocal>* dispatchCarried)
{
    GraphStructurer structurer(std::move(function), recovery, externalLocals);
    Block result = structurer.structure();
    if (dispatchCarried)
        *dispatchCarried = structurer.dispatchCarried();
    return result;
}

} // namespace medal::restructure
