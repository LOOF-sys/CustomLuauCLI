// A port of the parts of petgraph Medal uses: StableDiGraph (indices stay
// valid across removals, freed slots are reused most-recent-first, a node's
// edges iterate newest first), Dfs, DfsPostOrder, the simple_fast dominator
// algorithm and kosaraju_scc. The iteration orders match petgraph's, because
// Medal's passes visit blocks in whatever order the graph yields them.
#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace medal
{

struct NodeIndex
{
    std::uint32_t value = std::numeric_limits<std::uint32_t>::max();
    NodeIndex() = default;
    explicit NodeIndex(std::size_t v)
        : value(static_cast<std::uint32_t>(v))
    {
    }
    std::size_t index() const { return value; }
    static NodeIndex end() { return NodeIndex(); }
    bool isEnd() const { return value == std::numeric_limits<std::uint32_t>::max(); }
    friend bool operator==(NodeIndex a, NodeIndex b) { return a.value == b.value; }
    friend bool operator!=(NodeIndex a, NodeIndex b) { return a.value != b.value; }
    friend bool operator<(NodeIndex a, NodeIndex b) { return a.value < b.value; }
    friend bool operator>(NodeIndex a, NodeIndex b) { return a.value > b.value; }
    friend bool operator<=(NodeIndex a, NodeIndex b) { return a.value <= b.value; }
    friend bool operator>=(NodeIndex a, NodeIndex b) { return a.value >= b.value; }
};

struct EdgeIndex
{
    std::uint32_t value = std::numeric_limits<std::uint32_t>::max();
    EdgeIndex() = default;
    explicit EdgeIndex(std::size_t v)
        : value(static_cast<std::uint32_t>(v))
    {
    }
    std::size_t index() const { return value; }
    static EdgeIndex end() { return EdgeIndex(); }
    bool isEnd() const { return value == std::numeric_limits<std::uint32_t>::max(); }
    friend bool operator==(EdgeIndex a, EdgeIndex b) { return a.value == b.value; }
    friend bool operator!=(EdgeIndex a, EdgeIndex b) { return a.value != b.value; }
    friend bool operator<(EdgeIndex a, EdgeIndex b) { return a.value < b.value; }
};

struct NodeIndexHash
{
    std::size_t operator()(NodeIndex n) const noexcept { return std::hash<std::uint32_t>()(n.value); }
};
struct EdgeIndexHash
{
    std::size_t operator()(EdgeIndex e) const noexcept { return std::hash<std::uint32_t>()(e.value); }
};

enum class Direction
{
    Outgoing = 0,
    Incoming = 1,
};

template<class N, class E>
class StableDiGraph
{
public:
    struct EdgeRef
    {
        EdgeIndex id;
        NodeIndex source;
        NodeIndex target;
        const E* weight;
    };

    NodeIndex addNode(N weight)
    {
        if (!freeNode_.isEnd())
        {
            const NodeIndex index = freeNode_;
            Node& slot = nodes_[index.index()];
            slot.weight = std::move(weight);
            const std::uint32_t previous = slot.next[1].value;
            const std::uint32_t next = slot.next[0].value;
            slot.next[0] = EdgeIndex::end();
            slot.next[1] = EdgeIndex::end();
            if (previous != std::numeric_limits<std::uint32_t>::max())
                nodes_[previous].next[0] = EdgeIndex(next);
            if (next != std::numeric_limits<std::uint32_t>::max())
                nodes_[next].next[1] = EdgeIndex(previous);
            if (freeNode_ == index)
                freeNode_ = NodeIndex(next);
            ++nodeCount_;
            return index;
        }
        Node node;
        node.weight = std::move(weight);
        nodes_.push_back(std::move(node));
        ++nodeCount_;
        return NodeIndex(nodes_.size() - 1);
    }

    std::optional<N> removeNode(NodeIndex a)
    {
        if (a.index() >= nodes_.size() || !nodes_[a.index()].weight)
            return std::nullopt;
        std::optional<N> weight = std::move(nodes_[a.index()].weight);
        nodes_[a.index()].weight.reset();
        for (int k = 0; k < 2; ++k)
        {
            while (true)
            {
                const EdgeIndex next = nodes_[a.index()].next[k];
                if (next.isEnd())
                    break;
                removeEdge(next);
            }
        }
        Node& slot = nodes_[a.index()];
        slot.next[0] = EdgeIndex(freeNode_.value);
        slot.next[1] = EdgeIndex::end();
        if (!freeNode_.isEnd())
            nodes_[freeNode_.index()].next[1] = EdgeIndex(a.value);
        freeNode_ = a;
        --nodeCount_;
        return weight;
    }

    EdgeIndex addEdge(NodeIndex a, NodeIndex b, E weight)
    {
        if (!containsNode(a) || !containsNode(b))
            throw std::logic_error("StableDiGraph::addEdge: node does not exist");
        EdgeIndex index;
        if (!freeEdge_.isEnd())
        {
            index = freeEdge_;
            Edge& edge = edges_[index.index()];
            edge.weight = std::move(weight);
            freeEdge_ = edge.next[0];
            edge.node[0] = a;
            edge.node[1] = b;
        }
        else
        {
            index = EdgeIndex(edges_.size());
            Edge edge;
            edge.weight = std::move(weight);
            edge.node[0] = a;
            edge.node[1] = b;
            edges_.push_back(std::move(edge));
        }
        Edge& edge = edges_[index.index()];
        if (a == b)
        {
            Node& an = nodes_[a.index()];
            edge.next[0] = an.next[0];
            edge.next[1] = an.next[1];
            an.next[0] = index;
            an.next[1] = index;
        }
        else
        {
            Node& an = nodes_[a.index()];
            Node& bn = nodes_[b.index()];
            edge.next[0] = an.next[0];
            edge.next[1] = bn.next[1];
            an.next[0] = index;
            bn.next[1] = index;
        }
        ++edgeCount_;
        return index;
    }

    std::optional<E> removeEdge(EdgeIndex e)
    {
        if (e.index() >= edges_.size() || !edges_[e.index()].weight)
            return std::nullopt;
        const NodeIndex edgeNode[2] = {edges_[e.index()].node[0], edges_[e.index()].node[1]};
        const EdgeIndex edgeNext[2] = {edges_[e.index()].next[0], edges_[e.index()].next[1]};
        for (int k = 0; k < 2; ++k)
        {
            if (edgeNode[k].index() >= nodes_.size())
                continue;
            Node& node = nodes_[edgeNode[k].index()];
            const EdgeIndex first = node.next[k];
            if (first == e)
            {
                node.next[k] = edgeNext[k];
            }
            else
            {
                EdgeIndex current = first;
                while (!current.isEnd())
                {
                    Edge& curEdge = edges_[current.index()];
                    if (curEdge.next[k] == e)
                    {
                        curEdge.next[k] = edgeNext[k];
                        break;
                    }
                    current = curEdge.next[k];
                }
            }
        }
        Edge& edge = edges_[e.index()];
        edge.next[0] = freeEdge_;
        edge.next[1] = EdgeIndex::end();
        edge.node[0] = NodeIndex::end();
        edge.node[1] = NodeIndex::end();
        freeEdge_ = e;
        --edgeCount_;
        std::optional<E> weight = std::move(edge.weight);
        edge.weight.reset();
        return weight;
    }

    bool containsNode(NodeIndex a) const { return a.index() < nodes_.size() && nodes_[a.index()].weight.has_value(); }
    bool containsEdge(EdgeIndex e) const { return e.index() < edges_.size() && edges_[e.index()].weight.has_value(); }
    std::size_t nodeCount() const { return nodeCount_; }
    std::size_t edgeCount() const { return edgeCount_; }
    // One past the highest index ever used (petgraph's node_bound).
    std::size_t nodeBound() const { return nodes_.size(); }

    N* nodeWeight(NodeIndex a) { return containsNode(a) ? &*nodes_[a.index()].weight : nullptr; }
    const N* nodeWeight(NodeIndex a) const { return containsNode(a) ? &*nodes_[a.index()].weight : nullptr; }
    E* edgeWeight(EdgeIndex e) { return containsEdge(e) ? &*edges_[e.index()].weight : nullptr; }
    const E* edgeWeight(EdgeIndex e) const { return containsEdge(e) ? &*edges_[e.index()].weight : nullptr; }

    std::optional<std::pair<NodeIndex, NodeIndex>> edgeEndpoints(EdgeIndex e) const
    {
        if (!containsEdge(e))
            return std::nullopt;
        return std::make_pair(edges_[e.index()].node[0], edges_[e.index()].node[1]);
    }

    std::vector<NodeIndex> nodeIndices() const
    {
        std::vector<NodeIndex> out;
        out.reserve(nodeCount_);
        for (std::size_t i = 0; i < nodes_.size(); ++i)
            if (nodes_[i].weight)
                out.push_back(NodeIndex(i));
        return out;
    }

    std::vector<EdgeRef> edgeReferences() const
    {
        std::vector<EdgeRef> out;
        out.reserve(edgeCount_);
        for (std::size_t i = 0; i < edges_.size(); ++i)
            if (edges_[i].weight)
                out.push_back(EdgeRef{EdgeIndex(i), edges_[i].node[0], edges_[i].node[1], &*edges_[i].weight});
        return out;
    }

    // The edges at a node, in petgraph's order: the most recently added first.
    std::vector<EdgeRef> edgesDirected(NodeIndex a, Direction direction) const
    {
        std::vector<EdgeRef> out;
        if (!containsNode(a))
            return out;
        const int k = static_cast<int>(direction);
        EdgeIndex current = nodes_[a.index()].next[k];
        while (!current.isEnd())
        {
            const Edge& edge = edges_[current.index()];
            out.push_back(EdgeRef{current, edge.node[0], edge.node[1], &*edge.weight});
            current = edge.next[k];
        }
        return out;
    }

    std::vector<EdgeRef> edges(NodeIndex a) const { return edgesDirected(a, Direction::Outgoing); }

    std::vector<NodeIndex> neighborsDirected(NodeIndex a, Direction direction) const
    {
        std::vector<NodeIndex> out;
        if (!containsNode(a))
            return out;
        const int k = static_cast<int>(direction);
        EdgeIndex current = nodes_[a.index()].next[k];
        while (!current.isEnd())
        {
            const Edge& edge = edges_[current.index()];
            out.push_back(direction == Direction::Outgoing ? edge.node[1] : edge.node[0]);
            current = edge.next[k];
        }
        return out;
    }

    std::vector<NodeIndex> neighbors(NodeIndex a) const { return neighborsDirected(a, Direction::Outgoing); }

    std::optional<EdgeIndex> findEdge(NodeIndex a, NodeIndex b) const
    {
        if (!containsNode(a))
            return std::nullopt;
        EdgeIndex current = nodes_[a.index()].next[0];
        while (!current.isEnd())
        {
            const Edge& edge = edges_[current.index()];
            if (edge.node[1] == b)
                return current;
            current = edge.next[0];
        }
        return std::nullopt;
    }

private:
    struct Node
    {
        std::optional<N> weight;
        EdgeIndex next[2];
    };
    struct Edge
    {
        std::optional<E> weight;
        NodeIndex node[2];
        EdgeIndex next[2];
    };
    std::vector<Node> nodes_;
    std::vector<Edge> edges_;
    NodeIndex freeNode_;
    EdgeIndex freeEdge_;
    std::size_t nodeCount_ = 0;
    std::size_t edgeCount_ = 0;
};

// petgraph visit::Dfs: pre-order, successors pushed in neighbor order (so the
// last neighbor is visited first).
template<class Graph>
class Dfs
{
public:
    Dfs(const Graph& graph, NodeIndex start)
        : graph_(&graph)
    {
        stack_.push_back(start);
    }
    Dfs(const Graph& graph, std::vector<NodeIndex> stack, std::unordered_set<NodeIndex, NodeIndexHash> discovered)
        : graph_(&graph)
        , stack_(std::move(stack))
        , discovered_(std::move(discovered))
    {
    }

    std::optional<NodeIndex> next()
    {
        while (!stack_.empty())
        {
            const NodeIndex node = stack_.back();
            stack_.pop_back();
            if (discovered_.insert(node).second)
            {
                for (NodeIndex successor : graph_->neighbors(node))
                    if (!discovered_.count(successor))
                        stack_.push_back(successor);
                return node;
            }
        }
        return std::nullopt;
    }

    void moveTo(NodeIndex node)
    {
        stack_.clear();
        stack_.push_back(node);
    }

    std::vector<NodeIndex> collect()
    {
        std::vector<NodeIndex> out;
        while (auto node = next())
            out.push_back(*node);
        return out;
    }

    std::unordered_set<NodeIndex, NodeIndexHash>& discovered() { return discovered_; }

private:
    const Graph* graph_;
    std::vector<NodeIndex> stack_;
    std::unordered_set<NodeIndex, NodeIndexHash> discovered_;
};

// petgraph visit::DfsPostOrder. `reversed` walks incoming edges (Reversed(g)).
template<class Graph>
class DfsPostOrder
{
public:
    DfsPostOrder(const Graph& graph, std::optional<NodeIndex> start, bool reversed = false)
        : graph_(&graph)
        , reversed_(reversed)
    {
        if (start)
            stack_.push_back(*start);
    }

    std::optional<NodeIndex> next()
    {
        while (!stack_.empty())
        {
            const NodeIndex node = stack_.back();
            if (discovered_.insert(node).second)
            {
                for (NodeIndex successor : graph_->neighborsDirected(node, reversed_ ? Direction::Incoming : Direction::Outgoing))
                    if (!discovered_.count(successor))
                        stack_.push_back(successor);
            }
            else
            {
                stack_.pop_back();
                if (finished_.insert(node).second)
                    return node;
            }
        }
        return std::nullopt;
    }

    void moveTo(NodeIndex node)
    {
        stack_.clear();
        stack_.push_back(node);
    }

    std::vector<NodeIndex> collect()
    {
        std::vector<NodeIndex> out;
        while (auto node = next())
            out.push_back(*node);
        return out;
    }

    std::unordered_set<NodeIndex, NodeIndexHash>& discovered() { return discovered_; }
    std::vector<NodeIndex>& stack() { return stack_; }

private:
    const Graph* graph_;
    bool reversed_;
    std::vector<NodeIndex> stack_;
    std::unordered_set<NodeIndex, NodeIndexHash> discovered_;
    std::unordered_set<NodeIndex, NodeIndexHash> finished_;
};

// petgraph algo::dominators::Dominators.
class Dominators
{
public:
    Dominators() = default;
    Dominators(NodeIndex root, std::unordered_map<NodeIndex, NodeIndex, NodeIndexHash> idoms)
        : root_(root)
        , dominators_(std::move(idoms))
    {
    }

    NodeIndex root() const { return root_; }

    std::optional<NodeIndex> immediateDominator(NodeIndex node) const
    {
        if (node == root_)
            return std::nullopt;
        const auto it = dominators_.find(node);
        if (it == dominators_.end())
            return std::nullopt;
        return it->second;
    }

    bool reachable(NodeIndex node) const { return dominators_.count(node) != 0; }

    // node, its immediate dominator, ... the root; nullopt when unreachable
    std::optional<std::vector<NodeIndex>> dominators(NodeIndex node) const
    {
        if (!dominators_.count(node))
            return std::nullopt;
        std::vector<NodeIndex> out;
        std::optional<NodeIndex> current = node;
        while (current)
        {
            out.push_back(*current);
            current = immediateDominator(*current);
        }
        return out;
    }

    std::optional<std::vector<NodeIndex>> strictDominators(NodeIndex node) const
    {
        if (!dominators_.count(node))
            return std::nullopt;
        std::vector<NodeIndex> out;
        std::optional<NodeIndex> current = immediateDominator(node);
        while (current)
        {
            out.push_back(*current);
            current = immediateDominator(*current);
        }
        return out;
    }

    bool dominates(NodeIndex dominator, NodeIndex node) const
    {
        std::optional<NodeIndex> current = node;
        if (!dominators_.count(node))
            return false;
        while (current)
        {
            if (*current == dominator)
                return true;
            current = immediateDominator(*current);
        }
        return false;
    }

    std::vector<NodeIndex> immediatelyDominatedBy(NodeIndex node) const
    {
        std::vector<NodeIndex> out;
        for (const auto& [child, idom] : dominators_)
            if (idom == node && child != node)
                out.push_back(child);
        std::sort(out.begin(), out.end());
        return out;
    }

private:
    NodeIndex root_;
    std::unordered_map<NodeIndex, NodeIndex, NodeIndexHash> dominators_;
};

// Cooper, Harvey and Kennedy's "simple, fast" algorithm, as petgraph has it.
// `reversed` computes it over the reversed graph (petgraph's Reversed), which
// is how post-dominators are taken.
template<class Graph>
Dominators simpleFastDominators(const Graph& graph, NodeIndex root, bool reversed = false)
{
    const Direction forward = reversed ? Direction::Incoming : Direction::Outgoing;
    DfsPostOrder<Graph> dfs(graph, root, reversed);
    std::vector<NodeIndex> postOrder;
    std::unordered_map<NodeIndex, std::vector<NodeIndex>, NodeIndexHash> predecessorSets;
    while (auto node = dfs.next())
    {
        postOrder.push_back(*node);
        for (NodeIndex successor : graph.neighborsDirected(*node, forward))
        {
            auto& predecessors = predecessorSets[successor];
            if (std::find(predecessors.begin(), predecessors.end(), *node) == predecessors.end())
                predecessors.push_back(*node);
        }
    }
    const std::size_t length = postOrder.size();
    std::unordered_map<NodeIndex, std::size_t, NodeIndexHash> nodeToIndex;
    for (std::size_t i = 0; i < length; ++i)
        nodeToIndex[postOrder[i]] = i;
    std::vector<std::vector<std::size_t>> predecessorIndices(length);
    for (std::size_t i = 0; i < length; ++i)
    {
        const auto it = predecessorSets.find(postOrder[i]);
        if (it == predecessorSets.end())
            continue;
        for (NodeIndex predecessor : it->second)
        {
            const auto found = nodeToIndex.find(predecessor);
            if (found != nodeToIndex.end())
                predecessorIndices[i].push_back(found->second);
        }
    }
    constexpr std::size_t kUndefined = std::numeric_limits<std::size_t>::max();
    std::vector<std::size_t> doms(length, kUndefined);
    if (length == 0)
        return Dominators(root, {});
    doms[length - 1] = length - 1;
    const auto intersect = [&](std::size_t finger1, std::size_t finger2) {
        while (finger1 != finger2)
        {
            if (finger1 < finger2)
                finger1 = doms[finger1];
            else
                finger2 = doms[finger2];
        }
        return finger1;
    };
    bool changed = true;
    while (changed)
    {
        changed = false;
        for (std::size_t idx = length - 1; idx-- > 0;)
        {
            std::size_t newIdom = kUndefined;
            for (std::size_t predecessor : predecessorIndices[idx])
            {
                if (doms[predecessor] == kUndefined)
                    continue;
                newIdom = newIdom == kUndefined ? predecessor : intersect(newIdom, predecessor);
            }
            if (newIdom != kUndefined && newIdom != doms[idx])
            {
                doms[idx] = newIdom;
                changed = true;
            }
        }
    }
    std::unordered_map<NodeIndex, NodeIndex, NodeIndexHash> idoms;
    for (std::size_t i = 0; i < length; ++i)
        if (doms[i] != kUndefined)
            idoms[postOrder[i]] = postOrder[doms[i]];
    return Dominators(root, std::move(idoms));
}

// The targets of the back edges petgraph's depth_first_search reports from
// `start` (an edge to a node discovered but not yet finished), in event order.
template<class Graph>
std::vector<NodeIndex> dfsBackEdgeTargets(const Graph& graph, NodeIndex start)
{
    std::vector<NodeIndex> out;
    std::unordered_set<NodeIndex, NodeIndexHash> discovered;
    std::unordered_set<NodeIndex, NodeIndexHash> finished;
    struct Frame
    {
        NodeIndex node;
        std::vector<NodeIndex> neighbors;
        std::size_t next = 0;
    };
    std::vector<Frame> stack;
    discovered.insert(start);
    stack.push_back(Frame{start, graph.neighbors(start), 0});
    while (!stack.empty())
    {
        std::optional<NodeIndex> descend;
        {
            Frame& frame = stack.back();
            while (frame.next < frame.neighbors.size())
            {
                const NodeIndex v = frame.neighbors[frame.next++];
                if (!discovered.count(v))
                {
                    discovered.insert(v);
                    descend = v;
                    break;
                }
                if (!finished.count(v))
                    out.push_back(v);
            }
            if (!descend)
            {
                finished.insert(frame.node);
                stack.pop_back();
            }
        }
        if (descend)
            stack.push_back(Frame{*descend, graph.neighbors(*descend), 0});
    }
    return out;
}

// petgraph algo::kosaraju_scc.
template<class Graph>
std::vector<std::vector<NodeIndex>> kosarajuScc(const Graph& graph)
{
    DfsPostOrder<Graph> dfs(graph, std::nullopt, true);
    std::vector<NodeIndex> finishOrder;
    for (NodeIndex node : graph.nodeIndices())
    {
        if (dfs.discovered().count(node))
            continue;
        dfs.moveTo(node);
        while (auto next = dfs.next())
            finishOrder.push_back(*next);
    }
    Dfs<Graph> forward(graph, {}, {});
    std::vector<std::vector<NodeIndex>> sccs;
    for (auto it = finishOrder.rbegin(); it != finishOrder.rend(); ++it)
    {
        if (forward.discovered().count(*it))
            continue;
        forward.moveTo(*it);
        std::vector<NodeIndex> scc;
        while (auto next = forward.next())
            scc.push_back(*next);
        sccs.push_back(std::move(scc));
    }
    return sccs;
}

} // namespace medal
