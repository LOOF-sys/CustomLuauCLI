// A port of Medal's name_locals.rs: every local gets a name from the
// strongest evidence about it (an existing debug name, a structural name, a
// field it is stored under, a role such as a loop index, the shape of its
// initializer), unique across every scope it is visible in and never
// shadowing a global the scope reads.
#include "AstPasses.hpp"

#include <algorithm>
#include <map>
#include <memory>

namespace medal
{

namespace
{

using NameSet = std::set<std::string>;

struct Evidence
{
    std::size_t reads = 0;
    std::set<std::string> roles;
    bool tableInitializer = false;
    bool returned = false;
    std::size_t dynamicCallbackFields = 0;
    bool callbackSource = false;
    std::size_t directCalls = 0;
    bool genericValue = false;
    std::set<std::string> fieldNames;
    // the initializer's form, used only when nothing stronger names the local
    std::optional<std::string> shape;
    std::size_t computedIndexWrites = 0;
    std::size_t computedIndexWritesInLoop = 0;
    std::size_t constantIndexWrites = 0;

    std::optional<std::string> role() const { return roles.size() == 1 ? std::optional<std::string>(*roles.begin()) : std::nullopt; }
    std::optional<std::string> fieldName() const
    {
        return fieldNames.size() == 1 ? std::optional<std::string>(*fieldNames.begin()) : std::nullopt;
    }
};

using EvidenceMap = std::unordered_map<RcLocal, Evidence, RcLocalHash>;
using ForbiddenMap = std::unordered_map<RcLocal, NameSet, RcLocalHash>;

// Names for values whose producing call fixes their meaning. Only certain
// names belong here: a wrong name is worse than a generic one.
struct LibraryReturnName
{
    const char* space;
    const char* name;
    const char* label;
};
constexpr LibraryReturnName kLibraryReturnNames[] = {
    {"table", "pack", "packed"},
    {"table", "create", "slots"},
    {"table", "concat", "text"},
    {"string", "format", "text"},
    {"string", "rep", "text"},
    {"coroutine", "create", "thread"},
    {"os", "clock", "timestamp"},
};

const Call* asCall(const RValue& value)
{
    if (const Call* call = value.as<Call>())
        return call;
    if (const Select* select = value.as<Select>())
        return std::get_if<Call>(select);
    return nullptr;
}

std::optional<std::string> libraryReturnName(const RValue& value)
{
    const Call* call = asCall(value);
    if (!call)
        return std::nullopt;
    if (const Index* index = call->value->as<Index>())
    {
        const Global* space = index->left->as<Global>();
        const Literal* member = index->right->as<Literal>();
        if (!space || !member || !member->isString())
            return std::nullopt;
        for (const auto& entry : kLibraryReturnNames)
            if (space->name == entry.space && member->string == entry.name)
                return std::string(entry.label);
        return std::nullopt;
    }
    if (const Global* global = call->value->as<Global>())
    {
        if (global->name == "setmetatable")
            return std::string("object");
        if (global->name == "pcall")
            return std::string("ok");
    }
    return std::nullopt;
}

bool isPlainArithmetic(BinaryOperation operation)
{
    switch (operation)
    {
    case BinaryOperation::Add:
    case BinaryOperation::Sub:
    case BinaryOperation::Mul:
    case BinaryOperation::Div:
    case BinaryOperation::Mod:
    case BinaryOperation::Pow:
    case BinaryOperation::IDiv:
        return true;
    default:
        return false;
    }
}

// `#x`, or plain arithmetic combining one, such as `#offsets - 1`
bool isCountExpression(const RValue& value)
{
    if (const Unary* unary = value.as<Unary>())
        return unary->operation == UnaryOperation::Length;
    if (const Binary* binary = value.as<Binary>(); binary && isPlainArithmetic(binary->operation))
        return isCountExpression(*binary->left) || isCountExpression(*binary->right);
    return false;
}

std::optional<std::string> initializerShape(const RValue& value)
{
    if (value.is<Closure>())
        return std::string("handler");
    if (const Literal* literal = value.as<Literal>())
        return literal->isString() ? std::optional<std::string>("text") : std::nullopt;
    if (const Unary* unary = value.as<Unary>(); unary && unary->operation == UnaryOperation::Length)
        return std::string("count");
    if (const Binary* binary = value.as<Binary>())
    {
        if (binary->operation == BinaryOperation::Concat)
            return std::string("text");
        if (isCountExpression(value))
            return std::string("count");
        if (isPlainArithmetic(binary->operation))
            return std::nullopt;
        return std::string("value");
    }
    if (const Table* table = value.as<Table>())
    {
        if (table->fields.empty())
            return std::string("slots");
        const bool allStringKeys = std::all_of(table->fields.begin(), table->fields.end(), [](const TableField& field) {
            const Literal* key = field.key ? field.key->as<Literal>() : nullptr;
            return key && key->isString();
        });
        return std::string(allStringKeys ? "record" : "slots");
    }
    if (asCall(value))
        return libraryReturnName(value).value_or("result");
    if (value.is<MethodCall>())
        return std::string("result");
    return std::string("value");
}

class Namer
{
public:
    explicit Namer(bool rename)
        : rename_(rename)
    {
        scopes_.emplace_back();
    }
    void nameScope(Block& block, const std::vector<RcLocal>& parameters);

private:
    bool rename_;
    std::size_t counter_ = 1;
    std::unordered_map<std::string, std::size_t> nextSuffix_;
    // one frame per enclosing function; a name any frame holds is taken
    std::vector<NameSet> scopes_;

