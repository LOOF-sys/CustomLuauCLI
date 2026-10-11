// Medal's cfg/src/ssa/destruct.rs and destruct/liveness.rs: out-of-SSA
// translation after Boissinot, Darte, Rastello, Dupont de Dinechin and
// Guillon, "Revisiting Out-of-SSA Translation for Correctness, Code Quality,
// and Efficiency" (2008).
//
// Medal walks its "dominator" DFS with the CFG's successors (the Dfs is built
// on the dominator tree but stepped with the function graph), so the indices
// here are a pre-order DFS of the CFG -- which still visits a dominator
// before what it dominates. That is kept.
#include "Ssa.hpp"

#include <algorithm>
#include <memory>
#include <unordered_set>

namespace medal::cfg
{

namespace
{

// ------------------------------------------------------------- liveness

struct LiveSets
{
    std::set<RcLocal> liveIn;
    std::set<RcLocal> liveOut;
};

std::unordered_map<NodeIndex, LiveSets, NodeIndexHash> calculateLiveness(const Function& function)
{
    struct BlockLiveness
    {
        std::set<RcLocal> uses;
        std::set<RcLocal> defs;
        std::set<RcLocal> argOutUses;
        std::set<RcLocal> params;
        LiveSets sets;
    };
    std::unordered_map<NodeIndex, BlockLiveness, NodeIndexHash> blocks;
    for (NodeIndex node : function.blockIndices())
    {
        BlockLiveness& liveness = blocks[node];
        for (const Statement& statement : *function.block(node))
        {
            for (const RcLocal* local : valuesRead(statement))
                liveness.uses.insert(*local);
            for (const RcLocal* local : valuesWritten(statement))
                liveness.defs.insert(*local);
        }
        for (const auto& [pred, edge] : function.edgesToBlock(node))
        {
            for (const auto& argument : edge->arguments)
                blocks[node].params.insert(argument.first);
            for (const auto& argument : edge->arguments)
                for (const RcLocal* local : valuesRead(argument.second))
                    blocks[pred].argOutUses.insert(*local);
        }
    }
    const auto exploreAllPaths = [&](NodeIndex start, const RcLocal& variable) {
        std::vector<NodeIndex> stack{start};
        while (!stack.empty())
        {
            const NodeIndex node = stack.back();
            stack.pop_back();
            BlockLiveness& liveness = blocks[node];
            if (liveness.defs.count(variable) || liveness.sets.liveIn.count(variable))
                continue;
            liveness.sets.liveIn.insert(variable);
            if (liveness.params.count(variable))
                continue;
            for (NodeIndex pred : function.predecessorBlocks(node))
            {
                blocks[pred].sets.liveOut.insert(variable);
                stack.push_back(pred);
            }
        }
    };
    for (NodeIndex node : function.blockIndices())
    {
        std::set<RcLocal> argOutUses = std::move(blocks[node].argOutUses);
        blocks[node].argOutUses.clear();
        for (const RcLocal& variable : argOutUses)
        {
            blocks[node].sets.liveOut.insert(variable);
            exploreAllPaths(node, variable);
        }
        const std::set<RcLocal> uses = blocks[node].uses;
        for (const RcLocal& variable : uses)
            exploreAllPaths(node, variable);
    }
    std::unordered_map<NodeIndex, LiveSets, NodeIndexHash> result;
    for (auto& [node, liveness] : blocks)
        result[node] = std::move(liveness.sets);
    return result;
}

// ------------------------------------------------------------- destructor

// Param(i) orders before every Stat(j), as Medal's derived Ord has it.
struct ParamOrStatIndex
{
    bool stat = false;
    std::size_t index = 0;
    static ParamOrStatIndex Param(std::size_t i) { return {false, i}; }
    static ParamOrStatIndex Stat(std::size_t i) { return {true, i}; }
    friend bool operator<(const ParamOrStatIndex& a, const ParamOrStatIndex& b)
    {
        return std::make_pair(a.stat, a.index) < std::make_pair(b.stat, b.index);
    }
    friend bool operator==(const ParamOrStatIndex& a, const ParamOrStatIndex& b) { return a.stat == b.stat && a.index == b.index; }
};

using ClassKey = std::pair<std::size_t, ParamOrStatIndex>;
using CongruenceClass = std::map<ClassKey, RcLocal>;
using ClassPtr = std::shared_ptr<CongruenceClass>;
using ValueClass = std::set<RcLocal>;
using ValuePtr = std::shared_ptr<ValueClass>;

struct LocalDef
{
    std::size_t dominatorIndex = 0;
    NodeIndex node;
    ParamOrStatIndex statIndex;
};

std::size_t coalescingWorkLimit(std::size_t localCount)
{
    std::size_t n = std::max<std::size_t>(localCount, 1);
    std::size_t logarithm = 0;
    while (n)
    {
        ++logarithm;
        n >>= 1;
    }
    const std::size_t max = std::numeric_limits<std::size_t>::max();
    std::size_t limit = localCount;
    limit = limit > max / logarithm ? max : limit * logarithm;
    limit = limit > max / 8 ? max : limit * 8;
    return limit;
}

class Destructor
{
public:
    Destructor(Function& function, UpvalueGroups upvalueToGroup, std::set<RcLocal> upvaluesIn, std::size_t localCount)
        : function_(function)
        , upvalueToGroup_(std::move(upvalueToGroup))
        , upvaluesIn_(std::move(upvaluesIn))
        , workRemaining_(coalescingWorkLimit(localCount))
    {
    }

