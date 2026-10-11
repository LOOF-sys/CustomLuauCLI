// Medal's cfg/src/ssa/construct.rs, param_dependency_graph.rs and
// upvalues.rs: SSA construction after Braun et al., "Simple and Efficient
// Construction of Static Single Assignment Form".
#include "Ssa.hpp"

#include <algorithm>
#include <deque>
#include <unordered_set>

namespace medal::cfg
{

namespace
{

// ------------------------------------------------- param dependency graph

// A parameter depends on the parameters its arguments read. Medal builds this
// on a non-stable DiGraph and keeps node indices in a map, which a removal
// there silently invalidates; a stable graph keeps them valid.
struct ParamDependencyGraph
{
    StableDiGraph<RcLocal, int> graph;
    std::unordered_map<RcLocal, NodeIndex, RcLocalHash> localToNode;

    ParamDependencyGraph(const Function& function, NodeIndex node)
    {
        std::size_t edgeIndex = 0;
        for (const auto& [source, edge] : function.edgesToBlock(node))
        {
            (void)source;
            if (edgeIndex == 0)
                for (const auto& argument : edge->arguments)
                    addNode(argument.first);
            for (const auto& [param, arg] : edge->arguments)
            {
                for (const RcLocal* read : valuesRead(arg))
                {
                    const auto defining = localToNode.find(*read);
                    if (defining == localToNode.end())
                        continue;
                    const auto paramNode = localToNode.find(param);
                    if (paramNode == localToNode.end())
                        continue;
                    if (paramNode->second != defining->second)
                        graph.addEdge(paramNode->second, defining->second, 0);
                }
            }
            ++edgeIndex;
        }
    }

    NodeIndex addNode(const RcLocal& local)
    {
        const NodeIndex index = graph.addNode(local);
        localToNode[local] = index;
        return index;
    }

    void removeNode(NodeIndex index)
    {
        if (auto local = graph.removeNode(index))
            localToNode.erase(*local);
    }
};

void applyLocalMapToValuesReferenced(Statement& statement, const LocalMap& localMap)
{
    for (RcLocal* value : valuesWrittenMut(statement))
        if (localMap.count(*value))
            *value = resolveLocalMap(localMap, *value);
    for (RcLocal* value : valuesReadMut(statement))
        if (localMap.count(*value))
            *value = resolveLocalMap(localMap, *value);
}

void applyLocalMapToValuesReferenced(RValue& value, const LocalMap& localMap)
{
    for (RcLocal* local : valuesReadMut(value))
        if (localMap.count(*local))
            *local = resolveLocalMap(localMap, *local);
}

// ------------------------------------------------- upvalue openness

using OpenSite = std::pair<NodeIndex, std::size_t>;
using EpochId = std::size_t;
using OpenState = std::map<RcLocal, EpochId>;

struct SiteKey
{
    RcLocal local;
    NodeIndex node;
    std::size_t statement;
    friend bool operator<(const SiteKey& a, const SiteKey& b)
    {
        return std::make_tuple(a.local, a.node, a.statement) < std::make_tuple(b.local, b.node, b.statement);
    }
};
using SiteEpochs = std::map<SiteKey, EpochId>;

class UpvalueAnalysisError : public DecompileFailure
{
public:
    using DecompileFailure::DecompileFailure;
};

struct EpochForest
{
    std::vector<EpochId> parents;
    std::vector<OpenSite> sites;

    EpochId create(OpenSite site)
    {
        const EpochId id = parents.size();
        parents.push_back(id);
        sites.push_back(site);
        return id;
    }

    EpochId find(EpochId id)
    {
        EpochId root = id;
        while (parents[root] != root)
            root = parents[root];
        EpochId current = id;
        while (current != root)
        {
            const EpochId parent = parents[current];
            parents[current] = root;
            current = parent;
        }
        return root;
    }

    EpochId unite(EpochId left, EpochId right)
    {
        left = find(left);
        right = find(right);
        if (left == right)
            return left;
        const OpenSite leftSite = sites[left];
        const OpenSite rightSite = sites[right];
        const auto leftKey = std::make_tuple(leftSite.first.index(), leftSite.second, left);
        const auto rightKey = std::make_tuple(rightSite.first.index(), rightSite.second, right);
        const EpochId canonical = leftKey <= rightKey ? left : right;
        const EpochId other = canonical == left ? right : left;
        parents[other] = canonical;
        return canonical;
    }

    OpenSite site(EpochId id) { return sites[find(id)]; }
};

struct OpenRanges
{
    struct Range
    {
        std::size_t start;
        std::size_t end; // inclusive
        OpenSite site;
    };
    std::vector<Range> ranges;

    void push(std::size_t start, std::size_t end, OpenSite site) { ranges.push_back({start, end, site}); }

    void closeFrom(std::size_t statement)
    {
        if (ranges.empty())
            return;
        Range& range = ranges.back();
        if (!(range.start <= statement && statement <= range.end))
            return;
        if (range.start < statement)
            range.end = statement - 1;
        else
            ranges.pop_back();
    }

