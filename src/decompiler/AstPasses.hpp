// Medal's AST recovery passes: what runs on the structured block a function
// restructures to, before and after locals are declared and named.
#pragma once

#include "Ast.hpp"

#include <functional>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace medal
{

using LocalSet = std::set<RcLocal>;

// Runs `visit` over every block nested directly inside `statement` (if arms
// and loop bodies; Medal leaves `do` blocks out of these walks).
template<class F>
void forEachNestedBlock(const Statement& statement, F&& visit)
{
    if (const auto* conditional = statement.as<If>())
    {
        visit(static_cast<const Block&>(*conditional->thenBlock));
        visit(static_cast<const Block&>(*conditional->elseBlock));
    }
    else if (const auto* loop = statement.as<While>())
        visit(static_cast<const Block&>(*loop->block));
    else if (const auto* repeat = statement.as<Repeat>())
        visit(static_cast<const Block&>(*repeat->block));
    else if (const auto* numericFor = statement.as<NumericFor>())
        visit(static_cast<const Block&>(*numericFor->block));
    else if (const auto* genericFor = statement.as<GenericFor>())
        visit(static_cast<const Block&>(*genericFor->block));
}

template<class F>
void forEachNestedBlockMut(Statement& statement, F&& visit)
{
    if (auto* conditional = statement.as<If>())
    {
        visit(*conditional->thenBlock);
        visit(*conditional->elseBlock);
    }
    else if (auto* loop = statement.as<While>())
        visit(*loop->block);
    else if (auto* repeat = statement.as<Repeat>())
        visit(*repeat->block);
    else if (auto* numericFor = statement.as<NumericFor>())
        visit(*numericFor->block);
    else if (auto* genericFor = statement.as<GenericFor>())
        visit(*genericFor->block);
}

bool containsLocal(const LocalRefs& refs, const RcLocal& local);

// A statement enclosing the block a pass is working in: the block that holds
// it and its index there. Passes keep these outermost first.
struct EnclosingStatement
{
    Block* block = nullptr;
    std::size_t index = 0;
};

// How often each local is read anywhere in a function body (`do` blocks
// included; a closure counts through the upvalues it captures), and whether
// a goto can reach code out of block order.
struct LocalReadFacts
{
    std::unordered_map<RcLocal, std::size_t, RcLocalHash> counts;
    bool hasGoto = false;
};
LocalReadFacts collectLocalReads(const Block& block);

// Whether the one read of `target` after block[index], which assigns it, is
// the only read control can reach from that assignment. `facts` may be stale
// as long as reads were only removed since.
bool onlyReachableRead(
    const Block& block, std::size_t index, const RcLocal& target, const std::vector<EnclosingStatement>& enclosing, const LocalReadFacts& facts);

// replace_locals.rs
void replaceLocals(Block& block, const std::unordered_map<RcLocal, RcLocal, RcLocalHash>& map);

// alias_elimination.rs
void collectReferenceCaptures(Block& block, LocalSet& protectedLocals);
std::size_t eliminateAliasesWithProtected(Block& block, const std::vector<RcLocal>& protectedLocals);

// slot_folding.rs
std::size_t foldTableSlots(Block& block, const std::vector<RcLocal>& protectedLocals);

// expression_recovery.rs
struct ExpressionRecovery
{
    std::size_t conditionals = 0;
    std::size_t shortCircuits = 0;
    std::size_t inlinedTemporaries = 0;
};
ExpressionRecovery recoverExpressionsWithProtected(Block& block, const std::vector<RcLocal>& protectedLocals);

// AstCoalesce.cpp (not in Medal): merges a register's straight-line
// reassignment chain back into one local
std::size_t coalesceRegisterChains(Block& body, const std::unordered_map<RcLocal, std::size_t, RcLocalHash>& localToGroup,
    const LocalSet& protectedLocals);

// control_flow_cleanup.rs
void cleanupControlFlow(Block& block);

// local_declarations.rs
void declareLocals(const BlockPtr& block, const LocalSet& initiallyVisible);

// binding_validation.rs
class BindingResolutionError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};
// throws BindingResolutionError
void validateBindings(const Block& block, const LocalSet& initiallyVisible);

// set_list_lowering.rs
void lowerResidualSetLists(Block& block);
void dropUnfilledTableSlots(Block& block);

// function_recovery.rs
void recoverFunctionSyntax(Block& block);

// name_flow.rs
void propagateParameterNames(Block& block);

// name_locals.rs
void nameLocals(Block& block, bool renameAll);

// scope_narrowing.rs
void narrowLocalScopes(Block& block);

// local_grouping.rs
void combineLocalDeclarations(Block& block);

} // namespace medal
