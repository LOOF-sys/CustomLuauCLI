// Ports of Medal's local_declarations.rs and binding_validation.rs.
//
// Declaration placement: every block (and every `if`, which owns two blocks)
// is a node of the lexical tree. A local is declared in the nearest common
// ancestor of the nodes that use it, before the first statement there that
// uses it or contains a use. Medal computes dominators over that tree; in a
// tree the dominator of a node is its parent, so this walks parents directly.
#include "AstPasses.hpp"

#include <algorithm>
#include <map>
#include <unordered_map>

namespace medal
{

namespace
{

class LocalDeclarer
{
public:
    void declare(const BlockPtr& root, const LocalSet& localsToIgnore);

private:
    struct Node
    {
        BlockPtr block; // null for an `if`, which owns its two arm blocks
        std::size_t statIndex = 0;
        std::optional<std::size_t> parent;
        std::vector<std::size_t> children;
        std::size_t depth = 0;
    };
    std::vector<Node> nodes_;
    std::vector<RcLocal> usageOrder_;
    std::unordered_map<RcLocal, std::map<std::size_t, std::size_t>, RcLocalHash> usages_;
    std::unordered_map<RcLocal, std::vector<std::size_t>, RcLocalHash> intrinsicScopeNodes_;
    std::unordered_map<RcLocal, std::vector<std::pair<std::size_t, std::size_t>>, RcLocalHash> intrinsicSites_;

    std::size_t addNode(BlockPtr block, std::size_t statIndex)
    {
        Node node;
        node.block = std::move(block);
        node.statIndex = statIndex;
        nodes_.push_back(std::move(node));
        return nodes_.size() - 1;
    }
    void addLexicalEdge(std::size_t parent, std::size_t child)
    {
        nodes_[parent].children.push_back(child);
        nodes_[child].parent = parent;
        nodes_[child].depth = nodes_[parent].depth + 1;
    }
    void recordUsage(const RcLocal& local, std::size_t node, std::size_t statIndex)
    {
        auto [it, inserted] = usages_.try_emplace(local);
        if (inserted)
            usageOrder_.push_back(local);
        auto [entry, fresh] = it->second.try_emplace(node, statIndex);
        if (!fresh)
            entry->second = std::min(entry->second, statIndex);
    }
    bool isInIntrinsicScope(const RcLocal& local, std::size_t node) const
    {
        const auto it = intrinsicScopeNodes_.find(local);
        if (it == intrinsicScopeNodes_.end())
            return false;
        std::optional<std::size_t> current = node;
        while (current)
        {
            if (std::find(it->second.begin(), it->second.end(), *current) != it->second.end())
                return true;
            current = nodes_[*current].parent;
        }
        return false;
    }
    bool isInIntrinsicSiteScope(const RcLocal& local, std::size_t node, std::size_t statIndex) const
    {
        const auto it = intrinsicSites_.find(local);
        if (it == intrinsicSites_.end())
            return false;
        for (const auto& [siteNode, siteIndex] : it->second)
        {
            if (node == siteNode)
            {
                if (statIndex >= siteIndex)
                    return true;
                continue;
            }
            // A child block's stored index is the statement that introduced
            // it, so the declaration is visible in later nested blocks only.
            std::size_t current = node;
            while (nodes_[current].parent)
            {
                const std::size_t parent = *nodes_[current].parent;
                if (parent == siteNode)
                {
                    if (nodes_[current].statIndex > siteIndex)
                        return true;
                    break;
                }
                current = parent;
            }
        }
        return false;
    }
    bool isAncestorOrSelf(std::size_t ancestor, std::size_t node) const
    {
        std::optional<std::size_t> current = node;
        while (current)
        {
            if (*current == ancestor)
                return true;
            current = nodes_[*current].parent;
        }
        return false;
    }
    std::size_t nearestCommonAncestor(std::size_t left, std::size_t right) const
    {
        while (nodes_[left].depth > nodes_[right].depth)
            left = *nodes_[left].parent;
        while (nodes_[right].depth > nodes_[left].depth)
            right = *nodes_[right].parent;
        while (left != right)
        {
            left = *nodes_[left].parent;
            right = *nodes_[right].parent;
        }
        return left;
    }