    std::optional<OpenSite> get(std::size_t statement) const
    {
        for (const Range& range : ranges)
            if (range.start <= statement && statement <= range.end)
                return range.site;
        return std::nullopt;
    }
};

using OldLocals = std::unordered_map<RcLocal, RcLocal, RcLocalHash>;

const RcLocal& originalLocal(const OldLocals& oldLocals, const RcLocal& local)
{
    const auto it = oldLocals.find(local);
    return it == oldLocals.end() ? local : it->second;
}

template<class F>
void forEachReferenceCapture(const Statement& statement, const OldLocals& oldLocals, F&& operation)
{
    const Assign* assign = statement.as<Assign>();
    if (!assign)
        return;
    for (const RValue& value : assign->right)
        if (const Closure* closure = value.as<Closure>())
            for (const Upvalue& upvalue : closure->upvalues)
                if (upvalue.kind == Upvalue::Kind::Ref)
                {
                    const auto it = oldLocals.find(upvalue.local);
                    if (it == oldLocals.end())
                        throw DecompileFailure("captured local has no pre-SSA identity");
                    operation(it->second);
                }
}

bool statesEqual(const OpenState& left, const OpenState& right, EpochForest& epochs)
{
    if (left.size() != right.size())
        return false;
    for (const auto& [local, leftEpoch] : left)
    {
        const auto it = right.find(local);
        if (it == right.end() || epochs.find(leftEpoch) != epochs.find(it->second))
            return false;
    }
    return true;
}

OpenState mergePredecessors(const Function& function, NodeIndex node, const std::unordered_map<NodeIndex, OpenState, NodeIndexHash>& exitStates,
    EpochForest& epochs)
{
    std::vector<NodeIndex> predecessors = function.predecessorBlocks(node);
    std::sort(predecessors.begin(), predecessors.end());
    OpenState incoming;
    for (NodeIndex predecessor : predecessors)
    {
        const auto state = exitStates.find(predecessor);
        if (state == exitStates.end())
            continue;
        for (const auto& [local, epoch] : state->second)
        {
            const EpochId canonical = epochs.find(epoch);
            const auto existing = incoming.find(local);
            if (existing != incoming.end())
                existing->second = epochs.unite(existing->second, canonical);
            else
                incoming.emplace(local, canonical);
        }
    }
    return incoming;
}

void transferBlock(const Function& function, NodeIndex node, const OldLocals& oldLocals, const SiteEpochs& siteEpochs, EpochForest& epochs,
    OpenState& state)
{
    const Block& block = *function.block(node);
    for (std::size_t statement = 0; statement < block.size(); ++statement)
    {
        forEachReferenceCapture(block[statement], oldLocals, [&](const RcLocal& local) {
            const EpochId siteEpoch = siteEpochs.at(SiteKey{local, node, statement});
            const auto active = state.find(local);
            state[local] = active == state.end() ? siteEpoch : epochs.unite(active->second, siteEpoch);
        });
        if (const Close* close = block[statement].as<Close>())
            for (const RcLocal& local : close->locals)
                state.erase(originalLocal(oldLocals, local));
    }
}

bool nodeDominatesCached(const Function& function, NodeIndex dominator, NodeIndex target, std::map<std::pair<NodeIndex, NodeIndex>, bool>& cache)
{
    if (dominator == target)
        return true;
    const auto cached = cache.find({dominator, target});
    if (cached != cache.end())
        return cached->second;
    const NodeIndex entry = *function.entry();
    std::vector<NodeIndex> worklist;
    std::unordered_set<NodeIndex, NodeIndexHash> visited{dominator};
    if (visited.insert(entry).second)
        worklist.push_back(entry);
    bool bypasses = false;
    while (!worklist.empty())
    {
        const NodeIndex node = worklist.back();
        worklist.pop_back();
        if (node == target)
        {
            bypasses = true;
            break;
        }
        for (NodeIndex successor : function.successorBlocks(node))
            if (visited.insert(successor).second)
                worklist.push_back(successor);
    }
    cache[{dominator, target}] = !bypasses;
    return !bypasses;
}

bool opennessIsUnobservableAfterMerge(const Function& function, NodeIndex start, const OldLocals& oldLocals, const RcLocal& local)
{
    std::deque<NodeIndex> worklist{start};
    std::unordered_set<NodeIndex, NodeIndexHash> visited;
    while (!worklist.empty())
    {
        const NodeIndex node = worklist.front();
        worklist.pop_front();
        if (!visited.insert(node).second)
            continue;
        bool closed = false;
        for (const Statement& statement : *function.block(node))
        {
            if (const Close* close = statement.as<Close>())
            {
                for (const RcLocal& closedLocal : close->locals)
                    closed = closed || originalLocal(oldLocals, closedLocal) == local;
                if (closed)
                    break;
            }
            bool capturesLocal = false;
            forEachReferenceCapture(statement, oldLocals, [&](const RcLocal& captured) { capturesLocal = capturesLocal || captured == local; });
            bool writesLocal = false;
            for (const RcLocal* value : valuesWritten(statement))
            {
                const auto original = oldLocals.find(*value);
                writesLocal = writesLocal || *value == local || (original != oldLocals.end() && original->second == local);
            }
            if (capturesLocal || writesLocal)
                return false;
        }
        if (!closed)
            for (NodeIndex successor : function.successorBlocks(node))
                worklist.push_back(successor);
    }
    return true;
}

constexpr std::uint8_t kEpochLive = 1;
constexpr std::uint8_t kEpochDetached = 2;

enum class EpochStatus
{
    Unseen,
    Open,
    Closed,
    Ambiguous,
};

EpochStatus epochStatus(const OpenState* state, const RcLocal& local, EpochId trackedEpoch, std::uint8_t flags, EpochForest& epochs)
{
    std::optional<EpochId> active;
    if (state)
        if (const auto it = state->find(local); it != state->end())
            active = epochs.find(it->second);
    if (active)
    {
        if (*active == trackedEpoch)
            return (flags & kEpochDetached) ? EpochStatus::Ambiguous : EpochStatus::Open;
        if (flags & kEpochDetached)
            return EpochStatus::Unseen;
        if (flags & kEpochLive)
            return EpochStatus::Ambiguous;
        return EpochStatus::Unseen;
    }
    if (flags & kEpochDetached)
        return EpochStatus::Closed;
    if (flags & kEpochLive)
        return EpochStatus::Ambiguous;
    return EpochStatus::Unseen;
}

std::vector<std::uint8_t> epochDetachment(const Function& function, const std::vector<NodeIndex>& nodes, const OldLocals& oldLocals,
    const SiteEpochs& siteEpochs, EpochForest& epochs, const RcLocal& trackedLocal, EpochId trackedEpoch)
{
    std::vector<std::uint8_t> exitFlags(function.graph().nodeBound(), 0);
    std::deque<NodeIndex> worklist(nodes.begin(), nodes.end());
    std::unordered_set<NodeIndex, NodeIndexHash> queued(nodes.begin(), nodes.end());
    while (!worklist.empty())
    {
        const NodeIndex node = worklist.front();
        worklist.pop_front();
        queued.erase(node);
        std::uint8_t flags = 0;
        for (NodeIndex predecessor : function.predecessorBlocks(node))
            if (predecessor.index() < exitFlags.size())
                flags |= exitFlags[predecessor.index()];
        const Block& block = *function.block(node);
        for (std::size_t statementIndex = 0; statementIndex < block.size(); ++statementIndex)
        {
            std::optional<std::pair<bool, bool>> captureEffect;
            forEachReferenceCapture(block[statementIndex], oldLocals, [&](const RcLocal& local) {
                if (local == trackedLocal)
                {
                    const EpochId siteEpoch = siteEpochs.at(SiteKey{local, node, statementIndex});
                    captureEffect = std::make_pair(epochs.find(siteEpoch) == trackedEpoch, OpenSite{node, statementIndex} == epochs.site(trackedEpoch));
                }
            });
            if (captureEffect)
            {
                const auto [opensTracked, canonicalSite] = *captureEffect;
                if (!opensTracked)
                    flags = 0;
                else if (canonicalSite)
                    flags = kEpochLive;
                else
                    flags = static_cast<std::uint8_t>((flags & kEpochDetached) | kEpochLive);
            }
            if (const Close* close = block[statementIndex].as<Close>())
            {
                bool closesTracked = false;
                for (const RcLocal& local : close->locals)
                    closesTracked = closesTracked || originalLocal(oldLocals, local) == trackedLocal;
                if (closesTracked)
                {
                    if (flags & kEpochLive)
                        flags |= kEpochDetached;
                    flags &= static_cast<std::uint8_t>(~kEpochLive);
                }
            }
        }
        if (exitFlags[node.index()] != flags)
        {
            exitFlags[node.index()] = flags;
            for (NodeIndex successor : function.successorBlocks(node))
                if (queued.insert(successor).second)
                    worklist.push_back(successor);
        }
    }
    return exitFlags;
}

void validateLocalMergeOpenness(const Function& function, const std::vector<NodeIndex>& nodes,
    const std::unordered_map<NodeIndex, OpenState, NodeIndexHash>& exitStates, const OldLocals& oldLocals, const SiteEpochs& siteEpochs,
    EpochForest& epochs, const RcLocal& local)
{
    std::map<EpochId, std::vector<std::uint8_t>> detached;
    std::map<std::pair<NodeIndex, NodeIndex>, bool> dominance;
    for (NodeIndex node : nodes)
    {
        std::size_t predecessorCount = 0;
        std::size_t openCount = 0;
        std::optional<EpochId> firstEpoch;
        bool distinctEpoch = false;
        std::vector<EpochId> openEpochs;
        for (NodeIndex predecessor : function.predecessorBlocks(node))
        {
            const auto state = exitStates.find(predecessor);
            if (state == exitStates.end())
                continue;
            ++predecessorCount;
            const auto epoch = state->second.find(local);
            if (epoch == state->second.end())
                continue;
            ++openCount;
            const EpochId canonical = epochs.find(epoch->second);
            if (firstEpoch)
                distinctEpoch = distinctEpoch || *firstEpoch != epoch->second;
            else
                firstEpoch = epoch->second;
            if (std::find(openEpochs.begin(), openEpochs.end(), canonical) == openEpochs.end())
                openEpochs.push_back(canonical);
        }
        if (predecessorCount <= 1 || openCount == 0 || (openCount == predecessorCount && !distinctEpoch))
            continue;
        if (opennessIsUnobservableAfterMerge(function, node, oldLocals, local))
            continue;
        for (EpochId epoch : openEpochs)
        {
            if (!detached.count(epoch))
                detached[epoch] = epochDetachment(function, nodes, oldLocals, siteEpochs, epochs, local, epoch);
            const std::vector<std::uint8_t>& flags = detached[epoch];
            bool hasOpen = false;
            bool hasClosed = false;
            for (NodeIndex predecessor : function.predecessorBlocks(node))
            {
                const std::uint8_t predecessorFlags = predecessor.index() < flags.size() ? flags[predecessor.index()] : 0;
                const auto state = exitStates.find(predecessor);
                const OpenState* statePtr = state == exitStates.end() ? nullptr : &state->second;
                EpochStatus status = epochStatus(statePtr, local, epoch, predecessorFlags, epochs);
                if (status == EpochStatus::Closed || status == EpochStatus::Ambiguous)
                {
                    const NodeIndex captureSite = epochs.site(epoch).first;
                    if (!nodeDominatesCached(function, captureSite, predecessor, dominance))
                    {
                        if (status == EpochStatus::Closed)
                            status = EpochStatus::Unseen;
                        else if (statePtr)
                            if (const auto active = statePtr->find(local); active != statePtr->end() && epochs.find(active->second) == epoch)
                                status = EpochStatus::Open;
                    }
                }
                switch (status)
                {
                case EpochStatus::Open: hasOpen = true; break;
                case EpochStatus::Closed: hasClosed = true; break;
                case EpochStatus::Ambiguous:
                    hasOpen = true;
                    hasClosed = true;
                    break;
                case EpochStatus::Unseen: break;
                }
            }
            if (hasOpen && hasClosed)
                throw UpvalueAnalysisError("path-dependent upvalue openness at control-flow merge block " + std::to_string(node.index()));
        }
    }
}

void validateMergeOpenness(const Function& function, const std::vector<NodeIndex>& nodes,
    const std::unordered_map<NodeIndex, OpenState, NodeIndexHash>& exitStates, const OldLocals& oldLocals, const SiteEpochs& siteEpochs,
    EpochForest& epochs)
{
    std::set<RcLocal> validated;
    for (NodeIndex node : nodes)
    {
        struct Presence
        {
            std::size_t count = 0;
            EpochId firstEpoch = 0;
            bool distinct = false;
        };
        std::map<RcLocal, Presence> presence;
        std::size_t predecessorCount = 0;
        for (NodeIndex predecessor : function.predecessorBlocks(node))
        {
            const auto state = exitStates.find(predecessor);
            if (state == exitStates.end())
                continue;
            ++predecessorCount;
            for (const auto& [local, epoch] : state->second)
            {
                auto [entry, inserted] = presence.try_emplace(local, Presence{0, epoch, false});
                ++entry->second.count;
                entry->second.distinct = entry->second.distinct || entry->second.firstEpoch != epoch;
                (void)inserted;
            }
        }
        if (predecessorCount <= 1)
            continue;
        for (const auto& [local, entry] : presence)
        {
            if (entry.count == predecessorCount && !entry.distinct)
                continue;
            if (validated.insert(local).second)
                validateLocalMergeOpenness(function, nodes, exitStates, oldLocals, siteEpochs, epochs, local);
        }
    }
}

class UpvaluesOpen
{
public:
    UpvaluesOpen(const Function& function, const OldLocals& oldLocals)
    {
        if (!function.entry())
            throw UpvalueAnalysisError("function has no control-flow entry");
        Dfs<CfgGraph> dfs(function.graph(), *function.entry());
        std::vector<NodeIndex> nodes = dfs.collect();
        std::sort(nodes.begin(), nodes.end());

        EpochForest epochs;
        SiteEpochs siteEpochs;
        for (NodeIndex node : nodes)
        {
            const Block& block = *function.block(node);
            for (std::size_t statement = 0; statement < block.size(); ++statement)
                forEachReferenceCapture(block[statement], oldLocals, [&](const RcLocal& local) {
                    const SiteKey key{local, node, statement};
                    if (!siteEpochs.count(key))
                        siteEpochs[key] = epochs.create({node, statement});
                });
        }

        std::unordered_map<NodeIndex, OpenState, NodeIndexHash> entryStates;
        std::unordered_map<NodeIndex, OpenState, NodeIndexHash> exitStates;
        std::deque<NodeIndex> worklist(nodes.begin(), nodes.end());
        std::unordered_set<NodeIndex, NodeIndexHash> queued(nodes.begin(), nodes.end());
        while (!worklist.empty())
        {
            const NodeIndex node = worklist.front();
            worklist.pop_front();
            queued.erase(node);
            OpenState incoming = mergePredecessors(function, node, exitStates, epochs);
            OpenState outgoing = incoming;
            transferBlock(function, node, oldLocals, siteEpochs, epochs, outgoing);
            const auto previousEntry = entryStates.find(node);
            const bool inputChanged = previousEntry == entryStates.end() || !statesEqual(previousEntry->second, incoming, epochs);
            const auto previousExit = exitStates.find(node);
            const bool outputChanged = previousExit == exitStates.end() || !statesEqual(previousExit->second, outgoing, epochs);
            if (inputChanged)
                entryStates[node] = std::move(incoming);
            if (outputChanged)
            {
                exitStates[node] = std::move(outgoing);
                std::vector<NodeIndex> successors = function.successorBlocks(node);
                std::sort(successors.begin(), successors.end());
                for (NodeIndex successor : successors)
                    if (queued.insert(successor).second)
                        worklist.push_back(successor);
            }
        }

        validateMergeOpenness(function, nodes, exitStates, oldLocals, siteEpochs, epochs);

        for (NodeIndex node : nodes)
        {
            const Block& block = *function.block(node);
            const std::size_t end = block.empty() ? 0 : block.size() - 1;
            OpenState state;
            if (const auto entry = entryStates.find(node); entry != entryStates.end())
                state = entry->second;
            std::map<RcLocal, OpenRanges> blockOpened;
            for (const auto& [local, epoch] : state)
                blockOpened[local].push(0, end, epochs.site(epoch));
            for (std::size_t statement = 0; statement < block.size(); ++statement)
            {
                forEachReferenceCapture(block[statement], oldLocals, [&](const RcLocal& local) {
                    const EpochId siteEpoch = siteEpochs.at(SiteKey{local, node, statement});
                    const auto active = state.find(local);
                    if (active != state.end())
                        active->second = epochs.unite(active->second, siteEpoch);
                    else
                    {
                        state.emplace(local, siteEpoch);
                        blockOpened[local].push(statement, end, epochs.site(siteEpoch));
                    }
                });
                if (const Close* close = block[statement].as<Close>())
                    for (const RcLocal& closed : close->locals)
                    {
                        const RcLocal& local = originalLocal(oldLocals, closed);
                        state.erase(local);
                        if (const auto ranges = blockOpened.find(local); ranges != blockOpened.end())
                            ranges->second.closeFrom(statement);
                    }
            }
            open_[node] = std::move(blockOpened);
        }
    }

