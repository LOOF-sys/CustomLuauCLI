// Medal's `cfg` crate core: a function as a graph of blocks of statements,
// edges carrying block-parameter arguments (SSA phis), and the recovery
// scheduler that drives the structuring passes to a fixed point.
#pragma once

#include "Ast.hpp"
#include "Graph.hpp"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace medal
{

// A dump of a node that tells apart everything equality does (locals by id).
std::string debugDump(const Block& block);
std::string debugDump(const RValue& value);

} // namespace medal

namespace medal::cfg
{

enum class BranchType
{
    Unconditional,
    Then,
    Else,
};

struct BlockEdge
{
    BranchType branchType = BranchType::Unconditional;
    std::vector<std::pair<RcLocal, RValue>> arguments;

    BlockEdge() = default;
    explicit BlockEdge(BranchType type)
        : branchType(type)
    {
    }
};

using CfgGraph = StableDiGraph<Block, BlockEdge>;
using CfgEdgeRef = CfgGraph::EdgeRef;

// --------------------------------------------------------------- provenance

// What naming needs from Medal's provenance: the debug-info lifetimes of a
// register, and which instruction each lifted statement came from.
struct DebugLifetime
{
    std::string name;
    std::size_t startInstruction = 0;
    std::size_t endInstruction = 0;
    bool contains(std::size_t instruction) const { return startInstruction <= instruction && instruction < endInstruction; }
};

struct RegisterFamily
{
    std::size_t functionId = 0;
    std::size_t reg = 0;
    std::vector<DebugLifetime> debugLifetimes;

    RegisterFamily() = default;
    RegisterFamily(std::size_t function, std::size_t r, std::vector<DebugLifetime> lifetimes);
    const DebugLifetime* debugLifetimeAt(std::size_t instruction) const;
    const std::string* debugNameAt(std::size_t instruction) const;
};

// The instructions a statement came from (Medal's OriginSet of SourceOrigins).
using OriginSet = std::set<std::size_t>;

// --------------------------------------------------------------- function

class Function
{
public:
    std::size_t id = 0;
    std::optional<std::string> name;
    std::vector<RcLocal> parameters;
    bool isVariadic = false;

    Function() = default;
    explicit Function(std::size_t functionId)
        : id(functionId)
    {
    }

    CfgGraph& graph() { return graph_; }
    const CfgGraph& graph() const { return graph_; }

    std::optional<NodeIndex> entry() const { return entry_; }
    void setEntry(NodeIndex node) { entry_ = node; }

    bool hasBlock(NodeIndex node) const { return graph_.containsNode(node); }
    Block* block(NodeIndex node) { return graph_.nodeWeight(node); }
    const Block* block(NodeIndex node) const { return graph_.nodeWeight(node); }
    std::vector<NodeIndex> blockIndices() const { return graph_.nodeIndices(); }

    std::vector<NodeIndex> successorBlocks(NodeIndex node) const { return graph_.neighborsDirected(node, Direction::Outgoing); }
    std::vector<NodeIndex> predecessorBlocks(NodeIndex node) const { return graph_.neighborsDirected(node, Direction::Incoming); }
    std::vector<CfgEdgeRef> edges(NodeIndex node) const { return graph_.edgesDirected(node, Direction::Outgoing); }
    std::vector<CfgEdgeRef> incomingEdges(NodeIndex node) const { return graph_.edgesDirected(node, Direction::Incoming); }
    // (source, edge) for each edge into `node`
    std::vector<std::pair<NodeIndex, const BlockEdge*>> edgesToBlock(NodeIndex node) const;

    std::vector<std::pair<NodeIndex, BlockEdge>> removeEdges(NodeIndex node);
    // replaces a block's outgoing edges, returning the previous ones
    std::vector<std::pair<NodeIndex, BlockEdge>> setEdges(NodeIndex node, std::vector<std::pair<NodeIndex, BlockEdge>> newEdges);
    // (then, else) when the block ends in a two-way branch
    std::optional<std::pair<CfgEdgeRef, CfgEdgeRef>> conditionalEdges(NodeIndex node) const;
    std::optional<CfgEdgeRef> unconditionalEdge(NodeIndex node) const;