    static void recordGlobalName(const Global& global, NameSet& names)
    {
        if (isValidIdentifier(global.name))
            names.insert(global.name);
        else
            names.insert("getfenv");
    }
    static void collectStatementGlobalNames(Statement& statement, NameSet& names);
    static void collectGlobalNames(Block& block, NameSet& names);
    static void forbidNamesForLocals(const std::vector<RcLocal>& locals, const NameSet& names, ForbiddenMap& forbidden)
    {
        for (const RcLocal& local : locals)
            forbidden[local].insert(names.begin(), names.end());
    }
    static std::vector<RcLocal> directDeclarations(const Statement& statement);
    static std::optional<RcLocal> prefixFunctionBinding(const Statement& statement);
    static NameSet collectShadowingConstraints(Block& block, ForbiddenMap& forbidden);
    static void addDeclarations(const Block& block, std::vector<RcLocal>& declarations, LocalSet& seen);
    static void recordCall(const Call& call, const LocalSet& parameters, EvidenceMap& evidence);
    static bool isCallbackSource(const RValue& value);
    static void recordRvalue(const RValue& value, const LocalSet& parameters, EvidenceMap& evidence);
    static std::optional<std::string> iteratorName(const GenericFor& genericFor);
    static void collectEvidence(const Block& block, const LocalSet& parameters, EvidenceMap& evidence,
        std::unordered_map<RcLocal, std::string, RcLocalHash>& structuralNames, bool inLoop);