    std::optional<OpenSite> openingLocation(NodeIndex node, const RcLocal& local, std::size_t statement) const
    {
        const auto block = open_.find(node);
        if (block == open_.end())
            return std::nullopt;
        const auto ranges = block->second.find(local);
        if (ranges == block->second.end())
            return std::nullopt;
        return ranges->second.get(statement);
    }

private:
    std::unordered_map<NodeIndex, std::map<RcLocal, OpenRanges>, NodeIndexHash> open_;
};

// ------------------------------------------------- the constructor

class SsaConstructor
{
public:
    SsaConstructor(Function& function, std::vector<NodeIndex> dfs, const std::vector<RcLocal>& upvaluesIn)
        : function_(function)
        , dfs_(std::move(dfs))
    {
        for (const RcLocal& upvalue : upvaluesIn)
            newUpvaluesIn_.getOrInsert(upvalue);
    }

    SsaConstruction construct()
    {
        const NodeIndex entry = *function_.entry();
        std::vector<NodeIndex> visitedNodes;
        for (std::size_t i = 0; i < dfs_.size(); ++i)
        {
            const NodeIndex node = dfs_[i];
            visitedNodes.push_back(node);
            for (std::size_t statementIndex = 0; statementIndex < function_.block(node)->size(); ++statementIndex)
            {
                Statement& statement = (*function_.block(node))[statementIndex];
                const Assign* assign = statement.as<Assign>();
                if (assign && assign->left.size() == 1 && assign->right.size() == 1 && assign->left[0].is<RcLocal>() && assign->right[0].is<Closure>())
                {
                    const RcLocal local = *assign->left[0].as<RcLocal>();
                    const RcLocal newLocal = function_.newSsaDefinition(local, node, statementIndex);
                    defineNew(newLocal, local, node);
                    *(*function_.block(node))[statementIndex].as<Assign>()->left[0].as<RcLocal>() = newLocal;
                    // read after, for recursive closures
                    read(node, statementIndex);
                }
                else
                {
                    std::vector<RcLocal> written;
                    for (const RcLocal* local : valuesWritten(statement))
                        written.push_back(*local);
                    read(node, statementIndex);
                    for (std::size_t localIndex = 0; localIndex < written.size(); ++localIndex)
                    {
                        const RcLocal newLocal = function_.newSsaDefinition(written[localIndex], node, statementIndex);
                        defineNew(newLocal, written[localIndex], node);
                        *valuesWrittenMut((*function_.block(node))[statementIndex])[localIndex] = newLocal;
                    }
                }
            }
            filledBlocks_.insert(node);

            for (NodeIndex visited : visitedNodes)
            {
                if (visited == entry || sealedBlocks_.count(visited))
                    continue;
                bool allFilled = true;
                for (NodeIndex predecessor : function_.predecessorBlocks(visited))
                    allFilled = allFilled && filledBlocks_.count(predecessor);
                if (!allFilled)
                    continue;
                const auto incomplete = incompleteParams_.find(visited);
                if (incomplete != incompleteParams_.end())
                {
                    std::map<RcLocal, RcLocal> params = std::move(incomplete->second);
                    incompleteParams_.erase(incomplete);
                    for (const auto& [local, paramLocal] : params)
                        if (!newUpvaluesIn_.contains(local))
                            addParamArgs(visited, local, paramLocal);
                }
                sealedBlocks_.insert(visited);
            }
        }

        if (const auto entryParams = incompleteParams_.find(entry); entryParams != incompleteParams_.end())
        {
            std::map<RcLocal, RcLocal> params = std::move(entryParams->second);
            incompleteParams_.erase(entryParams);
            for (RcLocal& param : function_.parameters)
            {
                const auto it = params.find(param);
                if (it != params.end())
                {
                    RcLocal replacement = it->second;
                    params.erase(it);
                    param = replacement;
                }
                else
                {
                    param = RcLocal::fresh();
                }
            }
        }
        if (!incompleteParams_.empty())
            throw DecompileFailure("SSA construction left incomplete block parameters");

        applyLocalMap(function_, std::exchange(localMap_, {}));
        markUpvalues();
        propagateCopies();
        renameUpvaluesPassed();
        applyLocalMap(function_, std::exchange(localMap_, {}));

        removeUnnecessaryParams(function_, localMap_);

        for (const auto& [derived, original] : oldLocals_)
        {
            if (original.name() && isValidIdentifier(*original.name()) && !derived.name())
                derived.name() = original.name();
        }

        std::map<RcLocal, std::set<std::string>> coalescedNames;
        for (const auto& [source, target] : localMap_)
        {
            const RcLocal resolved = resolveLocalMap(localMap_, target);
            if (source.name() && isValidIdentifier(*source.name()))
                coalescedNames[resolved].insert(*source.name());
        }
        for (auto& [target, names] : coalescedNames)
        {
            if (target.name() && isValidIdentifier(*target.name()))
                names.insert(*target.name());
            if (names.size() == 1)
                target.name() = *names.begin();
            else
                target.name().reset();
        }

        renameUpvaluesPassed();
        applyLocalMap(function_, std::exchange(localMap_, {}));

        SsaConstruction result;
        result.localCount = localCount_;
        for (auto& [local, definitions] : allDefinitions_)
            result.localGroups.push_back(std::move(definitions));
        for (auto& [local, members] : newUpvaluesIn_.entries())
            result.upvalueInGroups.emplace_back(local, std::move(members));
        for (auto& [local, sites] : upvaluesPassed_)
            for (auto& [site, members] : sites)
                result.upvaluePassedGroups.push_back(std::move(members));
        return result;
    }

private:
    void defineNew(const RcLocal& newLocal, const RcLocal& local, NodeIndex node)
    {
        oldLocals_[newLocal] = local;
        if (std::set<RcLocal>* upvalues = newUpvaluesIn_.find(local))
            upvalues->insert(newLocal);
        ++localCount_;
        writeLocal(node, local, newLocal);
    }

