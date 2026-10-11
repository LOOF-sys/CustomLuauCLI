#include "Cfg.hpp"

#include <cstdlib>
#include <iostream>

#include <algorithm>
#include <cstring>
#include <functional>

namespace medal::cfg
{

// --------------------------------------------------------------- provenance

RegisterFamily::RegisterFamily(std::size_t function, std::size_t r, std::vector<DebugLifetime> lifetimes)
    : functionId(function)
    , reg(r)
    , debugLifetimes(std::move(lifetimes))
{
    std::sort(debugLifetimes.begin(), debugLifetimes.end(), [](const DebugLifetime& a, const DebugLifetime& b) {
        return std::make_pair(a.startInstruction, a.endInstruction) < std::make_pair(b.startInstruction, b.endInstruction);
    });
}

const DebugLifetime* RegisterFamily::debugLifetimeAt(std::size_t instruction) const
{
    const DebugLifetime* found = nullptr;
    for (const DebugLifetime& lifetime : debugLifetimes)
    {
        if (!lifetime.contains(instruction))
            continue;
        if (found)
            return nullptr; // ambiguous
        found = &lifetime;
    }
    return found;
}

const std::string* RegisterFamily::debugNameAt(std::size_t instruction) const
{
    const DebugLifetime* lifetime = debugLifetimeAt(instruction);
    return lifetime ? &lifetime->name : nullptr;
}

// --------------------------------------------------------------- function

std::vector<std::pair<NodeIndex, const BlockEdge*>> Function::edgesToBlock(NodeIndex node) const
{
    std::vector<std::pair<NodeIndex, const BlockEdge*>> out;
    for (const CfgEdgeRef& edge : graph_.edgesDirected(node, Direction::Incoming))
        out.emplace_back(edge.source, edge.weight);
    return out;
}

std::vector<std::pair<NodeIndex, BlockEdge>> Function::removeEdges(NodeIndex node)
{
    std::vector<std::pair<NodeIndex, BlockEdge>> removed;
    std::vector<std::pair<NodeIndex, EdgeIndex>> targets;
    for (const CfgEdgeRef& edge : graph_.edges(node))
        targets.emplace_back(edge.target, edge.id);
    for (const auto& [target, edgeId] : targets)
        removed.emplace_back(target, std::move(*graph_.removeEdge(edgeId)));
    return removed;
}

std::vector<std::pair<NodeIndex, BlockEdge>> Function::setEdges(NodeIndex node, std::vector<std::pair<NodeIndex, BlockEdge>> newEdges)
{
    std::vector<std::pair<NodeIndex, BlockEdge>> previous = removeEdges(node);
    for (auto& [target, edge] : newEdges)
        graph_.addEdge(node, target, std::move(edge));
    return previous;
}

std::optional<std::pair<CfgEdgeRef, CfgEdgeRef>> Function::conditionalEdges(NodeIndex node) const
{
    std::vector<CfgEdgeRef> out = graph_.edgesDirected(node, Direction::Outgoing);
    if (out.size() != 2)
        return std::nullopt;
    std::pair<CfgEdgeRef, CfgEdgeRef> result{out[0], out[1]};
    if (result.second.weight->branchType == BranchType::Then)
        std::swap(result.first, result.second);
    if (result.first.weight->branchType != BranchType::Then || result.second.weight->branchType != BranchType::Else)
        throw DecompileFailure("conditional edges are not a then/else pair");
    return result;
}

std::optional<CfgEdgeRef> Function::unconditionalEdge(NodeIndex node) const
{
    std::vector<CfgEdgeRef> out = graph_.edgesDirected(node, Direction::Outgoing);
    if (out.size() != 1)
        return std::nullopt;
    return out[0];
}

LocalRefs Function::valuesRead(NodeIndex node) const
{
    LocalRefs out;
    for (const Statement& statement : *block(node))
    {
        LocalRefs read = medal::valuesRead(statement);
        out.insert(out.end(), read.begin(), read.end());
    }
    for (const CfgEdgeRef& edge : edges(node))
        for (const auto& argument : edge.weight->arguments)
        {
            LocalRefs read = medal::valuesRead(argument.second);
            out.insert(out.end(), read.begin(), read.end());
        }
    return out;
}

std::optional<Block> Function::removeBlock(NodeIndex node)
{
    statementOrigins_.erase(node);
    return graph_.removeNode(node);
}

const OriginSet* Function::statementOrigins(NodeIndex node, std::size_t statement) const
{
    const auto it = statementOrigins_.find(node);
    if (it == statementOrigins_.end() || statement >= it->second.size())
        return nullptr;
    return &it->second[statement];
}

RcLocal Function::newSsaDefinition(const RcLocal& familyLocal, NodeIndex node, std::size_t statement)
{
    std::optional<std::string> chosen;
    const auto family = registerFamilies_.find(familyLocal);
    const OriginSet* origins = statementOrigins(node, statement);
    if (family != registerFamilies_.end() && origins)
    {
        std::set<std::string> names;
        for (std::size_t instruction : *origins)
            if (const std::string* debugName = family->second.debugNameAt(instruction); debugName && isValidIdentifier(*debugName))
                names.insert(*debugName);
        if (names.size() == 1)
            chosen = *names.begin();
    }
    return RcLocal::fresh(std::move(chosen));
}

RcLocal Function::newMergeLocal(const RcLocal& familyLocal)
{
    (void)familyLocal;
    return RcLocal::fresh();
}

RcLocal Function::newSyntheticLocal(const RcLocal& source)
{
    std::optional<std::string> chosen;
    if (source.valid() && source.name() && isValidIdentifier(*source.name()))
        chosen = source.name();
    return RcLocal::fresh(std::move(chosen));
}

// --------------------------------------------------------------- recovery

BranchKind branchKindOf(BranchType type)
{
    switch (type)
    {
    case BranchType::Unconditional: return BranchKind::Unconditional;
    case BranchType::Then: return BranchKind::Then;
    case BranchType::Else: return BranchKind::Else;
    }
    return BranchKind::Unconditional;
}

RecoveryFacts RecoveryFacts::derive(const Function& function)
{
    if (auto entry = function.entry(); entry && !function.hasBlock(*entry))
        throw DecompileFailure("function " + std::to_string(function.id) + " entry block is not present in the CFG");
    RecoveryFacts facts;
    facts.functionId = function.id;
    for (const CfgEdgeRef& edge : function.graph().edgeReferences())
    {
        EdgeFact fact;
        fact.source = edge.source;
        fact.target = edge.target;
        fact.branch = branchKindOf(edge.weight->branchType);
        for (const auto& [parameter, argument] : edge.weight->arguments)
            fact.merges.push_back({parameter, argument});
        facts.edges.push_back(std::move(fact));
    }
    std::stable_sort(facts.edges.begin(), facts.edges.end(), [](const EdgeFact& a, const EdgeFact& b) {
        return std::make_tuple(a.source, a.target, static_cast<int>(a.branch)) < std::make_tuple(b.source, b.target, static_cast<int>(b.branch));
    });
    for (std::vector<NodeIndex>& members : kosarajuScc(function.graph()))
    {
        bool cyclic = members.size() > 1;
        if (!cyclic && !members.empty())
            for (const CfgEdgeRef& edge : function.edges(members.front()))
                cyclic = cyclic || edge.target == members.front();
        if (!cyclic)
            continue;
        CandidateRegion region;
        region.members.insert(members.begin(), members.end());
        std::optional<NodeIndex> header;
        for (NodeIndex node : region.members)
        {
            bool entered = false;
            for (NodeIndex predecessor : function.predecessorBlocks(node))
                entered = entered || !region.members.count(predecessor);
            if (entered && (!header || node < *header))
                header = node;
        }
        region.header = header ? *header : *region.members.begin();
        facts.candidateRegions.push_back(std::move(region));
    }
    std::stable_sort(facts.candidateRegions.begin(), facts.candidateRegions.end(),
        [](const CandidateRegion& a, const CandidateRegion& b) { return a.header < b.header; });
    return facts;
}

RecoveryFacts PassScheduler::run(Function& function)
{
    RecoveryFacts facts = RecoveryFacts::derive(function);
    std::map<std::uint64_t, std::size_t> seen{{structuralFingerprint(function), 0}};
    std::vector<std::string> applied;
    for (std::size_t round = 1; round <= maxRounds_; ++round)
    {
        PassChange roundChange = PassChange::none();
        for (Pass& pass : passes_)
        {
            const PassChange change = pass.operation(function);
            if (!change.empty())
            {
                roundChange = roundChange.unite(change);
                applied.push_back(pass.name);
            }
        }
        if (roundChange.empty())
            return facts;
        facts = RecoveryFacts::derive(function);
        const std::uint64_t fingerprint = structuralFingerprint(function);
        const auto [it, inserted] = seen.emplace(fingerprint, round);
        if (!inserted)
        {
            std::string passes;
            for (std::size_t i = applied.size() > passes_.size() ? applied.size() - passes_.size() : 0; i < applied.size(); ++i)
                passes += (passes.empty() ? "" : ", ") + applied[i];
            throw DecompileFailure("function " + std::to_string(function.id) + " reconstruction repeated round " + std::to_string(it->second)
                + " at round " + std::to_string(round) + "; changed passes: " + passes);
        }
    }
    throw DecompileFailure("function " + std::to_string(function.id) + " reconstruction exceeded " + std::to_string(maxRounds_) + " rounds");
}

} // namespace medal::cfg