    void destruct()
    {
        liftParams();
        sortParams();
        liveness_ = calculateLiveness(function_);
        buildDefUse();
        computeValueInterference();
        coalesceUpvalues();
        coalesceParams();
        coalesceCopies();
        applyLocalMap(function_, buildLocalMap());
        sequentialize();
    }

private:
    bool reserveWork(std::size_t amount)
    {
        if (amount > workRemaining_)
        {
            workRemaining_ = 0;
            return false;
        }
        workRemaining_ -= amount;
        return true;
    }

    const LocalDef& def(const RcLocal& local) const
    {
        const auto it = localDefs_.find(local);
        if (it == localDefs_.end())
            throw DecompileFailure("SSA destruction: a local has no definition");
        return it->second;
    }

    std::vector<NodeIndex> cfgPreOrder() const
    {
        Dfs<CfgGraph> dfs(function_.graph(), *function_.entry());
        return dfs.collect();
    }

    // ---------------------------------------------------- lift params

    bool isForNext(NodeIndex node) const
    {
        const Block* block = function_.block(node);
        if (!block || block->empty())
            return false;
        return block->back().is<GenericForNext>() || block->back().is<NumForNext>();
    }

    void liftParams()
    {
        for (NodeIndex node : function_.blockIndices())
            liftBlockParams(node);
    }