    void writeLocal(NodeIndex node, const RcLocal& local, const RcLocal& newLocal)
    {
        allDefinitions_[local].insert(newLocal);
        currentDefinition_[local][node] = newLocal;
    }

    RcLocal addParamArgs(NodeIndex node, const RcLocal& local, const RcLocal& paramLocal)
    {
        std::vector<std::pair<NodeIndex, EdgeIndex>> incoming;
        for (const CfgEdgeRef& edge : function_.incomingEdges(node))
            incoming.emplace_back(edge.source, edge.id);
        for (const auto& [source, edgeId] : incoming)
        {
            const RcLocal argumentLocal = findLocal(source, local);
            function_.graph().edgeWeight(edgeId)->arguments.emplace_back(paramLocal, RValue(argumentLocal));
        }
        return paramLocal;
    }

    RcLocal newParamLocal(const RcLocal& local)
    {
        const RcLocal paramLocal = function_.newMergeLocal(local);
        oldLocals_[paramLocal] = local;
        if (std::set<RcLocal>* upvalues = newUpvaluesIn_.find(local))
            upvalues->insert(paramLocal);
        ++localCount_;
        return paramLocal;
    }

    RcLocal findLocal(NodeIndex node, const RcLocal& local)
    {
        RcLocal result;
        const auto definitions = currentDefinition_.find(local);
        if (definitions != currentDefinition_.end() && definitions->second.count(node))
        {
            result = definitions->second.at(node);
        }
        else if (!sealedBlocks_.count(node))
        {
            result = newParamLocal(local);
            incompleteParams_[node][local] = result;
        }
        else
        {
            const std::vector<NodeIndex> predecessors = function_.predecessorBlocks(node);
            if (predecessors.size() == 1)
            {
                result = findLocal(predecessors[0], local);
            }
            else
            {
                result = newParamLocal(local);
                writeLocal(node, local, result);
                addParamArgs(node, local, result);
            }
        }
        writeLocal(node, local, result);
        return result;
    }

