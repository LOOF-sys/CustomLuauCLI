// A port of Medal's control_flow_cleanup.rs (the Luau half; the Lua 5.1
// continue lowering is not needed here): constant conditions resolved, empty
// branches normalised, terminating branches flattened into guards, loop tail
// guards turned into `continue`, and a trailing negated comparison turned
// back into an early return.
#include "AstPasses.hpp"

namespace medal
{

namespace
{

RValue invertCondition(RValue condition)
{
    if (Unary* unary = condition.as<Unary>(); unary && unary->operation == UnaryOperation::Not)
    {
        RValue inner = std::move(*unary->value);
        return inner;
    }
    // Reducing folds the negation into the operator wherever that is exact.
    return reduceCondition(RValue(Unary(std::move(condition), UnaryOperation::Not)));
}

void invertConditionInPlace(RValue& condition)
{
    RValue original = std::move(condition);
    condition = invertCondition(std::move(original));
}

bool blockTerminates(const Block& block);

bool statementTerminates(const Statement& statement)
{
    if (statement.is<Return>() || statement.is<Break>() || statement.is<Continue>() || statement.is<Goto>())
        return true;
    if (const If* conditional = statement.as<If>())
        return !conditional->elseBlock->empty() && blockTerminates(*conditional->thenBlock) && blockTerminates(*conditional->elseBlock);
    return false;
}

bool blockTerminates(const Block& block)
{
    for (auto it = block.rbegin(); it != block.rend(); ++it)
        if (!it->is<Comment>() && !it->is<Empty>())
            return statementTerminates(*it);
    return false;
}

void cleanBlock(Block& block, bool loopBody, bool allowContinue);

void cleanStatement(Statement& statement, bool allowContinue)
{
    traverseRvalues(statement, [&](RValue& value) {
        if (auto* closure = value.as<Closure>(); closure && closure->function)
            cleanBlock(closure->function->body, false, allowContinue);
    });
    if (If* conditional = statement.as<If>())
    {
        cleanBlock(*conditional->thenBlock, false, allowContinue);
        cleanBlock(*conditional->elseBlock, false, allowContinue);
    }
    else if (While* loop = statement.as<While>())
        cleanBlock(*loop->block, true, allowContinue);
    else if (Repeat* repeat = statement.as<Repeat>())
        cleanBlock(*repeat->block, true, allowContinue);
    else if (NumericFor* numericFor = statement.as<NumericFor>())
        cleanBlock(*numericFor->block, true, allowContinue);
    else if (GenericFor* genericFor = statement.as<GenericFor>())
        cleanBlock(*genericFor->block, true, allowContinue);
}

// A branch guarded by a side-effect-free constant decides nothing: the
// selected arm belongs in the surrounding block.
void resolveConstantConditions(Block& block)
{
    std::size_t index = 0;
    while (index < block.size())
    {
        const If* conditional = block[index].as<If>();
        if (!conditional)
        {
            ++index;
            continue;
        }
        const RValue reduced = reduceCondition(conditional->condition);
        const Literal* literal = reduced.as<Literal>();
        if (!literal || !literal->isBoolean() || hasSideEffects(conditional->condition))
        {
            ++index;
            continue;
        }
        Block& chosen = literal->boolean ? *conditional->thenBlock : *conditional->elseBlock;
        Block selected = std::move(chosen);
        chosen = Block();
        const std::size_t takenCount = selected.size();
        block.erase(block.begin() + static_cast<std::ptrdiff_t>(index));
        block.insert(block.begin() + static_cast<std::ptrdiff_t>(index), std::make_move_iterator(selected.begin()),
            std::make_move_iterator(selected.end()));
        index += takenCount;
    }
}

void normalizeEmptyBranches(Block& block)
{
    std::size_t index = 0;
    while (index < block.size())
    {
        If* conditional = block[index].as<If>();
        if (!conditional)
        {
            ++index;
            continue;
        }
        const bool thenEmpty = conditional->thenBlock->empty();
        const bool elseEmpty = conditional->elseBlock->empty();
        if (thenEmpty && elseEmpty && !hasSideEffects(conditional->condition))
        {
            block.erase(block.begin() + static_cast<std::ptrdiff_t>(index));
            continue;
        }
        if (thenEmpty && !elseEmpty)
        {
            invertConditionInPlace(conditional->condition);
            std::swap(conditional->thenBlock, conditional->elseBlock);
        }
        ++index;
    }
}

void flattenTerminalBranches(Block& block)
{
    std::size_t index = 0;
    while (index < block.size())
    {
        std::optional<Block> moved;
        if (If* conditional = block[index].as<If>())
        {
            const bool thenTerminates = blockTerminates(*conditional->thenBlock);
            const bool elseTerminates = blockTerminates(*conditional->elseBlock);
            if (!conditional->elseBlock->empty())
            {
                if (thenTerminates)
                {
                    moved = std::move(*conditional->elseBlock);
                    *conditional->elseBlock = Block();
                }
                else if (elseTerminates)
                {
                    invertConditionInPlace(conditional->condition);
                    std::swap(conditional->thenBlock, conditional->elseBlock);
                    moved = std::move(*conditional->elseBlock);
                    *conditional->elseBlock = Block();
                }
            }
        }
        if (moved)
            block.insert(block.begin() + static_cast<std::ptrdiff_t>(index + 1), std::make_move_iterator(moved->begin()),
                std::make_move_iterator(moved->end()));
        ++index;
    }
}

bool recoverLoopTailGuard(Block& block)
{
    if (block.empty())
        return false;
    If* conditional = block.back().as<If>();
    if (!conditional)
        return false;
    const Block& thenBlock = *conditional->thenBlock;
    bool complexBody = thenBlock.size() >= 2;
    for (const Statement& statement : thenBlock)
        if (statement.is<If>() || statement.is<While>() || statement.is<Repeat>() || statement.is<NumericFor>() || statement.is<GenericFor>())
            complexBody = true;
    if (!conditional->elseBlock->empty() || thenBlock.empty() || blockTerminates(thenBlock) || !complexBody)
        return false;
    invertConditionInPlace(conditional->condition);
    Block body = std::move(*conditional->thenBlock);
    *conditional->thenBlock = Block();
    conditional->thenBlock->push_back(Continue{});
    block.insert(block.end(), std::make_move_iterator(body.begin()), std::make_move_iterator(body.end()));
    return true;
}

// A trailing `if not (a < b) then body end` came from branch inversion; as
// the last statement of a function it is an early return.
bool recoverTrailingComparisonGuard(Block& block)
{
    if (block.empty())
        return false;
    If* conditional = block.back().as<If>();
    if (!conditional || !conditional->elseBlock->empty())
        return false;
    const Unary* unary = conditional->condition.as<Unary>();
    if (!unary || unary->operation != UnaryOperation::Not)
        return false;
    const Binary* binary = unary->value->as<Binary>();
    if (!binary || (binary->operation != BinaryOperation::LessThan && binary->operation != BinaryOperation::LessThanOrEqual &&
                       binary->operation != BinaryOperation::GreaterThan && binary->operation != BinaryOperation::GreaterThanOrEqual))
        return false;
    if (conditional->thenBlock->empty() || blockTerminates(*conditional->thenBlock))
        return false;
    invertConditionInPlace(conditional->condition);
    Block body = std::move(*conditional->thenBlock);
    *conditional->thenBlock = Block();
    conditional->thenBlock->push_back(Return{});
    block.insert(block.end(), std::make_move_iterator(body.begin()), std::make_move_iterator(body.end()));
    return true;
}

void cleanBlock(Block& block, bool loopBody, bool allowContinue)
{
    while (true)
    {
        for (Statement& statement : block)
            cleanStatement(statement, allowContinue);
        resolveConstantConditions(block);
        normalizeEmptyBranches(block);
        flattenTerminalBranches(block);
        if (!loopBody || !allowContinue || !recoverLoopTailGuard(block))
            break;
    }
}

} // namespace

void cleanupControlFlow(Block& block)
{
    cleanBlock(block, false, true);
    while (recoverTrailingComparisonGuard(block))
    {
    }
}

} // namespace medal