    // locals the block's statements and outgoing edge arguments read
    LocalRefs valuesRead(NodeIndex node) const;

    NodeIndex newBlock() { return graph_.addNode(Block()); }
    std::optional<Block> removeBlock(NodeIndex node);

    // naming provenance
    void setRegisterFamily(const RcLocal& local, RegisterFamily family) { registerFamilies_[local] = std::move(family); }
    void setStatementOrigins(NodeIndex node, std::vector<OriginSet> origins) { statementOrigins_[node] = std::move(origins); }
    const OriginSet* statementOrigins(NodeIndex node, std::size_t statement) const;
    RcLocal newSsaDefinition(const RcLocal& familyLocal, NodeIndex node, std::size_t statement);
    RcLocal newMergeLocal(const RcLocal& familyLocal);
    RcLocal newSyntheticLocal(const RcLocal& source);

private:
    CfgGraph graph_;
    std::optional<NodeIndex> entry_;
    std::map<RcLocal, RegisterFamily> registerFamilies_;
    std::unordered_map<NodeIndex, std::vector<OriginSet>, NodeIndexHash> statementOrigins_;
};

// --------------------------------------------------------------- recovery

enum class BranchKind
{
    Unconditional,
    Then,
    Else,
};
BranchKind branchKindOf(BranchType type);

struct MergeRelationship
{
    RcLocal parameter;
    RValue argument;
};

struct EdgeFact
{
    NodeIndex source;
    NodeIndex target;
    BranchKind branch = BranchKind::Unconditional;
    std::vector<MergeRelationship> merges;
};

struct CandidateRegion
{
    NodeIndex header;
    std::set<NodeIndex> members;
};

// What source reconstruction reads, derived while the function is in SSA
// form (the scheduler's FactSet::RECONSTRUCTION: edges and candidate regions).
struct RecoveryFacts
{
    std::size_t functionId = 0;
    std::vector<EdgeFact> edges;
    std::vector<CandidateRegion> candidateRegions;

    static RecoveryFacts derive(const Function& function);
};

struct PassChange
{
    std::uint8_t bits = 0;
    static PassChange none() { return {0}; }
    static PassChange dataflow() { return {1}; }
    static PassChange cfg() { return {2}; }
    static PassChange regions() { return {4}; }
    static PassChange ast() { return {8}; }
    PassChange unite(PassChange other) const { return {static_cast<std::uint8_t>(bits | other.bits)}; }
    bool empty() const { return bits == 0; }
};

class DecompileFailure : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

class PassScheduler
{
public:
    explicit PassScheduler(std::size_t maxRounds)
        : maxRounds_(maxRounds)
    {
    }
    void addPass(std::string name, std::function<PassChange(Function&)> operation)
    {
        passes_.push_back({std::move(name), std::move(operation)});
    }
    // Runs the passes in rounds until a round changes nothing. A round that
    // reproduces an earlier state, or too many rounds, throws.
    RecoveryFacts run(Function& function);

private:
    struct Pass
    {
        std::string name;
        std::function<PassChange(Function&)> operation;
    };
    std::size_t maxRounds_;
    std::vector<Pass> passes_;
};

std::uint64_t structuralFingerprint(const Function& function);

// CUSTOM_LUAU_DECOMPILE_TRACE=1 makes the decompiler print each function's
// graph at stage boundaries, and why structuring fell back, on stderr.
bool traceEnabled();
// CUSTOM_LUAU_DECOMPILE_DISABLE=a,b,... turns off the named upgrades over
// Medal (dup, vexit, loopexit, coalesce, spill) for bisecting a decompile.
bool upgradeDisabled(const char* name);
void traceGraph(const char* label, const Function& function);

} // namespace medal::cfg
