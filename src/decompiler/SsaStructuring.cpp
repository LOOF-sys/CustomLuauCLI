// Medal's cfg/src/ssa/structuring.rs: in SSA form, short-circuit sequences
// (`a and b`, `a or b`), boolean and conditional-value assignments, and
// straight-line jumps are folded before the graph is restructured.
#include "Ssa.hpp"

#include <algorithm>

namespace medal::cfg
{

namespace
{

If* lastIf(Block& block)
{
    return block.empty() ? nullptr : block.back().as<If>();
}

const If* lastIf(const Block& block)
{
    return block.empty() ? nullptr : block.back().as<If>();
}

BinaryOperation swapComparator(BinaryOperation op, bool& ok)
{
    ok = true;
    switch (op)
    {
    case BinaryOperation::Equal: return BinaryOperation::Equal;
    case BinaryOperation::NotEqual: return BinaryOperation::NotEqual;
    case BinaryOperation::LessThan: return BinaryOperation::GreaterThan;
    case BinaryOperation::LessThanOrEqual: return BinaryOperation::GreaterThanOrEqual;
    case BinaryOperation::GreaterThan: return BinaryOperation::LessThan;
    case BinaryOperation::GreaterThanOrEqual: return BinaryOperation::LessThanOrEqual;
    default: ok = false; return op;
    }
}

bool simplifyCondition(Function& function, NodeIndex node)
{
    If* stmt = lastIf(*function.block(node));
    if (!stmt)
        return false;
    if (const Unary* unary = stmt->condition.as<Unary>(); unary && unary->operation == UnaryOperation::Not)
    {
        RValue inner = *unary->value;
        stmt->condition = std::move(inner);
        auto edges = *function.conditionalEdges(node);
        function.graph().edgeWeight(edges.first.id)->branchType = BranchType::Else;
        function.graph().edgeWeight(edges.second.id)->branchType = BranchType::Then;
        return true;
    }
    if (const Binary* binary = stmt->condition.as<Binary>(); binary && binary->left->is<Literal>() && !binary->right->is<Literal>())
    {
        bool ok = false;
        const BinaryOperation swapped = swapComparator(binary->operation, ok);
        if (!ok)
            return false;
        stmt->condition = RValue(Binary(*binary->right, *binary->left, swapped));
        return true;
    }
    return false;
}

const Assign* singleAssign(const Block& block)
{
    if (block.size() != 1)
        return nullptr;
    const Assign* assign = block.back().as<Assign>();
    return assign && assign->left.size() == 1 ? assign : nullptr;
}

using ArgMap = std::vector<std::pair<RcLocal, RValue>>;

const RValue* findArg(const ArgMap& args, const RcLocal& param)
{
    for (const auto& [p, a] : args)
        if (p == param)
            return &a;
    return nullptr;
}

struct ConditionalSequencePattern
{
    NodeIndex firstNode;
    NodeIndex secondNode;
    NodeIndex shortCircuit;
    bool assign = false;
    bool inverted = false;
    RValue finalCondition;
};

std::optional<std::pair<RValue, bool>> testSequencePattern(const Function& function, NodeIndex secondConditional, NodeIndex other, const ArgMap& otherArgs)
{
    const std::vector<CfgEdgeRef> successors = function.edges(secondConditional);
    const Block& secondBlock = *function.block(secondConditional);
    const If* secondIf = lastIf(secondBlock);
    if (!secondIf || successors.size() != 2)
        return std::nullopt;
    const CfgEdgeRef* edgeToOther = nullptr;
    std::size_t matches = 0;
    for (const CfgEdgeRef& s : successors)
    {
        if (s.target != other)
            continue;
        bool allKnown = true;
        for (const auto& [p, a] : s.weight->arguments)
            allKnown = allKnown && findArg(otherArgs, p);
        if (!allKnown)
            continue;
        ++matches;
        edgeToOther = &s;
    }
    if (matches != 1)
        return std::nullopt;
    if (secondBlock.size() == 2)
    {
        if (const Assign* assign = secondBlock[0].as<Assign>())
        {
            const LocalRefs written = valuesWritten(*assign);
            if (written.size() == 1 && secondIf->condition == RValue(*written[0]))
            {
                bool valid = otherArgs.empty();
                if (otherArgs.size() == 1 && edgeToOther->weight->arguments.size() == 1)
                    if (const RcLocal* local = edgeToOther->weight->arguments[0].second.as<RcLocal>(); local && *local == *written[0])
                        valid = true;
                if (valid)
                {
                    if (assign->right.size() != 1)
                        throw DecompileFailure("conditional sequence assignment has more than one value");
                    return std::make_pair(assign->right[0], true);
                }
            }
        }
        return std::nullopt;
    }
    if (secondBlock.size() == 1)
    {
        bool same = true;
        for (const auto& [k, v] : edgeToOther->weight->arguments)
        {
            const RValue* known = findArg(otherArgs, k);
            same = same && known && *known == v;
        }
        if (same)
            return std::make_pair(secondIf->condition, false);
    }
    return std::nullopt;
}

std::optional<ConditionalSequencePattern> matchConditionalSequence(const Function& function, NodeIndex node)
{
    const If* stmt = lastIf(*function.block(node));
    if (!stmt)
        return std::nullopt;
    const RValue firstCondition = stmt->condition;
    const auto edges = *function.conditionalEdges(node);
    const CfgEdgeRef& thenEdge = edges.first;
    const CfgEdgeRef& elseEdge = edges.second;
    if (function.predecessorBlocks(thenEdge.target).size() == 1 && thenEdge.weight->arguments.empty())
        if (auto second = testSequencePattern(function, thenEdge.target, elseEdge.target, elseEdge.weight->arguments))
        {
            const auto secondTerminator = *function.conditionalEdges(thenEdge.target);
            ConditionalSequencePattern pattern;
            pattern.firstNode = node;
            pattern.secondNode = thenEdge.target;
            pattern.shortCircuit = elseEdge.target;
            pattern.assign = second->second;
            if (secondTerminator.first.target == elseEdge.target)
            {
                pattern.inverted = true;
                pattern.finalCondition = RValue(Binary(RValue(Unary(firstCondition, UnaryOperation::Not)), second->first, BinaryOperation::Or));
            }
            else
            {
                pattern.finalCondition = RValue(Binary(firstCondition, second->first, BinaryOperation::And));
            }
            return pattern;
        }
    if (function.predecessorBlocks(elseEdge.target).size() == 1 && elseEdge.weight->arguments.empty())
        if (auto second = testSequencePattern(function, elseEdge.target, thenEdge.target, thenEdge.weight->arguments))
        {
            const auto secondTerminator = *function.conditionalEdges(elseEdge.target);
            ConditionalSequencePattern pattern;
            pattern.firstNode = node;
            pattern.secondNode = elseEdge.target;
            pattern.shortCircuit = thenEdge.target;
            pattern.assign = second->second;
            if (thenEdge.target == secondTerminator.first.target)
            {
                pattern.finalCondition = RValue(Binary(firstCondition, second->first, BinaryOperation::Or));
            }
            else
            {
                pattern.inverted = true;
                pattern.finalCondition = RValue(Binary(RValue(Unary(firstCondition, UnaryOperation::Not)), second->first, BinaryOperation::And));
            }
            return pattern;
        }
    return std::nullopt;
}

std::optional<RValue> tryMakeConditionalValue(RValue condition, RValue thenValue, RValue elseValue, bool allowConditionalExpressions)
{
    const Literal* thenLiteral = thenValue.as<Literal>();
    const Literal* elseLiteral = elseValue.as<Literal>();
    if (thenLiteral && elseLiteral && thenLiteral->kind == Literal::Kind::Boolean && elseLiteral->kind == Literal::Kind::Boolean
        && thenLiteral->boolean != elseLiteral->boolean)
    {
        RValue negated(Unary(std::move(condition), UnaryOperation::Not));
        if (thenLiteral->boolean)
            return RValue(Unary(std::move(negated), UnaryOperation::Not));
        return negated;
    }
    if (elseValue == condition && !hasSideEffects(condition))
        return reduce(RValue(Binary(std::move(condition), std::move(thenValue), BinaryOperation::And)));
    if (thenValue == condition && !hasSideEffects(condition))
        return reduce(RValue(Binary(std::move(condition), std::move(elseValue), BinaryOperation::Or)));
    if (!allowConditionalExpressions)
        return std::nullopt;
    return RValue(Conditional(std::move(condition), std::move(thenValue), std::move(elseValue)));
}

std::optional<RValue> makeBoolConditional(Function& function, NodeIndex node, RValue thenValue, RValue elseValue, bool allow)
{
    RValue condition = lastIf(*function.block(node))->condition;
    return tryMakeConditionalValue(std::move(condition), std::move(thenValue), std::move(elseValue), allow);
}

void setFirstArgument(Function& function, EdgeIndex edge, const RcLocal& value)
{
    auto& arguments = function.graph().edgeWeight(edge)->arguments;
    if (arguments.empty())
        throw DecompileFailure("a conditional assignment edge has no argument");
    arguments[0].second = RValue(value);
}

void finishBoolConditional(Function& function, NodeIndex node, const RcLocal& resLocal, RValue result)
{
    Block& block = *function.block(node);
    lastIf(block)->condition = RValue(resLocal);
    const std::size_t pos = block.size() - 1;
    block.insert(block.begin() + static_cast<std::ptrdiff_t>(pos), Statement(Assign({LValue(resLocal)}, {std::move(result)})));
}

} // namespace

// `before -> skip -> after` becomes `before -> after`, for each argument-less
// edge from before to skip.
bool skipOverNode(Function& function, NodeIndex beforeNode, EdgeIndex skipToAfter)
{
    const auto endpoints = *function.graph().edgeEndpoints(skipToAfter);
    const NodeIndex skipNode = endpoints.first;
    const NodeIndex afterNode = endpoints.second;
    const auto skipArgs = function.graph().edgeWeight(skipToAfter)->arguments;
    bool didStructure = false;
    std::vector<EdgeIndex> edges;
    for (const CfgEdgeRef& edge : function.graph().edgesDirected(beforeNode, Direction::Outgoing))
        if (edge.target == skipNode)
            edges.push_back(edge.id);
    for (EdgeIndex edge : edges)
    {
        auto newArguments = function.graph().edgeWeight(edge)->arguments;
        newArguments.insert(newArguments.end(), skipArgs.begin(), skipArgs.end());
        // every edge into a block passes the same parameters
        bool sameParams = newArguments.size() == skipArgs.size();
        for (std::size_t i = 0; sameParams && i < newArguments.size(); ++i)
            sameParams = newArguments[i].first == skipArgs[i].first;
        if (!sameParams)
            continue;
        BlockEdge removed = std::move(*function.graph().removeEdge(edge));
        removed.arguments = std::move(newArguments);
        function.graph().addEdge(beforeNode, afterNode, std::move(removed));
        didStructure = true;
    }
    return didStructure;
}

bool tryRemoveUnnecessaryCondition(Function& function, NodeIndex node)
{
    const Block& block = *function.block(node);
    if (block.empty() || !block.back().is<If>())
        return false;
    const auto edges = function.conditionalEdges(node);
    if (!edges || edges->first.target != edges->second.target)
        return false;
    const auto& thenArgs = edges->first.weight->arguments;
    const auto& elseArgs = edges->second.weight->arguments;
    if (thenArgs.size() != elseArgs.size())
        return false;
    for (std::size_t i = 0; i < thenArgs.size(); ++i)
        if (thenArgs[i].first != elseArgs[i].first || !(thenArgs[i].second == elseArgs[i].second))
            return false;
    const NodeIndex target = edges->first.target;
    Block& mutableBlock = *function.block(node);
    RValue condition = std::move(mutableBlock.back().as<If>()->condition);
    mutableBlock.pop_back();
    if (const Call* call = condition.as<Call>())
        mutableBlock.push_back(Statement(*call));
    else if (const MethodCall* methodCall = condition.as<MethodCall>())
        mutableBlock.push_back(Statement(*methodCall));
    else if (hasSideEffects(condition))
    {
        Assign assign({LValue(RcLocal::fresh())}, {std::move(condition)});
        assign.prefix = true;
        mutableBlock.push_back(Statement(std::move(assign)));
    }
    auto removed = function.removeEdges(node);
    BlockEdge edge(BranchType::Unconditional);
    edge.arguments = std::move(removed.front().second.arguments);
    std::vector<std::pair<NodeIndex, BlockEdge>> newEdges;
    newEdges.emplace_back(target, std::move(edge));
    function.setEdges(node, std::move(newEdges));
    return true;
}

namespace
{

struct Triangle
{
    RcLocal param;
    RValue assigned;
    RValue other;
};

std::optional<Triangle> matchTriangle(const Function& function, NodeIndex assigner, NodeIndex next, const ArgMap& nextArgs)
{
    const auto edgeToNext = function.unconditionalEdge(assigner);
    if (!edgeToNext || edgeToNext->target != next)
        return std::nullopt;
    for (const auto& [p, a] : edgeToNext->weight->arguments)
        if (!findArg(nextArgs, p))
            return std::nullopt;
    const Assign* assign = singleAssign(*function.block(assigner));
    if (!assign || assign->left.size() != 1 || assign->right.size() != 1)
        return std::nullopt;
    const RcLocal* assignedLocal = assign->left[0].as<RcLocal>();
    if (!assignedLocal || nextArgs.size() != 1 || edgeToNext->weight->arguments.size() != 1)
        return std::nullopt;
    const auto& [param, argument] = edgeToNext->weight->arguments[0];
    const RcLocal* arg = argument.as<RcLocal>();
    if (!arg || *arg != *assignedLocal)
        return std::nullopt;
    return Triangle{param, assign->right[0], *findArg(nextArgs, param)};
}

bool structureBoolConditional(Function& function, NodeIndex node, bool allow)
{
    if (!lastIf(*function.block(node)))
        return false;
    const auto edges = *function.conditionalEdges(node);
    const CfgEdgeRef thenEdge = edges.first;
    const CfgEdgeRef elseEdge = edges.second;

    if (thenEdge.target == elseEdge.target)
    {
        std::vector<std::tuple<RcLocal, RValue, RValue>> shared;
        for (const auto& [p, a] : thenEdge.weight->arguments)
            if (const RValue* other = findArg(elseEdge.weight->arguments, p))
                shared.emplace_back(p, a, *other);
        if (shared.size() != 1)
            return false;
        auto [resLocal, thenValue, elseValue] = shared[0];
        auto result = makeBoolConditional(function, node, thenValue, elseValue, allow);
        if (!result)
            return false;
        setFirstArgument(function, thenEdge.id, resLocal);
        setFirstArgument(function, elseEdge.id, resLocal);
        finishBoolConditional(function, node, resLocal, std::move(*result));
        return true;
    }

    if (thenEdge.weight->arguments.empty() && function.predecessorBlocks(thenEdge.target).size() == 1)
        if (auto triangle = matchTriangle(function, thenEdge.target, elseEdge.target, elseEdge.weight->arguments))
        {
            const NodeIndex thenBlock = thenEdge.target;
            const EdgeIndex thenOut = function.unconditionalEdge(thenBlock)->id;
            const EdgeIndex elseId = elseEdge.id;
            auto result = makeBoolConditional(function, node, triangle->assigned, triangle->other, allow);
            if (!result)
                return false;
            setFirstArgument(function, thenOut, triangle->param);
            setFirstArgument(function, elseId, triangle->param);
            skipOverNode(function, node, thenOut);
            if (function.predecessorBlocks(thenBlock).empty())
                function.removeBlock(thenBlock);
            finishBoolConditional(function, node, triangle->param, std::move(*result));
            return true;
        }

    if (elseEdge.weight->arguments.empty() && function.predecessorBlocks(elseEdge.target).size() == 1)
        if (auto triangle = matchTriangle(function, elseEdge.target, thenEdge.target, thenEdge.weight->arguments))
        {
            const NodeIndex elseBlock = elseEdge.target;
            const EdgeIndex thenId = thenEdge.id;
            const EdgeIndex elseOut = function.unconditionalEdge(elseBlock)->id;
            auto result = makeBoolConditional(function, node, triangle->other, triangle->assigned, allow);
            if (!result)
                return false;
            setFirstArgument(function, thenId, triangle->param);
            setFirstArgument(function, elseOut, triangle->param);
            skipOverNode(function, node, elseOut);
            if (function.predecessorBlocks(elseBlock).empty())
                function.removeBlock(elseBlock);
            finishBoolConditional(function, node, triangle->param, std::move(*result));
            return true;
        }

    {
        const NodeIndex thenTarget = thenEdge.target;
        const NodeIndex elseTarget = elseEdge.target;
        const auto thenSuccessors = function.successorBlocks(thenTarget);
        const auto elseSuccessors = function.successorBlocks(elseTarget);
        const Assign* thenAssign = singleAssign(*function.block(thenTarget));
        const Assign* elseAssign = singleAssign(*function.block(elseTarget));
        if (function.predecessorBlocks(thenTarget).size() == 1 && thenSuccessors.size() == 1 && function.predecessorBlocks(elseTarget).size() == 1
            && elseSuccessors.size() == 1 && thenSuccessors[0] == elseSuccessors[0] && thenAssign && thenAssign->right.size() == 1 && elseAssign
            && elseAssign->right.size() == 1 && thenEdge.weight->arguments.size() == 1 && elseEdge.weight->arguments.size() == 1)
        {
            const auto& [thenParam, thenArgValue] = thenEdge.weight->arguments[0];
            const auto& [elseParam, elseArgValue] = elseEdge.weight->arguments[0];
            const RcLocal* thenArg = thenArgValue.as<RcLocal>();
            const RcLocal* elseArg = elseArgValue.as<RcLocal>();
            const RcLocal* thenLeft = thenAssign->left[0].as<RcLocal>();
            const RcLocal* elseLeft = elseAssign->left[0].as<RcLocal>();
            if (thenArg && elseArg && thenParam == elseParam && thenLeft && *thenLeft == *thenArg && elseLeft && *elseLeft == *elseArg)
            {
                const RcLocal resLocal = thenParam;
                const RValue thenValue = thenAssign->right[0];
                const RValue elseValue = elseAssign->right[0];
                const EdgeIndex thenOut = function.unconditionalEdge(thenTarget)->id;
                const EdgeIndex elseOut = function.unconditionalEdge(elseTarget)->id;
                auto result = makeBoolConditional(function, node, thenValue, elseValue, allow);
                if (!result)
                    return false;
                setFirstArgument(function, thenOut, resLocal);
                setFirstArgument(function, elseOut, resLocal);
                skipOverNode(function, node, thenOut);
                if (function.predecessorBlocks(thenTarget).empty())
                    function.removeBlock(thenTarget);
                skipOverNode(function, node, elseOut);
                if (function.predecessorBlocks(elseTarget).empty())
                    function.removeBlock(elseTarget);
                finishBoolConditional(function, node, resLocal, std::move(*result));
                return true;
            }
        }
    }

    {
        const NodeIndex thenTarget = thenEdge.target;
        const NodeIndex elseTarget = elseEdge.target;
        if (function.predecessorBlocks(thenTarget).size() != 1 || function.predecessorBlocks(elseTarget).size() != 1)
            return false;
        if (!function.successorBlocks(thenTarget).empty() || !function.successorBlocks(elseTarget).empty())
            return false;
        const Block& thenBlock = *function.block(thenTarget);
        const Block& elseBlock = *function.block(elseTarget);
        if (thenBlock.size() != 1 || elseBlock.size() != 1)
            return false;
        const Return* thenReturn = thenBlock[0].as<Return>();
        const Return* elseReturn = elseBlock[0].as<Return>();
        if (!thenReturn || !elseReturn || thenReturn->values.size() != 1 || elseReturn->values.size() != 1)
            return false;
        // a returned call or `...` yields every result; nested in an
        // expression it would keep only the first
        if (thenReturn->values[0].isOpenMultiValue() || elseReturn->values[0].isOpenMultiValue())
            return false;
        const RValue thenValue = thenReturn->values[0];
        const RValue elseValue = elseReturn->values[0];
        auto result = makeBoolConditional(function, node, thenValue, elseValue, allow);
        if (!result)
            return false;
        function.removeBlock(thenTarget);
        function.removeBlock(elseTarget);
        Block& block = *function.block(node);
        block.pop_back();
        block.push_back(Statement(Return{{std::move(*result)}}));
        return true;
    }
}

bool structureConditionalsInner(Function& function, bool allowConditionalExpressions)
{
    bool didStructure = false;
    DfsPostOrder<CfgGraph> dfs(function.graph(), *function.entry());
    while (auto next = dfs.next())
    {
        const NodeIndex node = *next;
        if (!function.hasBlock(node))
            continue;
        if (simplifyCondition(function, node))
            didStructure = true;
        if (structureBoolConditional(function, node, allowConditionalExpressions))
            didStructure = true;

        if (auto pattern = matchConditionalSequence(function, node); pattern && function.entry() != pattern->secondNode)
        {
            std::vector<CfgEdgeRef> secondToSc;
            for (const CfgEdgeRef& edge : function.edges(pattern->secondNode))
                if (edge.target == pattern->shortCircuit)
                    secondToSc.push_back(edge);
            if (secondToSc.size() != 1)
                throw DecompileFailure("conditional sequence: the second block does not reach the short circuit once");
            const auto secondToScArgs = secondToSc[0].weight->arguments;
            std::vector<CfgEdgeRef> firstToSc;
            for (const CfgEdgeRef& edge : function.edges(pattern->firstNode))
                if (edge.target == pattern->shortCircuit)
                    firstToSc.push_back(edge);
            if (firstToSc.size() != 1)
                throw DecompileFailure("conditional sequence: the first block does not reach the short circuit once");
            for (auto& argument : function.graph().edgeWeight(firstToSc[0].id)->arguments)
                for (const auto& replacement : secondToScArgs)
                    if (replacement.first == argument.first)
                    {
                        argument = replacement;
                        break;
                    }

            const auto secondTerminator = *function.conditionalEdges(pattern->secondNode);
            const EdgeIndex otherEdge = secondTerminator.first.target == pattern->shortCircuit ? secondTerminator.second.id : secondTerminator.first.id;
            if (!skipOverNode(function, pattern->firstNode, otherEdge))
                throw DecompileFailure("conditional sequence: could not skip the second block");

            Block removedBlock = std::move(*function.removeBlock(pattern->secondNode));
            if (pattern->assign)
                removedBlock.front().as<Assign>()->right = {reduce(pattern->finalCondition)};
            else
                lastIf(removedBlock)->condition = reduceCondition(pattern->finalCondition);
            if (pattern->inverted)
            {
                If* removedIf = lastIf(removedBlock);
                removedIf->condition = reduceCondition(RValue(Unary(removedIf->condition, UnaryOperation::Not)));
            }
            Block& firstBlock = *function.block(pattern->firstNode);
            firstBlock.pop_back();
            for (Statement& statement : removedBlock)
                firstBlock.push_back(std::move(statement));
            didStructure = true;
        }

        didStructure = tryRemoveUnnecessaryCondition(function, node) || didStructure;
    }
    return didStructure;
}

bool isForNextBlock(const Function& function, NodeIndex node)
{
    const Block* block = function.block(node);
    if (!block || block->empty())
        return false;
    return block->front().is<GenericForNext>() || block->front().is<NumForNext>();
}

} // namespace

bool structureConditionals(Function& function)
{
    return structureConditionalsInner(function, true);
}

bool structureJumps(Function& function, const Dominators& dominators)
{
    bool didStructure = false;
    for (NodeIndex node : function.blockIndices())
    {
        // a block removed earlier in this loop
        if (!function.hasBlock(node))
            continue;
        const auto jump = function.unconditionalEdge(node);
        if (!jump)
            continue;
        const NodeIndex jumpTarget = jump->target;
        if (jumpTarget == node || isForNextBlock(function, jumpTarget))
            continue;
        const EdgeIndex jumpEdge = jump->id;
        if (function.block(node)->empty())
        {
            bool remove = true;
            for (NodeIndex pred : function.predecessorBlocks(node))
            {
                const bool skipped = skipOverNode(function, pred, jumpEdge);
                const bool removed = tryRemoveUnnecessaryCondition(function, pred);
                const bool did = skipped || removed;
                if (did)
                    didStructure = true;
                remove = remove && did;
            }
            if (remove && function.entry() != node)
            {
                function.removeBlock(node);
                continue;
            }
        }
        bool dominated = false;
        if (auto chain = dominators.dominators(jumpTarget))
            dominated = std::find(chain->begin(), chain->end(), node) != chain->end();
        const BlockEdge* jumpWeight = function.graph().edgeWeight(jumpEdge);
        if (jumpWeight && function.predecessorBlocks(jumpTarget).size() == 1 && dominated && jumpWeight->arguments.empty())
        {
            auto edges = function.removeEdges(jumpTarget);
            Block body = std::move(*function.removeBlock(jumpTarget));
            if (function.entry() == jumpTarget)
                function.setEntry(node);
            Block& block = *function.block(node);
            for (Statement& statement : body)
                block.push_back(std::move(statement));
            function.setEdges(node, std::move(edges));
            didStructure = true;
        }
    }
    return didStructure;
}

} // namespace medal::cfg