    void liftBlockParams(NodeIndex node)
    {
        std::vector<RcLocal> params;
        {
            const auto incoming = function_.edgesToBlock(node);
            if (!incoming.empty())
                for (const auto& argument : incoming.front().second->arguments)
                    params.push_back(argument.first);
        }
        std::vector<std::pair<RcLocal, RcLocal>> paramOrder;
        std::unordered_map<RcLocal, RcLocal, RcLocalHash> paramMap;
        for (const RcLocal& param : params)
        {
            const RcLocal tempParam = function_.newSyntheticLocal(param);
            if (const RcLocal* group = upvalueToGroup_.find(param))
            {
                const RcLocal groupCopy = *group;
                upvalueToGroup_.getOrInsert(tempParam, groupCopy);
            }
            if (paramMap.emplace(param, tempParam).second)
                paramOrder.emplace_back(param, tempParam);
        }
        if (!paramOrder.empty())
        {
            Assign assign;
            for (const auto& [param, temp] : paramOrder)
            {
                assign.left.emplace_back(param);
                assign.right.emplace_back(temp);
            }
            assign.parallel = true;
            Block& block = *function_.block(node);
            block.insert(block.begin(), Statement(std::move(assign)));
        }

        std::unordered_set<NodeIndex, NodeIndexHash> visited;
        // a snapshot: the edges are rewritten as the walk goes
        const std::vector<NodeIndex> predecessors = function_.predecessorBlocks(node);
        for (NodeIndex pred : predecessors)
        {
            if (!visited.insert(pred).second)
                continue;
            const std::vector<CfgEdgeRef> edges = function_.edges(pred);
            const bool isUnconditional = edges.size() == 1;
            if (isUnconditional && edges[0].weight->branchType != BranchType::Unconditional)
                throw DecompileFailure("a single outgoing edge is not unconditional");
            std::vector<EdgeIndex> edgesToNode;
            for (const CfgEdgeRef& edge : edges)
                if (edge.target == node)
                    edgesToNode.push_back(edge.id);
            for (EdgeIndex edge : edgesToNode)
            {
                std::vector<RcLocal> tempLocals;
                for (const auto& [param, argument] : function_.graph().edgeWeight(edge)->arguments)
                {
                    const RcLocal* local = argument.as<RcLocal>();
                    tempLocals.push_back(function_.newSyntheticLocal(local ? *local : param));
                }
                auto& arguments = function_.graph().edgeWeight(edge)->arguments;
                Assign parallelAssign;
                parallelAssign.parallel = true;
                for (std::size_t i = 0; i < arguments.size(); ++i)
                {
                    auto& [param, argument] = arguments[i];
                    const RcLocal& temp = tempLocals[i];
                    if (const RcLocal* local = argument.as<RcLocal>())
                        if (const RcLocal* group = upvalueToGroup_.find(*local))
                        {
                            const RcLocal groupCopy = *group;
                            upvalueToGroup_.getOrInsert(temp, groupCopy);
                        }
                    parallelAssign.left.emplace_back(temp);
                    parallelAssign.right.push_back(std::exchange(argument, RValue(temp)));
                    param = paramMap.at(param);
                }
                if (parallelAssign.left.empty())
                    continue;
                NodeIndex assignBlock = pred;
                // always a new block after a conditional: it reads better
                if (!isUnconditional)
                {
                    assignBlock = function_.newBlock();
                    if (isForNext(function_.graph().edgeEndpoints(edge)->first))
                        undesirableBlocks_.insert(assignBlock);
                    BlockEdge removed = std::move(*function_.graph().removeEdge(edge));
                    BlockEdge forward(BranchType::Unconditional);
                    forward.arguments = std::move(removed.arguments);
                    std::vector<std::pair<NodeIndex, BlockEdge>> newEdges;
                    newEdges.emplace_back(node, std::move(forward));
                    function_.setEdges(assignBlock, std::move(newEdges));
                    function_.graph().addEdge(pred, assignBlock, BlockEdge(removed.branchType));
                    visited.insert(assignBlock);
                }
                function_.block(assignBlock)->push_back(Statement(std::move(parallelAssign)));
            }
        }
    }