    void read(NodeIndex node, std::size_t statementIndex)
    {
        Statement& statement = (*function_.block(node))[statementIndex];
        std::vector<RcLocal> readLocals;
        for (const RcLocal* local : valuesRead(statement))
            readLocals.push_back(*local);
        std::unordered_map<RcLocal, RcLocal, RcLocalHash> map;
        for (const RcLocal& local : readLocals)
            map[local] = findLocal(node, local);
        LocalRefsMut refs = valuesReadMut((*function_.block(node))[statementIndex]);
        for (std::size_t i = 0; i < readLocals.size() && i < refs.size(); ++i)
            *refs[i] = map[readLocals[i]];
    }

    void propagateCopies()
    {
        for (NodeIndex node : function_.blockIndices())
        {
            Block& block = *function_.block(node);
            for (std::size_t index = 0; index < block.size(); ++index)
            {
                const Assign* assign = block[index].as<Assign>();
                if (!assign || assign->left.size() != 1 || assign->right.size() != 1)
                    continue;
                const RcLocal* from = assign->left[0].as<RcLocal>();
                if (!from)
                    continue;
                const RcLocal& fromOld = oldLocals_.at(*from);
                if (newUpvaluesIn_.contains(fromOld) || upvaluesPassed_.count(fromOld))
                    continue;
                const RcLocal* toPtr = assign->right[0].as<RcLocal>();
                if (!toPtr)
                    continue;
                const RcLocal to = resolveLocalMap(localMap_, *toPtr);
                const RcLocal& toOld = oldLocals_.at(to);
                if (newUpvaluesIn_.contains(toOld) || upvaluesPassed_.count(toOld))
                    continue;
                localMap_[*from] = to;
                block[index] = Empty{};
            }
            block.erase(std::remove_if(block.begin(), block.end(), [](const Statement& s) { return s.is<Empty>(); }), block.end());
        }
    }

