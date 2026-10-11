// A port of Medal's luau-lifter/src/lib.rs pipeline: validate the prototype
// graph, lift and decompile each function instance (a closure prototype
// created twice is decompiled twice, since its upvalues differ), link closure
// upvalues to the locals they capture, then run the source-level passes and
// format.
//
// Differences from Medal: a function whose lifting fails is stubbed like any
// other unrecoverable function instead of failing the whole chunk, and every
// exception a phase throws is caught at the phase boundary the way Medal's
// catch_unwind turns a panic into a DecompileError.
#include "Decompiler.hpp"

#include "Restructure.hpp"
#include "Ssa.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <unordered_set>

namespace medal
{

const char* decompilePhaseLabel(DecompilePhase phase)
{
    switch (phase)
    {
    case DecompilePhase::Deserialize:
        return "deserialize";
    case DecompilePhase::Lift:
        return "lift";
    case DecompilePhase::Ssa:
        return "ssa";
    case DecompilePhase::Structure:
        return "structure";
    case DecompilePhase::SsaDestruction:
        return "ssa-destruction";
    case DecompilePhase::Restructure:
        return "restructure";
    case DecompilePhase::AstRecovery:
        return "ast-recovery";
    case DecompilePhase::Declaration:
        return "declaration";
    case DecompilePhase::Link:
        return "link";
    case DecompilePhase::Validate:
        return "validate";
    case DecompilePhase::Format:
        return "format";
    default:
        return "unknown";
    }
}

namespace
{

std::string formatError(DecompilePhase phase, std::optional<std::size_t> functionId, std::optional<std::size_t> instruction,
    const std::string& invariant, const std::string& detail)
{
    std::string out = std::string("[") + decompilePhaseLabel(phase) + "]";
    if (functionId)
        out += " function=" + std::to_string(*functionId);
    if (instruction)
        out += " instruction=" + std::to_string(*instruction);
    out += " invariant=" + invariant + ": " + detail;
    return out;
}

// Medal's catch_phase: anything a phase throws becomes a DecompileError
// tagged with that phase, unless it already is one.
template<class F>
auto catchPhase(DecompilePhase phase, std::optional<std::size_t> functionId, F&& operation) -> decltype(operation())
{
    try
    {
        return operation();
    }
    catch (const DecompileError&)
    {
        throw;
    }
    catch (const std::exception& error)
    {
        throw DecompileError(phase, functionId, std::nullopt, "panic-free decompilation", error.what());
    }
}

} // namespace

DecompileError::DecompileError(DecompilePhase errorPhase, std::optional<std::size_t> errorFunctionId, std::optional<std::size_t> errorInstruction,
    std::string errorInvariant, std::string errorDetail)
    : std::runtime_error(formatError(errorPhase, errorFunctionId, errorInstruction, errorInvariant, errorDetail))
    , phase(errorPhase)
    , functionId(errorFunctionId)
    , instruction(errorInstruction)
    , invariant(std::move(errorInvariant))
    , detail(std::move(errorDetail))
{
}

void decompileLiftedFunction(const FunctionPtr& target, cfg::Function function, const std::vector<RcLocal>& upvaluesIn)
{
    const std::size_t functionId = function.id;

    // SSA construction, and the capture groups the structuring passes keep
    // current while they rename locals
    cfg::UpvalueGroups upvalueToGroup;
    std::unordered_map<RcLocal, std::size_t, RcLocalHash> localToGroup;
    std::size_t localCount = 0;
    cfg::traceGraph("lifted", function);
    catchPhase(DecompilePhase::Ssa, functionId, [&] {
        cfg::SsaConstruction construction = cfg::constructSsa(function, upvaluesIn);
        cfg::traceGraph("ssa", function);
        localCount = construction.localCount;
        const auto assignGroup = [&](const RcLocal& member, const RcLocal& group) {
            upvalueToGroup.getOrInsert(member, group) = group;
        };
        for (const auto& [group, members] : construction.upvalueInGroups)
            for (const RcLocal& member : members)
                assignGroup(member, group);
        for (const auto& members : construction.upvaluePassedGroups)
        {
            if (members.empty())
                throw cfg::DecompileFailure("upvalue group must contain a source local");
            const RcLocal group = function.newSyntheticLocal(*members.begin());
            for (const RcLocal& member : members)
                assignGroup(member, group);
        }
        for (std::size_t i = 0; i < construction.localGroups.size(); ++i)
            for (const RcLocal& local : construction.localGroups[i])
                localToGroup[local] = i;
    });

    const cfg::RecoveryFacts facts = catchPhase(DecompilePhase::Structure, functionId, [&] {
        cfg::PassScheduler scheduler(32);
        scheduler.addPass("structure-jumps", [](cfg::Function& f) {
            const Dominators dominators = simpleFastDominators(f.graph(), *f.entry());
            return cfg::structureJumps(f, dominators) ? cfg::PassChange::cfg().unite(cfg::PassChange::ast()) : cfg::PassChange::none();
        });
        scheduler.addPass("inline", [&](cfg::Function& f) {
            return cfg::inlineFunction(f, localToGroup, upvalueToGroup) ? cfg::PassChange::dataflow().unite(cfg::PassChange::ast())
                                                                         : cfg::PassChange::none();
        });
        scheduler.addPass("structure-conditionals", [](cfg::Function& f) {
            return cfg::structureConditionals(f)
                       ? cfg::PassChange::cfg().unite(cfg::PassChange::dataflow()).unite(cfg::PassChange::ast())
                       : cfg::PassChange::none();
        });
        scheduler.addPass("remove-unnecessary-params", [&](cfg::Function& f) {
            cfg::LocalMap localMap;
            if (!cfg::removeUnnecessaryParams(f, localMap))
                return cfg::PassChange::none();
            cfg::applyLocalMapToUpvalueGroups(upvalueToGroup, localMap);
            cfg::applyLocalMap(f, localMap);
            return cfg::PassChange::cfg().unite(cfg::PassChange::dataflow()).unite(cfg::PassChange::ast());
        });
        cfg::RecoveryFacts result = scheduler.run(function);
        cfg::traceGraph("structured", function);
        return result;
    });

    catchPhase(DecompilePhase::SsaDestruction, functionId, [&] {
        cfg::destructSsa(function, upvalueToGroup, LocalSet(upvaluesIn.begin(), upvaluesIn.end()), localCount);
    });

    std::vector<RcLocal> parameters = std::move(function.parameters);
    function.parameters.clear();
    const bool isVariadic = function.isVariadic;
    std::vector<RcLocal> dispatchCarried;
    BlockPtr block = catchPhase(DecompilePhase::Restructure, functionId, [&] {
        std::vector<RcLocal> externalLocals = upvaluesIn;
        externalLocals.insert(externalLocals.end(), parameters.begin(), parameters.end());
        return makeBlock(restructure::lift(std::move(function), facts, externalLocals, &dispatchCarried));
    });

    catchPhase(DecompilePhase::AstRecovery, functionId, [&] {
        // slot folding exposes single-use locals for expression recovery and
        // recovery exposes adjacent slot writes; a few rounds let each feed
        // the other
        constexpr int kRecoveryRounds = 4;
        std::vector<RcLocal> protectedLocals = upvaluesIn;
        protectedLocals.insert(protectedLocals.end(), dispatchCarried.begin(), dispatchCarried.end());
        std::vector<RcLocal> unfoldable = protectedLocals;
        unfoldable.insert(unfoldable.end(), parameters.begin(), parameters.end());
        for (int round = 0; round < kRecoveryRounds; ++round)
        {
            std::size_t changes = cfg::upgradeDisabled("aliases") ? 0 : eliminateAliasesWithProtected(*block, protectedLocals);
            if (!cfg::upgradeDisabled("slots"))
                changes += foldTableSlots(*block, unfoldable);
            if (!cfg::upgradeDisabled("expressions"))
            {
                const ExpressionRecovery recovered = recoverExpressionsWithProtected(*block, protectedLocals);
                changes += recovered.conditionals + recovered.shortCircuits + recovered.inlinedTemporaries;
            }
            if (changes == 0)
                break;
        }
        if (!cfg::upgradeDisabled("cleanup"))
            cleanupControlFlow(*block);
        LocalSet keep(protectedLocals.begin(), protectedLocals.end());
        keep.insert(parameters.begin(), parameters.end());
        if (!cfg::upgradeDisabled("coalesce"))
            coalesceRegisterChains(*block, localToGroup, keep);
    });

    catchPhase(DecompilePhase::Declaration, functionId, [&] {
        LocalSet initiallyVisible(upvaluesIn.begin(), upvaluesIn.end());
        initiallyVisible.insert(parameters.begin(), parameters.end());
        declareLocals(block, initiallyVisible);
        try
        {
            validateBindings(*block, initiallyVisible);
        }
        catch (const BindingResolutionError& error)
        {
            throw DecompileError(DecompilePhase::Declaration, functionId, std::nullopt, "every local reference resolves to its lexical binding",
                error.what());
        }
    });

    target->body = std::move(*block);
    target->parameters = std::move(parameters);
    target->isVariadic = isVariadic;
}

void stubUnrecoveredFunction(Function& function, const std::string& reason, std::size_t parameterCount, bool isVariadic)
{
    function.parameters.clear();
    for (std::size_t i = 0; i < parameterCount; ++i)
        function.parameters.push_back(RcLocal::fresh());
    function.isVariadic = isVariadic;
    function.body.clear();
    function.body.push_back(Comment{"decompilation failed: " + reason});
    function.body.push_back(Call(Global("error"), {RValue(Literal::fromString("unrecovered function: " + reason))}));
}

namespace
{

void linkUpvaluesInScope(Block& body, const std::unordered_map<const Function*, std::vector<RcLocal>>& upvalues,
    std::map<RcLocal, std::set<std::string>>& promotedNames)
{
    for (Statement& statement : body)
    {
        traverseRvalues(statement, [&](RValue& rvalue) {
            Closure* closure = rvalue.as<Closure>();
            if (!closure || !closure->function)
                return;
            const auto it = upvalues.find(closure->function.get());
            if (it == upvalues.end())
                throw DecompileError(DecompilePhase::Link, std::nullopt, std::nullopt, "every closure was decompiled",
                    "a closure's function has no recorded upvalues");
            const std::vector<RcLocal> oldUpvalues = it->second;
            Function& function = *closure->function;
            std::unordered_map<RcLocal, RcLocal, RcLocalHash> localMap;
            const std::size_t count = std::min(oldUpvalues.size(), closure->upvalues.size());
            for (std::size_t i = 0; i < count; ++i)
                localMap[oldUpvalues[i]] = closure->upvalues[i].local;
            linkUpvalues(function.body, upvalues);
            for (std::size_t i = 0; i < count; ++i)
            {
                const auto& debugName = oldUpvalues[i].name();
                const RcLocal& captured = closure->upvalues[i].local;
                if (debugName && isValidIdentifier(*debugName) && !captured.name())
                    promotedNames[captured].insert(*debugName);
            }
            replaceLocals(function.body, localMap);
        });
        forEachNestedBlockMut(statement, [&](Block& nested) { linkUpvaluesInScope(nested, upvalues, promotedNames); });
    }
}

// Medal's unsupported_node_kind: the first internal node a block still holds.
const char* unsupportedNodeKind(const Block& block)
{
    for (const Statement& statement : block)
    {
        if (statement.is<Goto>())
            return "goto";
        if (statement.is<Label>())
            return "label";
        if (statement.is<SetList>())
            return "set-list";
        const char* nested = nullptr;
        forEachNestedBlock(statement, [&](const Block& inner) {
            if (!nested)
                nested = unsupportedNodeKind(inner);
        });
        if (nested)
            return nested;
        Statement& mutableStatement = const_cast<Statement&>(statement);
        traverseRvalues(mutableStatement, [&](RValue& rvalue) {
            if (nested)
                return;
            if (const Closure* closure = rvalue.as<Closure>(); closure && closure->function)
                nested = unsupportedNodeKind(closure->function->body);
        });
        if (nested)
            return nested;
    }
    return nullptr;
}

} // namespace

void linkUpvalues(Block& body, const std::unordered_map<const Function*, std::vector<RcLocal>>& upvalues)
{
    std::map<RcLocal, std::set<std::string>> promotedNames;
    linkUpvaluesInScope(body, upvalues, promotedNames);
    for (auto& [target, names] : promotedNames)
        if (names.size() == 1 && !target.name())
            target.name() = *names.begin();
}

std::string finishAndFormat(Block& body, const LocalSet& mainUpvalues)
{
    catchPhase(DecompilePhase::AstRecovery, std::nullopt, [&] {
        lowerResidualSetLists(body);
        dropUnfilledTableSlots(body);
    });
    if (const char* kind = unsupportedNodeKind(body))
        throw DecompileError(DecompilePhase::Validate, std::nullopt, std::nullopt, "source-level AST",
            std::string("reconstruction left an internal ") + kind + " node");
    return catchPhase(DecompilePhase::Format, std::nullopt, [&] {
        recoverFunctionSyntax(body);
        propagateParameterNames(body);
        nameLocals(body, false);
        // Narrowing is the last pass, so only a binding narrowing breaks is
        // worth failing over; recovery can leave one unresolved on its own.
        bool resolvedBefore = true;
        try
        {
            validateBindings(body, mainUpvalues);
        }
        catch (const BindingResolutionError&)
        {
            resolvedBefore = false;
        }
        narrowLocalScopes(body);
        combineLocalDeclarations(body);
        if (resolvedBefore)
        {
            try
            {
                validateBindings(body, mainUpvalues);
            }
            catch (const BindingResolutionError& error)
            {
                throw DecompileError(DecompilePhase::Format, std::nullopt, std::nullopt, "every local reference resolves to its lexical binding",
                    error.what());
            }
        }
        return formatBlock(body);
    });
}

namespace
{

constexpr std::size_t kMaxSafePrototypeDepth = 512;

std::optional<std::size_t> closureChild(const luau::Chunk& chunk, std::size_t functionId, const luau::Instruction& instruction)
{
    if (instruction.op != luau::OpCode::NEWCLOSURE && instruction.op != luau::OpCode::DUPCLOSURE)
        return std::nullopt;
    const luau::BytecodeFunction& function = chunk.functions[functionId];
    const auto invalid = [&](const std::string& detail) {
        return DecompileError(DecompilePhase::Validate, functionId, std::nullopt, "valid closure reference", detail);
    };
    if (instruction.d < 0)
        throw invalid("negative closure operand " + std::to_string(instruction.d));
    const std::size_t index = static_cast<std::size_t>(instruction.d);
    std::optional<std::size_t> child;
    if (instruction.op == luau::OpCode::NEWCLOSURE)
    {
        if (index < function.functions.size())
            child = function.functions[index];
    }
    else if (index < function.constants.size() && function.constants[index].kind == luau::Constant::Kind::Closure)
        child = function.constants[index].index;
    if (!child)
        throw invalid(std::string(luau::opCodeName(instruction.op)) + " operand " + std::to_string(index) + " does not reference a prototype");
    if (*child >= chunk.functions.size())
        throw invalid(std::string(luau::opCodeName(instruction.op)) + " references missing prototype " + std::to_string(*child));
    return child;
}

// The prototype graph in reverse postorder; a cycle is invalid bytecode.
std::vector<std::size_t> validatePrototypeGraph(const luau::Chunk& chunk)
{
    const std::size_t count = chunk.functions.size();
    std::vector<std::uint8_t> states(count, 0);
    std::vector<std::size_t> postorder;
    struct Frame
    {
        std::size_t function;
        std::size_t nestedCursor = 0;
        std::size_t constantCursor = 0;
    };
    std::vector<Frame> stack;
    for (std::size_t root = 0; root < count; ++root)
    {
        if (states[root] != 0)
            continue;
        states[root] = 1;
        stack.push_back(Frame{root});
        while (!stack.empty())
        {
            Frame& frame = stack.back();
            const luau::BytecodeFunction& function = chunk.functions[frame.function];
            std::optional<std::size_t> child;
            if (frame.nestedCursor < function.functions.size())
                child = function.functions[frame.nestedCursor++];
            else
                while (frame.constantCursor < function.constants.size())
                {
                    const luau::Constant& constant = function.constants[frame.constantCursor++];
                    if (constant.kind == luau::Constant::Kind::Closure)
                    {
                        child = constant.index;
                        break;
                    }
                }
            if (!child)
            {
                states[frame.function] = 2;
                postorder.push_back(frame.function);
                stack.pop_back();
                continue;
            }
            if (*child >= count)
                throw DecompileError(DecompilePhase::Validate, frame.function, std::nullopt, "valid prototype graph",
                    "prototype references missing child " + std::to_string(*child));
            if (states[*child] == 0)
            {
                states[*child] = 1;
                stack.push_back(Frame{*child});
            }
            else if (states[*child] == 1)
                throw DecompileError(DecompilePhase::Validate, frame.function, std::nullopt, "acyclic prototype graph",
                    "prototype cycle reaches child " + std::to_string(*child));
        }
    }
    std::reverse(postorder.begin(), postorder.end());
    return postorder;
}

// Each closure instance is decompiled separately, so the expanded work must
// stay proportional to the input or a small file could demand unbounded work.
void validateExpansionBudget(const luau::Chunk& chunk, const std::vector<std::size_t>& order, std::size_t inputBytes)
{
    std::vector<std::size_t> occurrences(chunk.functions.size(), 0);
    std::vector<std::size_t> depths(chunk.functions.size(), 0);
    occurrences[chunk.main] = 1;
    depths[chunk.main] = 1;
    std::size_t instances = 0;
    std::size_t instructions = 0;
    const auto over = [&](std::size_t functionId, const std::string& detail) {
        return DecompileError(DecompilePhase::Validate, functionId, std::nullopt, "bounded prototype expansion", detail);
    };
    for (std::size_t functionId : order)
    {
        const std::size_t count = occurrences[functionId];
        if (count == 0)
            continue;
        instances += count;
        const std::size_t size = chunk.functions[functionId].instructions.size();
        if (count != 0 && size > (std::numeric_limits<std::size_t>::max() - instructions) / count)
            throw over(functionId, "expanded instruction count overflow");
        instructions += size * count;
        if (instances > inputBytes || instructions > inputBytes)
            throw over(functionId, "expanded work exceeds the input-sized budget of " + std::to_string(inputBytes) + " units");
        const std::size_t childDepth = depths[functionId] + 1;
        for (const luau::Instruction& instruction : chunk.functions[functionId].instructions)
        {
            const auto child = closureChild(chunk, functionId, instruction);
            if (!child)
                continue;
            occurrences[*child] += count;
            depths[*child] = std::max(depths[*child], childDepth);
            if (depths[*child] > kMaxSafePrototypeDepth)
                throw DecompileError(DecompilePhase::Validate, *child, std::nullopt, "bounded prototype depth",
                    "expanded closure depth " + std::to_string(depths[*child]) + " exceeds the safe limit " +
                        std::to_string(kMaxSafePrototypeDepth));
        }
    }
}

} // namespace

std::string decompileBytecode(std::string_view bytecode, const DecompileOptions& options)
{
    luau::Chunk chunk;
    try
    {
        chunk = luau::deserialize(bytecode, options.encodeKey);
    }
    catch (const std::exception& error)
    {
        throw DecompileError(DecompilePhase::Deserialize, std::nullopt, std::nullopt, "valid Luau bytecode", error.what());
    }
    const std::vector<std::size_t> order = validatePrototypeGraph(chunk);
    validateExpansionBudget(chunk, order, bytecode.size());

    const FunctionPtr main = std::make_shared<Function>();
    std::vector<std::pair<FunctionPtr, std::size_t>> stack{{main, chunk.main}};
    std::unordered_map<const Function*, std::vector<RcLocal>> decompiledUpvalues;
    while (!stack.empty())
    {
        auto [astFunction, functionId] = std::move(stack.back());
        stack.pop_back();
        const luau::BytecodeFunction& prototype = chunk.functions[functionId];
        std::vector<RcLocal> upvaluesIn;
        try
        {
            LiftedFunction lifted = catchPhase(DecompilePhase::Lift, functionId, [&] { return liftPrototype(chunk, functionId); });
            std::stable_sort(lifted.children.begin(), lifted.children.end(), [](const auto& x, const auto& y) { return x.second < y.second; });
            for (auto& child : lifted.children)
                stack.push_back(std::move(child));
            upvaluesIn = lifted.upvalues;
            try
            {
                decompileLiftedFunction(astFunction, std::move(lifted.function), lifted.upvalues);
            }
            catch (const DecompileError& error)
            {
                stubUnrecoveredFunction(*astFunction, error.what(), prototype.numParameters, prototype.isVararg);
            }
        }
        catch (const DecompileError& error)
        {
            // lifting failed: no closure of this function exists to link
            for (std::size_t i = 0; i < prototype.numUpvalues; ++i)
                upvaluesIn.push_back(RcLocal::fresh());
            stubUnrecoveredFunction(*astFunction, error.what(), prototype.numParameters, prototype.isVararg);
        }
        decompiledUpvalues[astFunction.get()] = std::move(upvaluesIn);
    }

    // the chunk's own upvalues are bound by the host, visible from the start
    LocalSet mainUpvalues;
    if (const auto it = decompiledUpvalues.find(main.get()); it != decompiledUpvalues.end())
    {
        mainUpvalues.insert(it->second.begin(), it->second.end());
        decompiledUpvalues.erase(it);
    }
    Block body = std::move(main->body);
    catchPhase(DecompilePhase::Link, std::nullopt, [&] { linkUpvalues(body, decompiledUpvalues); });
    return finishAndFormat(body, mainUpvalues);
}

} // namespace medal