namespace medal
{

// --------------------------------------------------------------- dumps

namespace
{
void dumpLocal(const RcLocal& local, std::string& out)
{
    out += "L" + std::to_string(local.id());
}

void dumpRValue(const RValue& value, std::string& out);
void dumpBlock(const Block& block, std::string& out);

void dumpList(const std::vector<RValue>& values, std::string& out)
{
    out.push_back('[');
    for (const RValue& value : values)
    {
        dumpRValue(value, out);
        out.push_back(',');
    }
    out.push_back(']');
}

void dumpLValue(const LValue& value, std::string& out)
{
    if (const RcLocal* local = value.as<RcLocal>())
        dumpLocal(*local, out);
    else if (const Global* global = value.as<Global>())
        out += "G(" + global->name + ")";
    else
    {
        const Index& index = *value.as<Index>();
        out += "I(";
        dumpRValue(*index.left, out);
        out.push_back(',');
        dumpRValue(*index.right, out);
        out.push_back(')');
    }
}

void dumpCallLike(const char* tag, const RValue& callee, const std::string* method, const std::vector<RValue>& args, std::string& out)
{
    out += tag;
    out.push_back('(');
    dumpRValue(callee, out);
    if (method)
        out += ":" + *method;
    dumpList(args, out);
    out.push_back(')');
}

void dumpRValue(const RValue& value, std::string& out)
{
    std::visit(Overloaded{
                   [&](const RcLocal& local) { dumpLocal(local, out); },
                   [&](const Global& global) { out += "G(" + global.name + (global.origin == GlobalOrigin::CompilerImport ? ",i)" : ")"); },
                   [&](const Call& call) { dumpCallLike("C", *call.value, nullptr, call.arguments, out); },
                   [&](const MethodCall& call) { dumpCallLike("M", *call.value, &call.method, call.arguments, out); },
                   [&](const VarArg&) { out += "..."; },
                   [&](const Table& table) {
                       out += "T{";
                       for (const TableField& field : table.fields)
                       {
                           if (field.key)
                           {
                               dumpRValue(*field.key, out);
                               out.push_back('=');
                           }
                           dumpRValue(field.value, out);
                           out.push_back(',');
                       }
                       out.push_back('}');
                   },
                   [&](const Literal& literal) {
                       out += "K(" + toString(literal);
                       if (literal.kind == Literal::Kind::Number)
                       {
                           char bits[sizeof(double)];
                           std::memcpy(bits, &literal.number, sizeof(double));
                           out.push_back(':');
                           for (char c : bits)
                               out += std::to_string(static_cast<unsigned char>(c)) + ".";
                       }
                       out.push_back(')');
                   },
                   [&](const Index& index) {
                       out += "I(";
                       dumpRValue(*index.left, out);
                       out.push_back(',');
                       dumpRValue(*index.right, out);
                       out.push_back(')');
                   },
                   [&](const Unary& unary) {
                       out += "U" + std::to_string(static_cast<int>(unary.operation)) + "(";
                       dumpRValue(*unary.value, out);
                       out.push_back(')');
                   },
                   [&](const Binary& binary) {
                       out += "B" + std::to_string(static_cast<int>(binary.operation)) + "(";
                       dumpRValue(*binary.left, out);
                       out.push_back(',');
                       dumpRValue(*binary.right, out);
                       out.push_back(')');
                   },
                   [&](const Conditional& conditional) {
                       out += "Q(";
                       dumpRValue(*conditional.condition, out);
                       out.push_back(',');
                       dumpRValue(*conditional.thenValue, out);
                       out.push_back(',');
                       dumpRValue(*conditional.elseValue, out);
                       out.push_back(')');
                   },
                   [&](const Closure& closure) {
                       out += "F(" + std::to_string(reinterpret_cast<std::uintptr_t>(closure.function.get()));
                       for (const Upvalue& upvalue : closure.upvalues)
                       {
                           out += upvalue.kind == Upvalue::Kind::Ref ? ",r" : ",c";
                           dumpLocal(upvalue.local, out);
                       }
                       out.push_back(')');
                   },
                   [&](const Select& select) {
                       out += "S(";
                       std::visit(Overloaded{
                                      [&](const VarArg&) { out += "..."; },
                                      [&](const Call& call) { dumpCallLike("C", *call.value, nullptr, call.arguments, out); },
                                      [&](const MethodCall& call) { dumpCallLike("M", *call.value, &call.method, call.arguments, out); },
                                  },
                           static_cast<const Select::variant&>(select));
                       out.push_back(')');
                   },
               },
        static_cast<const RValue::variant&>(value));
}

void dumpStatement(const Statement& statement, std::string& out)
{
    std::visit(Overloaded{
                   [&](const Empty&) { out += "E"; },
                   [&](const Call& call) { dumpCallLike("C", *call.value, nullptr, call.arguments, out); },
                   [&](const MethodCall& call) { dumpCallLike("M", *call.value, &call.method, call.arguments, out); },
                   [&](const Assign& assign) {
                       out += assign.prefix ? "A+(" : "A(";
                       for (const LValue& lvalue : assign.left)
                       {
                           dumpLValue(lvalue, out);
                           out.push_back(',');
                       }
                       out += "=";
                       dumpList(assign.right, out);
                       out += assign.parallel ? "p)" : ")";
                   },
                   [&](const Class& cls) {
                       out += "Class(";
                       dumpLocal(cls.target, out);
                       out += ")";
                   },
                   [&](const If& stmt) {
                       out += "If(";
                       dumpRValue(stmt.condition, out);
                       dumpBlock(*stmt.thenBlock, out);
                       dumpBlock(*stmt.elseBlock, out);
                       out.push_back(')');
                   },
                   [&](const Do& stmt) {
                       out += "Do";
                       dumpBlock(*stmt.block, out);
                   },
                   [&](const Goto& stmt) { out += "Goto(" + stmt.label.name + ")"; },
                   [&](const Label& label) { out += "Label(" + label.name + ")"; },
                   [&](const While& stmt) {
                       out += "While(";
                       dumpRValue(stmt.condition, out);
                       dumpBlock(*stmt.block, out);
                       out.push_back(')');
                   },
                   [&](const Repeat& stmt) {
                       out += "Repeat(";
                       dumpRValue(stmt.condition, out);
                       dumpBlock(*stmt.block, out);
                       out.push_back(')');
                   },
                   [&](const NumForInit& init) {
                       out += "NFI(";
                       for (const auto* part : {&init.counter, &init.limit, &init.step})
                       {
                           dumpLValue(part->first, out);
                           out.push_back('=');
                           dumpRValue(part->second, out);
                           out.push_back(',');
                       }
                       out.push_back(')');
                   },
                   [&](const NumForNext& next) {
                       out += "NFN(";
                       dumpLValue(next.counter.first, out);
                       dumpRValue(next.counter.second, out);
                       dumpRValue(next.limit, out);
                       dumpRValue(next.step, out);
                       out.push_back(')');
                   },
                   [&](const NumericFor& loop) {
                       out += "NF(";
                       dumpLocal(loop.counter, out);
                       dumpRValue(loop.initial, out);
                       dumpRValue(loop.limit, out);
                       dumpRValue(loop.step, out);
                       dumpBlock(*loop.block, out);
                       out.push_back(')');
                   },
                   [&](const GenericForInit& init) {
                       out += "GFI";
                       dumpStatement(Statement(init.assign), out);
                   },
                   [&](const GenericForNext& next) {
                       out += "GFN(";
                       for (const LValue& lvalue : next.resLocals)
                           dumpLValue(lvalue, out);
                       dumpRValue(next.generator, out);
                       dumpRValue(next.state, out);
                       dumpLValue(next.internalControl.first, out);
                       dumpRValue(next.internalControl.second, out);
                       out.push_back(')');
                   },
                   [&](const GenericFor& loop) {
                       out += "GF(";
                       for (const RcLocal& local : loop.resLocals)
                           dumpLocal(local, out);
                       dumpList(loop.right, out);
                       dumpBlock(*loop.block, out);
                       out.push_back(')');
                   },
                   [&](const Return& ret) {
                       out += "R";
                       dumpList(ret.values, out);
                   },
                   [&](const Continue&) { out += "Cont"; },
                   [&](const Break&) { out += "Brk"; },
                   [&](const Close& close) {
                       out += "Close(";
                       for (const RcLocal& local : close.locals)
                           dumpLocal(local, out);
                       out.push_back(')');
                   },
                   [&](const SetList& setList) {
                       out += "SL(";
                       dumpLocal(setList.objectLocal, out);
                       out += "," + std::to_string(setList.index);
                       dumpList(setList.values, out);
                       if (setList.tail)
                           dumpRValue(*setList.tail, out);
                       out.push_back(')');
                   },
                   [&](const Comment& comment) { out += "--" + comment.text; },
               },
        static_cast<const Statement::variant&>(statement));
}

void dumpBlock(const Block& block, std::string& out)
{
    out.push_back('{');
    for (const Statement& statement : block)
    {
        dumpStatement(statement, out);
        out.push_back(';');
    }
    out.push_back('}');
}
} // namespace

std::string debugDump(const Block& block)
{
    std::string out;
    dumpBlock(block, out);
    return out;
}

std::string debugDump(const RValue& value)
{
    std::string out;
    dumpRValue(value, out);
    return out;
}

} // namespace medal