    void renameUpvaluesPassed()
    {
        if (localMap_.empty())
            return;
        for (auto& [local, sites] : upvaluesPassed_)
            for (auto& [site, members] : sites)
            {
                std::set<RcLocal> renamed;
                for (const RcLocal& member : members)
                    renamed.insert(resolveLocalMap(localMap_, member));
                members = std::move(renamed);
            }
    }

    void markUpvalues()
    {
        const UpvaluesOpen upvaluesOpen(function_, oldLocals_);
        for (NodeIndex node : dfs_)
        {
            Block& block = *function_.block(node);
            for (std::size_t statementIndex = 0; statementIndex < block.size(); ++statementIndex)
            {
                std::vector<RcLocal> allValues;
                for (const RcLocal* value : values(block[statementIndex]))
                    allValues.push_back(*value);
                for (const RcLocal& value : allValues)
                {
                    const RcLocal& oldLocal = oldLocals_.at(value);
                    if (auto opening = upvaluesOpen.openingLocation(node, oldLocal, statementIndex))
                    {
                        if (newUpvaluesIn_.contains(oldLocal))
                            continue;
                        upvaluesPassed_[oldLocal][*opening].insert(value);
                    }
                }
            }
            block.erase(std::remove_if(block.begin(), block.end(), [](const Statement& s) { return s.is<Close>(); }), block.end());
        }
    }