    std::size_t visit(const BlockPtr& block, std::size_t statIndex);
};

std::size_t LocalDeclarer::visit(const BlockPtr& block, std::size_t statIndex)
{
    const std::size_t node = addNode(block, statIndex);
    for (std::size_t index = 0; index < block->size(); ++index)
    {
        const Statement& statement = (*block)[index];
        if (const Class* cls = statement.as<Class>())
        {
            // The class statement declares its target at this site.
            intrinsicSites_[cls->target].emplace_back(node, index);
            for (const RcLocal* local : valuesRead(statement))
                recordUsage(*local, node, index);
        }
        else if (statement.is<GenericFor>() || statement.is<NumericFor>())
        {
            // bounds and iterators are evaluated in the enclosing scope; the
            // loop header declares its own locals
            for (const RcLocal* local : valuesRead(statement))
                recordUsage(*local, node, index);
        }
        else if (statement.is<Repeat>())
        {
            // a repeat condition shares the body's scope
        }
        else
        {
            for (const RcLocal* local : values(statement))
                recordUsage(*local, node, index);
        }

        if (const If* conditional = statement.as<If>())
        {
            const std::size_t ifNode = addNode(nullptr, index);
            addLexicalEdge(node, ifNode);
            const BlockPtr thenBlock = conditional->thenBlock;
            const BlockPtr elseBlock = conditional->elseBlock;
            const std::size_t thenNode = visit(thenBlock, index);
            addLexicalEdge(ifNode, thenNode);
            const std::size_t elseNode = visit(elseBlock, index);
            addLexicalEdge(ifNode, elseNode);
        }
        else if (const Do* scope = statement.as<Do>())
        {
            const BlockPtr child = scope->block;
            addLexicalEdge(node, visit(child, index));
        }
        else if (const While* loop = statement.as<While>())
        {
            const BlockPtr child = loop->block;
            addLexicalEdge(node, visit(child, index));
        }
        else if (const Repeat* repeat = statement.as<Repeat>())
        {
            const BlockPtr childBlock = repeat->block;
            const RValue condition = repeat->condition;
            const std::size_t child = visit(childBlock, index);
            addLexicalEdge(node, child);
            const std::size_t conditionIndex = childBlock->size();
            for (const RcLocal* local : valuesRead(condition))
                recordUsage(*local, child, conditionIndex);
        }
        else if (const NumericFor* numericFor = statement.as<NumericFor>())
        {
            const BlockPtr childBlock = numericFor->block;
            const RcLocal counter = numericFor->counter;
            const std::size_t child = visit(childBlock, index);
            addLexicalEdge(node, child);
            intrinsicScopeNodes_[counter].push_back(child);
        }
        else if (const GenericFor* genericFor = statement.as<GenericFor>())
        {
            const BlockPtr childBlock = genericFor->block;
            const std::vector<RcLocal> resLocals = genericFor->resLocals;
            const std::size_t child = visit(childBlock, index);
            addLexicalEdge(node, child);
            for (const RcLocal& local : resLocals)
                intrinsicScopeNodes_[local].push_back(child);
        }
    }
    return node;
}

void LocalDeclarer::declare(const BlockPtr& root, const LocalSet& localsToIgnore)
{
    // children get their depth when linked, which happens after their own
    // subtree was visited; recompute depths top-down once the tree is built
    const std::size_t rootNode = visit(root, 0);
    std::vector<std::size_t> stack{rootNode};
    nodes_[rootNode].depth = 0;
    while (!stack.empty())
    {
        const std::size_t node = stack.back();
        stack.pop_back();
        for (std::size_t child : nodes_[node].children)
        {
            nodes_[child].depth = nodes_[node].depth + 1;
            stack.push_back(child);
        }
    }

    std::map<Block*, std::pair<BlockPtr, std::map<std::size_t, std::vector<RcLocal>>>> declarations;
    for (const RcLocal& local : usageOrder_)
    {
        if (localsToIgnore.count(local))
            continue;
        std::vector<std::pair<std::size_t, std::size_t>> usages;
        for (const auto& [node, statIndex] : usages_[local])
            if (!isInIntrinsicScope(local, node) && !isInIntrinsicSiteScope(local, node, statIndex))
                usages.emplace_back(node, statIndex);
        if (usages.empty())
            continue;

        std::size_t node;
        std::size_t firstStatIndex;
        if (usages.size() == 1)
        {
            node = usages[0].first;
            firstStatIndex = usages[0].second;
        }
        else
        {
            std::size_t common = usages[0].first;
            for (std::size_t i = 1; i < usages.size(); ++i)
                common = nearestCommonAncestor(common, usages[i].first);
            std::optional<std::size_t> first;
            for (const auto& [usageNode, statIndex] : usages)
                if (usageNode == common)
                {
                    first = statIndex;
                    break;
                }
            for (std::size_t child : nodes_[common].children)
            {
                bool containsUsage = false;
                for (const auto& usage : usages)
                    if (isAncestorOrSelf(child, usage.first))
                    {
                        containsUsage = true;
                        break;
                    }
                if (containsUsage)
                    first = first ? std::min(*first, nodes_[child].statIndex) : nodes_[child].statIndex;
            }
            node = common;
            firstStatIndex = *first;
        }
        while (!nodes_[node].block)
        {
            firstStatIndex = nodes_[node].statIndex;
            node = *nodes_[node].parent;
        }
        auto& entry = declarations[nodes_[node].block.get()];
        entry.first = nodes_[node].block;
        auto& locals = entry.second[firstStatIndex];
        if (std::find(locals.begin(), locals.end(), local) == locals.end())
            locals.push_back(local);
    }

    for (auto& [address, entry] : declarations)
    {
        Block& block = *entry.first;
        for (auto it = entry.second.rbegin(); it != entry.second.rend(); ++it)
        {
            const std::size_t statIndex = it->first;
            std::vector<RcLocal>& locals = it->second;
            if (statIndex < block.size())
            {
                if (Assign* assign = block[statIndex].as<Assign>())
                {
                    bool allDeclared = true;
                    for (const LValue& value : assign->left)
                    {
                        const RcLocal* local = value.as<RcLocal>();
                        if (!local || std::find(locals.begin(), locals.end(), *local) == locals.end())
                        {
                            allDeclared = false;
                            break;
                        }
                    }
                    if (allDeclared)
                    {
                        locals.erase(std::remove_if(locals.begin(), locals.end(),
                                         [&](const RcLocal& local) {
                                             for (const LValue& value : assign->left)
                                                 if (*value.as<RcLocal>() == local)
                                                     return true;
                                             return false;
                                         }),
                            locals.end());
                        assign->prefix = true;
                    }
                }
            }
            if (!locals.empty())
            {
                Assign declaration;
                for (const RcLocal& local : locals)
                    declaration.left.push_back(LValue(local));
                declaration.prefix = true;
                block.insert(block.begin() + static_cast<std::ptrdiff_t>(std::min(statIndex, block.size())), Statement(std::move(declaration)));
            }
        }
    }
}

// ------------------------------------------------------------------ binding_validation.rs

class BindingValidator
{
public:
    explicit BindingValidator(const LocalSet& initiallyVisible)
        : visible_(initiallyVisible)
    {
    }
    void validateBlock(const Block& block);

private:
    LocalSet visible_;
    std::vector<RcLocal> scopedDeclarations_;