namespace medal::cfg
{

namespace
{
void dumpLocalId(const RcLocal& local, std::string& out)
{
    out += "L" + std::to_string(local.id());
}

std::uint64_t fnv1aHash(const std::string& text)
{
    std::uint64_t hash = 1469598103934665603ull;
    for (unsigned char c : text)
    {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    return hash;
}
} // namespace

bool upgradeDisabled(const char* name)
{
    static const std::string disabled = [] {
        std::string value;
#ifdef _WIN32
        char* raw = nullptr;
        std::size_t length = 0;
        if (_dupenv_s(&raw, &length, "CUSTOM_LUAU_DECOMPILE_DISABLE") == 0 && raw)
            value = raw;
        std::free(raw);
#else
        if (const char* raw = std::getenv("CUSTOM_LUAU_DECOMPILE_DISABLE"))
            value = raw;
#endif
        return "," + value + ",";
    }();
    return disabled.find("," + std::string(name) + ",") != std::string::npos;
}

bool traceEnabled()
{
    static const bool enabled = [] {
#ifdef _WIN32
        char* value = nullptr;
        std::size_t length = 0;
        const bool set = _dupenv_s(&value, &length, "CUSTOM_LUAU_DECOMPILE_TRACE") == 0 && value && *value && *value != '0';
        std::free(value);
        return set;
#else
        const char* value = std::getenv("CUSTOM_LUAU_DECOMPILE_TRACE");
        return value && *value && *value != '0';
#endif
    }();
    return enabled;
}

void traceGraph(const char* label, const Function& function)
{
    if (!traceEnabled())
        return;
    std::cerr << "== " << label << " function " << function.id << " entry "
              << (function.entry() ? std::to_string(function.entry()->index()) : std::string("none")) << '\n';
    for (NodeIndex node : function.blockIndices())
    {
        std::cerr << "-- block " << node.index() << " ->";
        for (const auto& edge : function.edges(node))
        {
            std::cerr << ' ' << edge.target.index()
                      << (edge.weight->branchType == BranchType::Then ? "T" : edge.weight->branchType == BranchType::Else ? "E" : "");
            if (!edge.weight->arguments.empty())
            {
                std::cerr << '(';
                for (const auto& [parameter, argument] : edge.weight->arguments)
                    std::cerr << parameter.display() << '=' << toString(argument) << ' ';
                std::cerr << ')';
            }
        }
        std::cerr << '\n' << toString(*function.block(node)) << '\n';
    }
}

std::uint64_t structuralFingerprint(const Function& function)
{
    std::string text = "entry=" + (function.entry() ? std::to_string(function.entry()->index()) : std::string("none")) + ";";
    for (NodeIndex node : function.blockIndices())
    {
        text += "node=" + std::to_string(node.index()) + ":" + debugDump(*function.block(node)) + ";";
    }
    std::vector<std::string> edges;
    for (const CfgEdgeRef& edge : function.graph().edgeReferences())
    {
        std::string e = std::to_string(edge.source.index()) + ">" + std::to_string(edge.target.index()) + ":"
            + std::to_string(static_cast<int>(edge.weight->branchType)) + "[";
        for (const auto& [parameter, argument] : edge.weight->arguments)
        {
            dumpLocalId(parameter, e);
            e += "<-" + debugDump(argument) + ",";
        }
        edges.push_back(e + "]");
    }
    std::sort(edges.begin(), edges.end());
    for (const std::string& e : edges)
        text += e + ";";
    return fnv1aHash(text);
}

} // namespace medal::cfg