    void sortParams()
    {
        for (const CfgEdgeRef& edge : function_.graph().edgeReferences())
        {
            auto& arguments = function_.graph().edgeWeight(edge.id)->arguments;
            std::stable_sort(arguments.begin(), arguments.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        }
    }

    // ---------------------------------------------------- def/use

    void buildDefUse()
    {
        const NodeIndex entry = *function_.entry();
        const Dominators dominators = simpleFastDominators(function_.graph(), entry);
        for (NodeIndex node : function_.blockIndices())
        {
            std::set<NodeIndex> strict;
            if (auto chain = dominators.strictDominators(node))
                strict.insert(chain->begin(), chain->end());
            dominators_[node] = std::move(strict);
        }

        std::size_t dominatorIndex = 0;
        for (NodeIndex node : cfgPreOrder())
        {
            if (node == entry)
            {
                for (const auto& [source, edge] : function_.edgesToBlock(node))
                {
                    (void)source;
                    if (!edge->arguments.empty())
                        throw DecompileFailure("the entry block has block parameters");
                }
                std::size_t i = 0;
                const auto define = [&](const RcLocal& local) {
                    if (!localDefs_.count(local))
                        localDefs_[local] = LocalDef{dominatorIndex, node, ParamOrStatIndex::Param(i)};
                    ++i;
                };
                for (const RcLocal& local : upvaluesIn_)
                    define(local);
                for (const auto& [upvalue, group] : upvalueToGroup_.entries())
                {
                    define(upvalue);
                    define(group);
                }
                for (const RcLocal& param : function_.parameters)
                    define(param);
            }
            const auto incoming = function_.edgesToBlock(node);
            if (!incoming.empty())
            {
                std::size_t paramIndex = 0;
                for (const auto& argument : incoming.front().second->arguments)
                    localDefs_[argument.first] = LocalDef{dominatorIndex, node, ParamOrStatIndex::Param(paramIndex++)};
            }
            const Block& block = *function_.block(node);
            for (std::size_t statIndex = 0; statIndex < block.size(); ++statIndex)
            {
                for (const RcLocal* local : valuesWritten(block[statIndex]))
                    localDefs_[*local] = LocalDef{dominatorIndex, node, ParamOrStatIndex::Stat(statIndex)};
                for (const RcLocal* local : valuesRead(block[statIndex]))
                    localLastUse_[*local][node] = std::make_pair(dominatorIndex, ParamOrStatIndex::Stat(statIndex));
            }
            ++dominatorIndex;
        }
    }

    // a dominates b? (same as dominates when they share a block)
    bool checkPreDomOrder(const RcLocal& a, const RcLocal& b) const
    {
        const LocalDef& da = def(a);
        const LocalDef& db = def(b);
        return std::make_pair(da.dominatorIndex, da.statIndex) < std::make_pair(db.dominatorIndex, db.statIndex);
    }

    bool dominates(const RcLocal& a, const RcLocal& b) const
    {
        const LocalDef& da = def(a);
        const LocalDef& db = def(b);
        if (da.node == db.node)
            return std::make_pair(da.dominatorIndex, da.statIndex) < std::make_pair(db.dominatorIndex, db.statIndex);
        const auto it = dominators_.find(db.node);
        return it != dominators_.end() && it->second.count(da.node);
    }

    bool intersect(const RcLocal& a, const RcLocal& b) const
    {
        if (a == b || dominates(a, b))
            throw DecompileFailure("SSA destruction: interference check on a dominating pair");
        const LocalDef& da = def(a);
        const LocalDef& db = def(b);
        const LiveSets& liveA = liveness_.at(da.node);
        if (liveA.liveOut.count(b))
            return true;
        if (!liveA.liveIn.count(b) && da.node != db.node)
            return false;
        const auto uses = localLastUse_.find(b);
        if (uses == localLastUse_.end())
            return false;
        const auto use = uses->second.find(da.node);
        if (use == uses->second.end())
            return false;
        return use->second > std::make_pair(da.dominatorIndex, da.statIndex);
    }

    // ---------------------------------------------------- classes

    ClassPtr congruenceClass(const RcLocal& local)
    {
        const auto it = congruenceClasses_.find(local);
        if (it != congruenceClasses_.end())
            return it->second;
        const LocalDef& d = def(local);
        ClassPtr created = std::make_shared<CongruenceClass>();
        (*created)[{d.dominatorIndex, d.statIndex}] = local;
        congruenceClasses_[local] = created;
        return created;
    }

    ValuePtr valueClass(const RcLocal& local)
    {
        const auto it = values_.find(local);
        if (it != values_.end())
            return it->second;
        ValuePtr created = std::make_shared<ValueClass>();
        created->insert(local);
        values_[local] = created;
        return created;
    }

    void computeValueInterference()
    {
        DfsPostOrder<CfgGraph> dfs(function_.graph(), *function_.entry());
        while (auto node = dfs.next())
        {
            const auto incoming = function_.edgesToBlock(*node);
            if (!incoming.empty())
                for (const auto& argument : incoming.front().second->arguments)
                    valueClass(argument.first);
            const Block& block = *function_.block(*node);
            for (const Statement& statement : block)
            {
                const Assign* assign = statement.as<Assign>();
                if (!assign)
                    continue;
                std::vector<std::pair<RcLocal, RcLocal>> pairs;
                for (std::size_t i = 0; i < assign->left.size(); ++i)
                {
                    const RcLocal* left = assign->left[i].as<RcLocal>();
                    if (!left || i >= assign->right.size())
                        continue;
                    if (const RcLocal* right = assign->right[i].as<RcLocal>())
                        pairs.emplace_back(*left, *right);
                }
                for (const auto& [left, right] : pairs)
                {
                    ValuePtr cls = valueClass(right);
                    cls->insert(left);
                    const auto previous = values_.find(left);
                    ValuePtr prev = previous == values_.end() ? nullptr : previous->second;
                    values_[left] = cls;
                    if (prev)
                    {
                        ValueClass taken = std::move(*prev);
                        prev->clear();
                        for (const RcLocal& local : taken)
                            values_[local] = cls;
                        cls->insert(taken.begin(), taken.end());
                    }
                }
            }
        }
    }

    void coalesceUpvalues()
    {
        const auto entries = upvalueToGroup_.entries();
        for (const auto& [upvalue, group] : entries)
        {
            ClassPtr cls = congruenceClass(group);
            const LocalDef& d = def(upvalue);
            (*cls)[{d.dominatorIndex, d.statIndex}] = upvalue;
            congruenceClasses_[upvalue] = cls;
        }
    }

    void coalesceParams()
    {
        for (NodeIndex node : function_.blockIndices())
        {
            for (const CfgEdgeRef& edge : function_.incomingEdges(node))
            {
                auto arguments = std::move(function_.graph().edgeWeight(edge.id)->arguments);
                function_.graph().edgeWeight(edge.id)->arguments.clear();
                for (auto& [param, argument] : arguments)
                {
                    const RcLocal* arg = argument.as<RcLocal>();
                    if (!arg)
                        throw DecompileFailure("SSA destruction: a block argument is not a local");
                    ClassPtr cls = congruenceClass(param);
                    const LocalDef& d = def(*arg);
                    (*cls)[{d.dominatorIndex, d.statIndex}] = *arg;
                    congruenceClasses_[*arg] = cls;
                }
            }
        }
    }

    void coalesceCopiesForBlock(NodeIndex node)
    {
        for (std::size_t statIndex = 0; statIndex < function_.block(node)->size(); ++statIndex)
        {
            const Assign* assign = (*function_.block(node))[statIndex].as<Assign>();
            if (!assign)
                continue;
            std::vector<std::tuple<std::size_t, RcLocal, RcLocal>> copies;
            for (std::size_t i = 0; i < assign->left.size(); ++i)
            {
                const RcLocal* left = assign->left[i].as<RcLocal>();
                if (!left || i >= assign->right.size())
                    continue;
                if (const RcLocal* right = assign->right[i].as<RcLocal>())
                    copies.emplace_back(i, *left, *right);
            }
            std::vector<std::size_t> toRemove;
            for (const auto& [i, left, right] : copies)
            {
                if (upvalueToGroup_.contains(left) || upvalueToGroup_.contains(right))
                    continue;
                if (tryCoalesceCopyByValue(right, left) || tryCoalesceCopyBySharing(right, left))
                    toRemove.push_back(i);
            }
            Assign& mutableAssign = *(*function_.block(node))[statIndex].as<Assign>();
            for (auto it = toRemove.rbegin(); it != toRemove.rend(); ++it)
            {
                mutableAssign.left.erase(mutableAssign.left.begin() + static_cast<std::ptrdiff_t>(*it));
                mutableAssign.right.erase(mutableAssign.right.begin() + static_cast<std::ptrdiff_t>(*it));
            }
            if (mutableAssign.left.empty())
                (*function_.block(node))[statIndex] = Empty{};
        }
        Block& block = *function_.block(node);
        block.erase(std::remove_if(block.begin(), block.end(), [](const Statement& s) { return s.is<Empty>(); }), block.end());
    }

    void coalesceCopies()
    {
        for (NodeIndex node : cfgPreOrder())
            if (undesirableBlocks_.count(node))
                coalesceCopiesForBlock(node);
        for (NodeIndex node : cfgPreOrder())
            coalesceCopiesForBlock(node);
    }

    bool tryCoalesceCopyByValue(const RcLocal& left, const RcLocal& right)
    {
        ClassPtr leftClass = congruenceClass(left);
        ClassPtr rightClass = congruenceClass(right);
        const std::size_t compareCost = std::min(leftClass->size(), rightClass->size());
        if (!reserveWork(compareCost + 1))
            return false;
        if (*leftClass == *rightClass)
            return true;
        if (leftClass->size() == 1 && rightClass->size() == 1)
            return checkInterfereSingle(leftClass, rightClass);
        if (!checkInterfere(leftClass, rightClass))
            return mergeCongruenceClasses(leftClass, rightClass);
        return false;
    }

    bool tryCoalesceCopyBySharing(const RcLocal& localA, const RcLocal& localB)
    {
        ClassPtr classX = congruenceClass(localA);
        ClassPtr classY = congruenceClass(localB);
        ValuePtr values = valueClass(localA);
        const std::size_t valueCount = values->size();
        const auto cached = valueClassMembers_.find(values.get());
        const bool cacheMiss = cached == valueClassMembers_.end();
        if (!reserveWork(valueCount * (cacheMiss ? 2 : 1)))
            return false;
        if (cacheMiss)
            valueClassMembers_[values.get()] = std::vector<RcLocal>(values->begin(), values->end());
        const std::vector<RcLocal> members = valueClassMembers_[values.get()];
        for (std::size_t index = 0; index < valueCount && index < members.size(); ++index)
        {
            const RcLocal localC = members[index];
            if (localC == localB || localC == localA || !checkPreDomOrder(localC, localA) || !intersect(localA, localC))
                continue;
            ClassPtr classZ = congruenceClass(localC);
            if (*classX == *classZ && !(*classX == *classY))
                return true;
            if (!(*classY == *classX) && !(*classY == *classZ) && !(*classX == *classZ) && tryCoalesceCopyByValue(localA, localC))
                return true;
        }
        return false;
    }

    // Medal returns true -- which its caller reads as "coalesced, drop the
    // copy" -- when the pair interferes or the work budget is spent, without
    // merging anything; dropping a copy that was not merged loses a value.
    // Both cases keep the copy here. The path that merges is unchanged.
    bool checkInterfereSingle(const ClassPtr& red, const ClassPtr& blue)
    {
        if (!reserveWork(4))
            return false;
        RcLocal localA = red->begin()->second;
        RcLocal localB = blue->begin()->second;
        if (checkPreDomOrder(localA, localB))
            std::swap(localA, localB);
        if (intersect(localA, localB) && !(*valueClass(localA) == *valueClass(localB)))
            return false;
        equalAncestorIn_[localA] = localB;
        const LocalDef& d = def(localB);
        (*red)[{d.dominatorIndex, d.statIndex}] = localB;
        congruenceClasses_[localB] = red;
        return false;
    }

    bool checkInterfere(const ClassPtr& redPtr, const ClassPtr& bluePtr)
    {
        if (!reserveWork(redPtr->size() + bluePtr->size()))
            return true;
        const std::vector<std::pair<ClassKey, RcLocal>> red(redPtr->begin(), redPtr->end());
        const std::vector<std::pair<ClassKey, RcLocal>> blue(bluePtr->begin(), bluePtr->end());
        std::size_t r = 0;
        std::size_t b = 0;
        std::vector<std::pair<RcLocal, bool>> dom; // (local, is red)
        std::size_t redCount = 0;
        std::size_t blueCount = 0;
        equalAncestorOut_.erase(red.front().second);
        equalAncestorOut_.erase(blue.front().second);
        while (true)
        {
            RcLocal current;
            bool currentRed = false;
            if (b >= blue.size() || (r < red.size() && checkPreDomOrder(red[r].second, blue[b].second)))
            {
                ++redCount;
                current = red[r++].second;
                currentRed = true;
            }
            else
            {
                ++blueCount;
                current = blue[b++].second;
            }
            while (!dom.empty() && !dominates(dom.back().first, current))
            {
                if (dom.back().second)
                    --redCount;
                else
                    --blueCount;
                dom.pop_back();
            }
            if (!dom.empty() && interference(current, dom.back().first, currentRed == dom.back().second))
                return true;
            dom.emplace_back(current, currentRed);
            if ((r < red.size() && blueCount > 0) || (b < blue.size() && redCount > 0) || (r < red.size() && b < blue.size()))
                continue;
            break;
        }
        return false;
    }

    bool interference(const RcLocal& localA, const RcLocal& localBIn, bool sameClass)
    {
        equalAncestorOut_.erase(localA);
        std::optional<RcLocal> localB;
        if (sameClass)
        {
            const auto it = equalAncestorOut_.find(localBIn);
            if (it != equalAncestorOut_.end())
                localB = it->second;
        }
        else
        {
            localB = localBIn;
        }
        if (!localB)
            return false;
        if (dominates(localA, *localB))
            throw DecompileFailure("SSA destruction: interference against a dominated local");
        std::optional<RcLocal> tmp = localB;
        while (tmp)
        {
            if (!reserveWork(1))
                return true;
            if (intersect(localA, *tmp))
                break;
            const auto next = equalAncestorIn_.find(*tmp);
            tmp = next == equalAncestorIn_.end() ? std::nullopt : std::optional<RcLocal>(next->second);
        }
        if (!(*valueClass(localA) == *valueClass(*localB)))
            return tmp.has_value();
        if (tmp)
            equalAncestorOut_[localA] = *tmp;
        else
            equalAncestorOut_.erase(localA);
        return false;
    }

    bool mergeCongruenceClasses(const ClassPtr& classA, const ClassPtr& classB)
    {
        const ClassPtr& target = classA->size() >= classB->size() ? classA : classB;
        const ClassPtr& source = classA->size() >= classB->size() ? classB : classA;
        const std::size_t mergeCost = target->size() + source->size() * 2 + 1;
        if (!reserveWork(mergeCost))
            return false;
        CongruenceClass sourceValues = std::move(*source);
        source->clear();
        for (const auto& [key, local] : sourceValues)
            congruenceClasses_[local] = target;
        // BTreeMap::extend: a key already present takes the source's local
        for (const auto& [key, local] : sourceValues)
            (*target)[key] = local;
        for (const auto& [key, local] : *target)
        {
            const auto in = equalAncestorIn_.find(local);
            const auto out = equalAncestorOut_.find(local);
            std::optional<RcLocal> newIn;
            if (in != equalAncestorIn_.end() && out != equalAncestorOut_.end())
                newIn = checkPreDomOrder(in->second, out->second) ? out->second : in->second;
            else if (in != equalAncestorIn_.end())
                newIn = in->second;
            else if (out != equalAncestorOut_.end())
                newIn = out->second;
            if (newIn)
                equalAncestorIn_[local] = *newIn;
        }
        return true;
    }

    LocalMap buildLocalMap() const
    {
        LocalMap map;
        for (const auto& [local, cls] : congruenceClasses_)
        {
            if (cls->empty())
                continue;
            const RcLocal& representative = cls->begin()->second;
            if (local != representative)
                map[local] = representative;
        }
        return map;
    }

    // ---------------------------------------------------- sequentialize

    void sequentialize()
    {
        for (NodeIndex node : function_.blockIndices())
        {
            std::vector<std::pair<std::size_t, std::vector<Assign>>> replaceMap;
            Block& block = *function_.block(node);
            for (std::size_t statIndex = 0; statIndex < block.size(); ++statIndex)
            {
                Assign* assign = block[statIndex].as<Assign>();
                if (!assign || !assign->parallel)
                    continue;
                if (assign->left.size() == 1)
                {
                    const RcLocal* right = assign->right[0].as<RcLocal>();
                    const RcLocal* left = assign->left[0].as<RcLocal>();
                    if (right && left && *right == *left)
                        replaceMap.emplace_back(statIndex, std::vector<Assign>()); // redundant
                    else
                        assign->parallel = false;
                    continue;
                }
                std::vector<RcLocal> ready;
                std::vector<RcLocal> toDo;
                std::unordered_map<RcLocal, RcLocal, RcLocalHash> loc;
                std::unordered_map<RcLocal, RcLocal, RcLocalHash> pred;
                std::vector<Assign> resultEnd;
                for (std::size_t i = 0; i < assign->left.size(); ++i)
                {
                    const RcLocal& dst = *assign->left[i].as<RcLocal>();
                    if (const RcLocal* src = assign->right[i].as<RcLocal>())
                    {
                        loc[*src] = *src;
                        pred[dst] = *src;
                        toDo.push_back(dst);
                    }
                    else
                    {
                        resultEnd.push_back(Assign({LValue(dst)}, {assign->right[i]}));
                    }
                }
                for (std::size_t i = 0; i < assign->left.size(); ++i)
                {
                    const RcLocal& dst = *assign->left[i].as<RcLocal>();
                    if (!loc.count(dst) && assign->right[i].is<RcLocal>())
                        ready.push_back(dst);
                }
                std::optional<RcLocal> spill;
                std::vector<Assign> result;
                while (!toDo.empty())
                {
                    const RcLocal localB = toDo.back();
                    toDo.pop_back();
                    while (!ready.empty())
                    {
                        const RcLocal readyB = ready.back();
                        ready.pop_back();
                        const RcLocal localA = pred.at(readyB);
                        const RcLocal localC = loc.at(localA);
                        result.push_back(Assign({LValue(readyB)}, {RValue(localC)}));
                        if (localA == localC && pred.count(localA))
                            ready.push_back(localA);
                        loc[localA] = readyB;
                    }
                    if (localB != loc.at(pred.at(localB)))
                    {
                        if (!spill)
                            spill = RcLocal::fresh();
                        result.push_back(Assign({LValue(*spill)}, {RValue(localB)}));
                        loc[localB] = *spill;
                        ready.push_back(localB);
                    }
                }
                for (Assign& tail : resultEnd)
                    result.push_back(std::move(tail));
                replaceMap.emplace_back(statIndex, std::move(result));
            }
            for (auto it = replaceMap.rbegin(); it != replaceMap.rend(); ++it)
            {
                const std::size_t index = it->first;
                block.erase(block.begin() + static_cast<std::ptrdiff_t>(index));
                std::vector<Statement> statements;
                for (Assign& assign : it->second)
                    statements.emplace_back(std::move(assign));
                block.insert(block.begin() + static_cast<std::ptrdiff_t>(index), statements.begin(), statements.end());
            }
        }
    }

    Function& function_;
    UpvalueGroups upvalueToGroup_;
    std::set<RcLocal> upvaluesIn_;
    std::unordered_map<RcLocal, ValuePtr, RcLocalHash> values_;
    std::unordered_map<const ValueClass*, std::vector<RcLocal>> valueClassMembers_;
    std::map<RcLocal, ClassPtr> congruenceClasses_;
    std::unordered_map<RcLocal, RcLocal, RcLocalHash> equalAncestorIn_;
    std::unordered_map<RcLocal, RcLocal, RcLocalHash> equalAncestorOut_;
    std::unordered_map<RcLocal, LocalDef, RcLocalHash> localDefs_;
    std::unordered_map<RcLocal, std::unordered_map<NodeIndex, std::pair<std::size_t, ParamOrStatIndex>, NodeIndexHash>, RcLocalHash> localLastUse_;
    std::unordered_map<NodeIndex, std::set<NodeIndex>, NodeIndexHash> dominators_;
    std::unordered_map<NodeIndex, LiveSets, NodeIndexHash> liveness_;
    std::unordered_set<NodeIndex, NodeIndexHash> undesirableBlocks_;
    std::size_t workRemaining_ = 0;
};

} // namespace

void destructSsa(Function& function, UpvalueGroups upvalueToGroup, std::set<RcLocal> upvaluesIn, std::size_t localCount)
{
    Destructor(function, std::move(upvalueToGroup), std::move(upvaluesIn), localCount).destruct();
}

} // namespace medal::cfg