    Function& function_;
    std::vector<NodeIndex> dfs_;
    std::unordered_map<NodeIndex, std::map<RcLocal, RcLocal>, NodeIndexHash> incompleteParams_;
    std::unordered_set<NodeIndex, NodeIndexHash> filledBlocks_;
    std::unordered_set<NodeIndex, NodeIndexHash> sealedBlocks_;
    std::unordered_map<RcLocal, std::unordered_map<NodeIndex, RcLocal, NodeIndexHash>, RcLocalHash> currentDefinition_;
    std::map<RcLocal, std::set<RcLocal>> allDefinitions_;
    OldLocals oldLocals_;
    std::size_t localCount_ = 0;
    LocalMap localMap_;
    LocalIndexMap<std::set<RcLocal>> newUpvaluesIn_;
    std::map<RcLocal, std::map<OpenSite, std::set<RcLocal>>> upvaluesPassed_;
};

} // namespace

RcLocal resolveLocalMap(const LocalMap& localMap, const RcLocal& local)
{
    auto it = localMap.find(local);
    if (it == localMap.end())
        return local;
    const RcLocal* target = &it->second;
    // a chain of renames ends at a local the map does not rename
    for (std::size_t guard = 0; guard <= localMap.size(); ++guard)
    {
        const auto next = localMap.find(*target);
        if (next == localMap.end())
            return *target;
        target = &next->second;
    }
    throw DecompileFailure("cyclic local rename");
}

bool removeUnnecessaryParams(Function& function, LocalMap& localMap)
{
    bool changed = false;
    for (NodeIndex node : function.blockIndices())
    {
        ParamDependencyGraph dependencyGraph(function, node);
        std::map<RcLocal, RcLocal> removableParams;
        std::vector<CfgEdgeRef> edges = function.incomingEdges(node);
        if (!edges.empty())
        {
            std::vector<RcLocal> params;
            for (const auto& argument : edges[0].weight->arguments)
                params.push_back(argument.first);
            std::set<RcLocal> paramsToRemove;
            for (std::size_t index = 0; index < params.size(); ++index)
            {
                bool allLocals = true;
                std::set<RcLocal> argSet;
                for (const CfgEdgeRef& edge : edges)
                {
                    if (index >= edge.weight->arguments.size())
                    {
                        allLocals = false;
                        break;
                    }
                    const RValue& argument = edge.weight->arguments[index].second;
                    const RcLocal* local = argument.as<RcLocal>();
                    if (!local)
                    {
                        allLocals = false;
                        break;
                    }
                    argSet.insert(*local);
                }
                if (!allLocals || argSet.size() != 1)
                    continue;
                const RcLocal param = resolveLocalMap(localMap, params[index]);
                const RcLocal arg = resolveLocalMap(localMap, *argSet.begin());
                if (arg != param)
                {
                    // y = phi(x, x, ..., x)
                    removableParams[param] = arg;
                }
                else if (const auto paramNode = dependencyGraph.localToNode.find(param); paramNode != dependencyGraph.localToNode.end())
                {
                    // x = phi(x, x, ..., x)
                    dependencyGraph.removeNode(paramNode->second);
                }
                paramsToRemove.insert(param);
            }
            if (!paramsToRemove.empty())
            {
                for (const CfgEdgeRef& edge : edges)
                {
                    auto& arguments = function.graph().edgeWeight(edge.id)->arguments;
                    arguments.erase(std::remove_if(arguments.begin(), arguments.end(),
                                        [&](const std::pair<RcLocal, RValue>& argument) {
                                            return paramsToRemove.count(resolveLocalMap(localMap, argument.first)) != 0;
                                        }),
                        arguments.end());
                }
                changed = true;
            }
        }

        std::vector<std::pair<RcLocal, RcLocal>> degreeZero;
        for (const auto& [param, arg] : removableParams)
        {
            const auto paramNode = dependencyGraph.localToNode.find(param);
            if (paramNode == dependencyGraph.localToNode.end() || dependencyGraph.graph.neighbors(paramNode->second).empty())
                degreeZero.emplace_back(param, arg);
        }
        while (!degreeZero.empty())
        {
            auto [param, arg] = degreeZero.back();
            degreeZero.pop_back();
            const auto paramNode = dependencyGraph.localToNode.find(param);
            if (paramNode != dependencyGraph.localToNode.end())
            {
                const NodeIndex paramIndex = paramNode->second;
                for (NodeIndex predecessor : dependencyGraph.graph.neighborsDirected(paramIndex, Direction::Incoming))
                {
                    if (dependencyGraph.graph.neighbors(predecessor).size() == 1)
                    {
                        const RcLocal paramPred = *dependencyGraph.graph.nodeWeight(predecessor);
                        const auto predArg = removableParams.find(paramPred);
                        if (predArg != removableParams.end())
                            degreeZero.emplace_back(paramPred, predArg->second);
                    }
                }
                dependencyGraph.removeNode(paramIndex);
            }
            localMap[param] = resolveLocalMap(localMap, arg);
            changed = true;
        }
    }
    return changed;
}

void applyLocalMapToUpvalueGroups(UpvalueGroups& upvalueToGroup, const LocalMap& localMap)
{
    if (localMap.empty() || upvalueToGroup.empty())
        return;
    UpvalueGroups renamed;
    for (const auto& [upvalue, group] : upvalueToGroup.entries())
        renamed.getOrInsert(resolveLocalMap(localMap, upvalue), group);
    upvalueToGroup = std::move(renamed);
}

void applyLocalMap(Function& function, const LocalMap& localMap)
{
    if (localMap.empty())
        return;
    for (RcLocal& param : function.parameters)
        if (localMap.count(param))
            param = resolveLocalMap(localMap, param);
    for (NodeIndex node : function.blockIndices())
    {
        for (Statement& statement : *function.block(node))
            applyLocalMapToValuesReferenced(statement, localMap);
        for (const CfgEdgeRef& edge : function.edges(node))
            for (auto& [param, argument] : function.graph().edgeWeight(edge.id)->arguments)
            {
                if (localMap.count(param))
                    param = resolveLocalMap(localMap, param);
                applyLocalMapToValuesReferenced(argument, localMap);
            }
    }
}

SsaConstruction constructSsa(Function& function, const std::vector<RcLocal>& upvaluesIn)
{
    if (!function.entry())
        throw DecompileFailure("function has no entry block");
    if (!function.predecessorBlocks(*function.entry()).empty())
        throw DecompileFailure("the entry block has predecessors");
    Dfs<CfgGraph> walk(function.graph(), *function.entry());
    std::vector<NodeIndex> dfs = walk.collect();
    std::unordered_set<NodeIndex, NodeIndexHash> reachable(dfs.begin(), dfs.end());
    // remove all nodes that will never execute
    for (NodeIndex node : function.blockIndices())
        if (!reachable.count(node))
            function.removeBlock(node);
    SsaConstructor constructor(function, std::move(dfs), upvaluesIn);
    return constructor.construct();
}

} // namespace medal::cfg