    [[noreturn]] static void error(const RcLocal& local, const char* access, std::size_t statement)
    {
        throw BindingResolutionError(std::string(access) + " of local " + local.display() + " does not resolve in lexical scope at statement " +
                                     std::to_string(statement));
    }
    void requireVisible(const LocalRefs& locals, const char* access, std::size_t statement) const
    {
        for (const RcLocal* local : locals)
            if (!visible_.count(*local))
                error(*local, access, statement);
    }
    void declareLocal(const RcLocal& local, std::size_t statement)
    {
        if (!visible_.insert(local).second)
            error(local, "Declaration", statement);
        scopedDeclarations_.push_back(local);
    }
    void restoreScope(std::size_t marker)
    {
        for (std::size_t i = marker; i < scopedDeclarations_.size(); ++i)
            visible_.erase(scopedDeclarations_[i]);
        scopedDeclarations_.resize(marker);
    }
    template<class F>
    void scoped(F&& body)
    {
        const std::size_t marker = scopedDeclarations_.size();
        try
        {
            body();
        }
        catch (...)
        {
            restoreScope(marker);
            throw;
        }
        restoreScope(marker);
    }
    void validateAssign(const Assign& assign, std::size_t statement);
};

void BindingValidator::validateAssign(const Assign& assign, std::size_t statement)
{
    if (!assign.prefix)
    {
        requireVisible(valuesRead(assign), "Read", statement);
        requireVisible(valuesWritten(assign), "Write", statement);
        return;
    }
    LocalSet declarations;
    for (const LValue& value : assign.left)
        if (const RcLocal* local = value.as<RcLocal>())
            declarations.insert(*local);
    for (const LValue& value : assign.left)
        requireVisible(valuesRead(value), "Read", statement);
    for (const RValue& value : assign.right)
        for (const RcLocal* local : valuesRead(value))
        {
            const bool recursiveLocalFunction = value.is<Closure>() && declarations.count(*local);
            if (!visible_.count(*local) && !recursiveLocalFunction)
                error(*local, "Read", statement);
        }
    for (const RcLocal& local : declarations)
        declareLocal(local, statement);
}

void BindingValidator::validateBlock(const Block& block)
{
    for (std::size_t index = 0; index < block.size(); ++index)
    {
        const Statement& statement = block[index];
        if (const Assign* assign = statement.as<Assign>())
            validateAssign(*assign, index);
        else if (const Class* cls = statement.as<Class>())
        {
            declareLocal(cls->target, index);
            requireVisible(valuesRead(statement), "Read", index);
        }
        else if (const If* conditional = statement.as<If>())
        {
            requireVisible(valuesRead(conditional->condition), "Read", index);
            scoped([&] { validateBlock(*conditional->thenBlock); });
            scoped([&] { validateBlock(*conditional->elseBlock); });
        }
        else if (const Do* scope = statement.as<Do>())
            scoped([&] { validateBlock(*scope->block); });
        else if (const While* loop = statement.as<While>())
        {
            requireVisible(valuesRead(loop->condition), "Read", index);
            scoped([&] { validateBlock(*loop->block); });
        }
        else if (const Repeat* repeat = statement.as<Repeat>())
            scoped([&] {
                validateBlock(*repeat->block);
                requireVisible(valuesRead(repeat->condition), "Read", index);
            });
        else if (const NumericFor* numericFor = statement.as<NumericFor>())
        {
            requireVisible(valuesRead(statement), "Read", index);
            scoped([&] {
                declareLocal(numericFor->counter, index);
                validateBlock(*numericFor->block);
            });
        }
        else if (const GenericFor* genericFor = statement.as<GenericFor>())
        {
            requireVisible(valuesRead(statement), "Read", index);
            scoped([&] {
                for (const RcLocal& local : genericFor->resLocals)
                    declareLocal(local, index);
                validateBlock(*genericFor->block);
            });
        }
        else
        {
            requireVisible(valuesRead(statement), "Read", index);
            requireVisible(valuesWritten(statement), "Write", index);
        }
    }
}

} // namespace

void declareLocals(const BlockPtr& block, const LocalSet& initiallyVisible)
{
    LocalDeclarer().declare(block, initiallyVisible);
}

void validateBindings(const Block& block, const LocalSet& initiallyVisible)
{
    BindingValidator(initiallyVisible).validateBlock(block);
}

} // namespace medal