    bool isTaken(const std::string& name) const
    {
        for (const NameSet& scope : scopes_)
            if (scope.count(name))
                return true;
        return false;
    }
    bool claim(const std::string& name, const NameSet* forbidden)
    {
        if (isTaken(name) || (forbidden && forbidden->count(name)))
            return false;
        scopes_.back().insert(name);
        return true;
    }
    std::string uniqueName(const std::string& base, const NameSet* forbidden)
    {
        if (claim(base, forbidden))
        {
            nextSuffix_.try_emplace(base, 2);
            return base;
        }
        const auto found = nextSuffix_.find(base);
        std::size_t suffix = found == nextSuffix_.end() ? 2 : found->second;
        while (true)
        {
            std::string name = base + std::to_string(suffix);
            if (claim(name, forbidden))
            {
                nextSuffix_[base] = suffix + 1;
                return name;
            }
            ++suffix;
        }
    }
    std::string fallbackName(const std::string& prefix, const NameSet* forbidden)
    {
        while (true)
        {
            std::string name = prefix + std::to_string(counter_++);
            if (claim(name, forbidden))
                return name;
        }
    }
    std::optional<std::string> existingName(const RcLocal& local) const
    {
        if (rename_)
            return std::nullopt;
        const auto& name = local.name();
        if (name && isValidIdentifier(*name))
            return name;
        return std::nullopt;
    }
    // Most certain names claim their word first, so a role-backed name is
    // never bumped by a generic shape that happened to come earlier.
    int namingTier(const RcLocal& local, const Evidence* evidence, const std::string* structuralName) const
    {
        if (existingName(local) || structuralName || (evidence && evidence->fieldName()))
            return 0;
        if (evidence && evidence->role())
            return 1;
        if (!evidence || evidence->reads == 0)
            return 3;
        if (evidence->shape)
            return 2;
        return 3;
    }
    void assignName(const RcLocal& local, const std::string& prefix, const Evidence* evidence, const std::string* structuralName,
        const NameSet* forbidden)
    {
        std::optional<std::string> preferred = existingName(local);
        if (!preferred && structuralName)
            preferred = *structuralName;
        if (!preferred && evidence)
            preferred = evidence->fieldName();
        const std::optional<std::string> inferred = evidence ? evidence->role() : std::nullopt;
        const bool unused = !evidence || evidence->reads == 0;
        std::string name;
        if (preferred)
            name = uniqueName(*preferred, forbidden);
        else if (inferred)
            name = uniqueName(*inferred, forbidden);
        else if (unused && (!forbidden || !forbidden->count("_")))
            name = "_";
        else if (evidence && evidence->shape)
            name = uniqueName(*evidence->shape, forbidden);
        else
            name = fallbackName(prefix, forbidden);
        local.name() = std::move(name);
    }
    void nameFunction(Function& function)
    {
        std::vector<RcLocal> parameters = function.implicitParameters;
        parameters.insert(parameters.end(), function.parameters.begin(), function.parameters.end());
        nameScope(function.body, parameters);
    }
    void nameClosure(const Closure& closure);
    void nameChildFunctions(Block& block);
};

void Namer::collectStatementGlobalNames(Statement& statement, NameSet& names)
{
    std::vector<FunctionPtr> closures;
    traverseValues<bool>(statement, [&](PreOrPost phase, LValue* lvalue, RValue* rvalue) -> std::optional<bool> {
        if (phase != PreOrPost::Pre)
            return std::nullopt;
        if (lvalue)
        {
            if (const Global* global = lvalue->as<Global>())
                recordGlobalName(*global, names);
        }
        else if (rvalue)
        {
            if (const Global* global = rvalue->as<Global>())
                recordGlobalName(*global, names);
            else if (const Closure* closure = rvalue->as<Closure>(); closure && closure->function)
                closures.push_back(closure->function);
        }
        return std::nullopt;
    });
    for (const FunctionPtr& function : closures)
        collectGlobalNames(function->body, names);
}

void Namer::collectGlobalNames(Block& block, NameSet& names)
{
    for (Statement& statement : block)
    {
        collectStatementGlobalNames(statement, names);
        forEachNestedBlockMut(statement, [&](Block& nested) { collectGlobalNames(nested, names); });
        if (Do* scope = statement.as<Do>())
            collectGlobalNames(*scope->block, names);
    }
}

std::vector<RcLocal> Namer::directDeclarations(const Statement& statement)
{
    std::vector<RcLocal> out;
    if (const Assign* assign = statement.as<Assign>(); assign && assign->prefix)
    {
        for (const LValue& value : assign->left)
            if (const RcLocal* local = value.as<RcLocal>())
                out.push_back(*local);
    }
    else if (const Class* cls = statement.as<Class>())
        out.push_back(cls->target);
    return out;
}

std::optional<RcLocal> Namer::prefixFunctionBinding(const Statement& statement)
{
    const Assign* assign = statement.as<Assign>();
    if (!assign || !assign->prefix || assign->left.size() != 1 || assign->right.size() != 1)
        return std::nullopt;
    const RcLocal* local = assign->left[0].as<RcLocal>();
    const Closure* closure = assign->right[0].as<Closure>();
    if (!local || !closure)
        return std::nullopt;
    const bool named = closure->function && closure->function->name.has_value();
    const bool recursive =
        std::any_of(closure->upvalues.begin(), closure->upvalues.end(), [&](const Upvalue& upvalue) { return upvalue.local == *local; });
    if (named || recursive)
        return *local;
    return std::nullopt;
}

NameSet Namer::collectShadowingConstraints(Block& block, ForbiddenMap& forbidden)
{
    NameSet suffixGlobals;
    for (auto it = block.rbegin(); it != block.rend(); ++it)
    {
        Statement& statement = *it;
        forbidNamesForLocals(directDeclarations(statement), suffixGlobals, forbidden);

        NameSet statementGlobals;
        collectStatementGlobalNames(statement, statementGlobals);
        if (const auto local = prefixFunctionBinding(statement))
            forbidNamesForLocals({*local}, statementGlobals, forbidden);

        const auto merge = [&](const NameSet& names) { statementGlobals.insert(names.begin(), names.end()); };
        if (If* conditional = statement.as<If>())
        {
            merge(collectShadowingConstraints(*conditional->thenBlock, forbidden));
            merge(collectShadowingConstraints(*conditional->elseBlock, forbidden));
        }
        else if (Do* scope = statement.as<Do>())
            merge(collectShadowingConstraints(*scope->block, forbidden));
        else if (While* loop = statement.as<While>())
            merge(collectShadowingConstraints(*loop->block, forbidden));
        else if (Repeat* repeat = statement.as<Repeat>())
        {
            const NameSet conditionGlobals = statementGlobals;
            Block& body = *repeat->block;
            const NameSet bodyGlobals = collectShadowingConstraints(body, forbidden);
            std::vector<RcLocal> bodyLocals;
            for (const Statement& inner : body)
                for (const RcLocal& local : directDeclarations(inner))
                    bodyLocals.push_back(local);
            forbidNamesForLocals(bodyLocals, conditionGlobals, forbidden);
            merge(bodyGlobals);
        }
        else if (NumericFor* numericFor = statement.as<NumericFor>())
        {
            const NameSet bodyGlobals = collectShadowingConstraints(*numericFor->block, forbidden);
            forbidNamesForLocals({numericFor->counter}, bodyGlobals, forbidden);
            merge(bodyGlobals);
        }
        else if (GenericFor* genericFor = statement.as<GenericFor>())
        {
            const NameSet bodyGlobals = collectShadowingConstraints(*genericFor->block, forbidden);
            forbidNamesForLocals(genericFor->resLocals, bodyGlobals, forbidden);
            merge(bodyGlobals);
        }
        suffixGlobals.insert(statementGlobals.begin(), statementGlobals.end());
    }
    return suffixGlobals;
}

void Namer::addDeclarations(const Block& block, std::vector<RcLocal>& declarations, LocalSet& seen)
{
    const auto add = [&](const RcLocal& local) {
        if (seen.insert(local).second)
            declarations.push_back(local);
    };
    for (const Statement& statement : block)
    {
        if (const Assign* assign = statement.as<Assign>(); assign && assign->prefix)
        {
            for (const LValue& value : assign->left)
                if (const RcLocal* local = value.as<RcLocal>())
                    add(*local);
        }
        else if (const Class* cls = statement.as<Class>())
            add(cls->target);
        else if (const NumericFor* numericFor = statement.as<NumericFor>())
        {
            add(numericFor->counter);
            addDeclarations(*numericFor->block, declarations, seen);
        }
        else if (const GenericFor* genericFor = statement.as<GenericFor>())
        {
            for (const RcLocal& local : genericFor->resLocals)
                add(local);
            addDeclarations(*genericFor->block, declarations, seen);
        }
        else if (const Do* scope = statement.as<Do>())
            addDeclarations(*scope->block, declarations, seen);
        else if (const If* conditional = statement.as<If>())
        {
            addDeclarations(*conditional->thenBlock, declarations, seen);
            addDeclarations(*conditional->elseBlock, declarations, seen);
        }
        else if (const While* loop = statement.as<While>())
            addDeclarations(*loop->block, declarations, seen);
        else if (const Repeat* repeat = statement.as<Repeat>())
            addDeclarations(*repeat->block, declarations, seen);
    }
}

void Namer::recordCall(const Call& call, const LocalSet& parameters, EvidenceMap& evidence)
{
    if (const RcLocal* local = call.value->as<RcLocal>())
    {
        Evidence& entry = evidence[*local];
        ++entry.directCalls;
        if (parameters.count(*local))
            entry.roles.insert("callback");
    }
}

bool Namer::isCallbackSource(const RValue& value)
{
    if (value.is<Index>())
        return true;
    if (const Binary* binary = value.as<Binary>(); binary && (binary->operation == BinaryOperation::And || binary->operation == BinaryOperation::Or))
        return isCallbackSource(*binary->left) || isCallbackSource(*binary->right);
    if (const Conditional* conditional = value.as<Conditional>())
        return isCallbackSource(*conditional->thenValue) || isCallbackSource(*conditional->elseValue);
    return false;
}

void Namer::recordRvalue(const RValue& value, const LocalSet& parameters, EvidenceMap& evidence)
{
    if (const Call* call = asCall(value))
        recordCall(*call, parameters, evidence);
    else if (const Table* table = value.as<Table>())
    {
        for (const TableField& field : table->fields)
        {
            const Literal* key = field.key ? field.key->as<Literal>() : nullptr;
            if (!key || !key->isString() || !isValidIdentifier(key->string))
                continue;
            if (const RcLocal* local = field.value.as<RcLocal>())
                evidence[*local].fieldNames.insert(key->string);
        }
    }
    for (const RValue* child : rvalues(value))
        recordRvalue(*child, parameters, evidence);
}

std::optional<std::string> Namer::iteratorName(const GenericFor& genericFor)
{
    if (genericFor.right.empty())
        return std::nullopt;
    const Call* call = asCall(genericFor.right.front());
    if (!call)
        return std::nullopt;
    const Global* global = call->value->as<Global>();
    if (!global || global->origin != GlobalOrigin::CompilerImport)
        return std::nullopt;
    return global->name;
}

void Namer::collectEvidence(const Block& block, const LocalSet& parameters, EvidenceMap& evidence,
    std::unordered_map<RcLocal, std::string, RcLocalHash>& structuralNames, bool inLoop)
{
    for (const Statement& statement : block)
    {
        for (const RcLocal* local : valuesRead(statement))
            ++evidence[*local].reads;
        for (const RValue* value : rvalues(statement))
            recordRvalue(*value, parameters, evidence);

        if (const Call* call = statement.as<Call>())
            recordCall(*call, parameters, evidence);
        else if (const Assign* assign = statement.as<Assign>())
        {
            if (assign->prefix && assign->left.size() == 1 && assign->right.size() == 1)
                if (const RcLocal* local = assign->left[0].as<RcLocal>())
                {
                    const RValue& value = assign->right[0];
                    if (value.is<Table>())
                        evidence[*local].tableInitializer = true;
                    if (isCallbackSource(value))
                        evidence[*local].callbackSource = true;
                    if (const Closure* closure = value.as<Closure>();
                        closure && closure->function && closure->function->name && isValidIdentifier(*closure->function->name))
                        structuralNames.try_emplace(*local, *closure->function->name);
                    if (auto shape = initializerShape(value))
                        evidence[*local].shape = std::move(shape);
                }
            if (assign->left.size() == 1)
                if (const Index* index = assign->left[0].as<Index>())
                    if (const RcLocal* container = index->left->as<RcLocal>())
                    {
                        Evidence& containerEvidence = evidence[*container];
                        if (const Literal* key = index->right->as<Literal>())
                        {
                            if (key->isString())
                                ++containerEvidence.constantIndexWrites;
                        }
                        else
                        {
                            ++containerEvidence.computedIndexWrites;
                            if (inLoop)
                                ++containerEvidence.computedIndexWritesInLoop;
                        }
                        const Literal* stringKey = index->right->as<Literal>();
                        if (assign->right.size() == 1 && assign->right[0].is<Closure>() && !(stringKey && stringKey->isString()))
                            ++containerEvidence.dynamicCallbackFields;
                    }
        }
        else if (const Class* cls = statement.as<Class>())
        {
            if (isValidIdentifier(cls->sourceName))
                structuralNames.try_emplace(cls->target, cls->sourceName);
        }
        else if (const Return* ret = statement.as<Return>())
        {
            for (const RValue& value : ret->values)
                if (const RcLocal* local = value.as<RcLocal>())
                    evidence[*local].returned = true;
        }
        else if (const NumericFor* numericFor = statement.as<NumericFor>())
        {
            evidence[numericFor->counter].roles.insert("index");
            collectEvidence(*numericFor->block, parameters, evidence, structuralNames, true);
        }
        else if (const GenericFor* genericFor = statement.as<GenericFor>())
        {
            const auto iterator = iteratorName(*genericFor);
            const auto& results = genericFor->resLocals;
            if (iterator == "pairs" && results.size() >= 2)
            {
                evidence[results[0]].roles.insert("key");
                Evidence& valueEvidence = evidence[results[1]];
                valueEvidence.roles.insert("value");
                valueEvidence.genericValue = true;
            }
            else if (iterator == "ipairs" && results.size() >= 2)
            {
                evidence[results[0]].roles.insert("index");
                Evidence& entryEvidence = evidence[results[1]];
                entryEvidence.roles.insert("entry");
                entryEvidence.genericValue = true;
            }
            else
            {
                for (const RcLocal& local : results)
                    evidence[local].genericValue = true;
            }
            collectEvidence(*genericFor->block, parameters, evidence, structuralNames, true);
        }
        else if (const If* conditional = statement.as<If>())
        {
            collectEvidence(*conditional->thenBlock, parameters, evidence, structuralNames, inLoop);
            collectEvidence(*conditional->elseBlock, parameters, evidence, structuralNames, inLoop);
        }
        else if (const While* loop = statement.as<While>())
            collectEvidence(*loop->block, parameters, evidence, structuralNames, true);
        else if (const Repeat* repeat = statement.as<Repeat>())
            collectEvidence(*repeat->block, parameters, evidence, structuralNames, true);
        else if (const Do* scope = statement.as<Do>())
            collectEvidence(*scope->block, parameters, evidence, structuralNames, inLoop);
    }
}

void Namer::nameScope(Block& block, const std::vector<RcLocal>& parameters)
{
    ForbiddenMap forbiddenNames;
    const NameSet scopeGlobals = collectShadowingConstraints(block, forbiddenNames);
    forbidNamesForLocals(parameters, scopeGlobals, forbiddenNames);

    std::vector<RcLocal> declarations;
    LocalSet seen;
    for (const RcLocal& parameter : parameters)
        if (seen.insert(parameter).second)
            declarations.push_back(parameter);
    addDeclarations(block, declarations, seen);
    const LocalSet parameterSet(parameters.begin(), parameters.end());
    EvidenceMap evidence;
    std::unordered_map<RcLocal, std::string, RcLocalHash> structuralNames;
    collectEvidence(block, parameterSet, evidence, structuralNames, false);
    for (auto& [local, entry] : evidence)
    {
        if (entry.tableInitializer && entry.returned && entry.computedIndexWrites == 0 && entry.constantIndexWrites == 0)
            entry.roles.insert("result");
        if (entry.dynamicCallbackFields >= 2)
            entry.roles.insert("callbacks");
        if (entry.callbackSource && entry.directCalls > 0)
            entry.roles.insert("callback");
        if (entry.genericValue && entry.directCalls > 0)
        {
            entry.roles.clear();
            entry.roles.insert("callback");
        }
        if (entry.shape == "slots" && entry.constantIndexWrites > 0)
            entry.shape = "record";
        // loop-scoped: one computed write outside a loop is a cache
        if (entry.shape == "slots" && entry.computedIndexWritesInLoop > 0)
            entry.shape = "registers";
    }

    const auto lookup = [&](const RcLocal& local) {
        const auto it = evidence.find(local);
        return it == evidence.end() ? nullptr : &it->second;
    };
    const auto structural = [&](const RcLocal& local) {
        const auto it = structuralNames.find(local);
        return it == structuralNames.end() ? nullptr : &it->second;
    };
    const auto forbiddenFor = [&](const RcLocal& local) {
        const auto it = forbiddenNames.find(local);
        return it == forbiddenNames.end() ? nullptr : &it->second;
    };
    for (const RcLocal& parameter : parameters)
        assignName(parameter, "p", lookup(parameter), structural(parameter), forbiddenFor(parameter));

    std::vector<RcLocal> ordered;
    for (const RcLocal& local : declarations)
        if (!parameterSet.count(local))
            ordered.push_back(local);
    std::vector<int> tiers;
    tiers.reserve(ordered.size());
    for (const RcLocal& local : ordered)
        tiers.push_back(namingTier(local, lookup(local), structural(local)));
    std::vector<std::size_t> order(ordered.size());
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return tiers[a] < tiers[b]; });
    for (std::size_t i : order)
        assignName(ordered[i], "v", lookup(ordered[i]), structural(ordered[i]), forbiddenFor(ordered[i]));

    nameChildFunctions(block);
}

void Namer::nameClosure(const Closure& closure)
{
    if (!closure.function)
        return;
    NameSet upvalueNames;
    for (const Upvalue& upvalue : closure.upvalues)
    {
        const auto& name = upvalue.local.name();
        if (name && isValidIdentifier(*name))
            upvalueNames.insert(*name);
    }
    Function& function = *closure.function;
    if (function.isMethod && isTaken("self"))
        function.isMethod = false;
    const std::size_t outerCounter = counter_;
    counter_ = 1;
    auto outerSuffixes = std::move(nextSuffix_);
    nextSuffix_.clear();
    scopes_.push_back(std::move(upvalueNames));
    nameFunction(function);
    scopes_.pop_back();
    nextSuffix_ = std::move(outerSuffixes);
    counter_ = outerCounter;
}

void Namer::nameChildFunctions(Block& block)
{
    for (Statement& statement : block)
    {
        std::vector<Closure> children;
        traverseRvalues(statement, [&](RValue& value) {
            if (const Closure* closure = value.as<Closure>())
                children.push_back(*closure);
        });
        for (const Closure& closure : children)
            nameClosure(closure);
        forEachNestedBlockMut(statement, [&](Block& nested) { nameChildFunctions(nested); });
        if (Do* scope = statement.as<Do>())
            nameChildFunctions(*scope->block);
    }
}

} // namespace

void nameLocals(Block& block, bool renameAll)
{
    Namer(renameAll).nameScope(block, {});
}

} // namespace medal
