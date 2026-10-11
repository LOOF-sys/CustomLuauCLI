// Register-chain coalescing (an addition, not part of Medal).
//
// SSA construction gives every write to a register a local of its own, and
// SSA destruction only merges the ones phi copies tie together. Straight-line
// code that keeps reassigning one variable,
//
//     x = x + t[x]
//     x = x * t[x]
//
// therefore comes back as a fresh local per write. That is noisier than the
// source, and on unrolled VM code (an obfuscator's `InstPtr = InstPtr + 1`
// repeated hundreds of times) it exceeds Luau's 200-local limit, so the output
// no longer compiles.
//
// This pass merges B into A when B is the next value of A's register:
//   - A and B came from the same original register;
//   - B is assigned exactly once, by `B = <expr reading A>`, at index j of a
//     block D;
//   - every reference to A is a top-level reference in D at or before j, and
//     the first one is a write that does not read A (A is not live into D);
//   - neither is captured by a closure or protected (an upvalue, a parameter,
//     a local a dispatcher carries between cases).
// Then A is dead after j, B's reads are all dominated by j, and any path from
// a write of A to a read of B passes through j, so one variable can hold both.
#include "AstPasses.hpp"

#include <algorithm>
#include <map>

namespace medal
{

namespace
{

struct Position
{
    const Block* block = nullptr;
    std::size_t index = 0;
};

class Coalescer
{
public:
    Coalescer(const std::unordered_map<RcLocal, std::size_t, RcLocalHash>& localToGroup, const LocalSet& protectedLocals)
        : localToGroup_(localToGroup)
        , protected_(protectedLocals)
    {
    }

    std::size_t run(Block& body)
    {
        scan(body);
        coalesce(body);
        if (parent_.empty())
            return 0;
        std::unordered_map<RcLocal, RcLocal, RcLocalHash> renames;
        for (const auto& [local, ignored] : parent_)
            renames.emplace(local, root(local));
        replaceLocals(body, renames);
        return renames.size();
    }

private:
    const std::unordered_map<RcLocal, std::size_t, RcLocalHash>& localToGroup_;
    const LocalSet& protected_;
    std::unordered_map<RcLocal, std::vector<Position>, RcLocalHash> positions_;
    std::unordered_map<RcLocal, std::size_t, RcLocalHash> writes_;
    LocalSet captured_;
    std::unordered_map<RcLocal, RcLocal, RcLocalHash> parent_;

    RcLocal root(RcLocal local) const
    {
        for (auto it = parent_.find(local); it != parent_.end(); it = parent_.find(local))
            local = it->second;
        return local;
    }

    void scan(const Block& block)
    {
        for (std::size_t index = 0; index < block.size(); ++index)
        {
            const Statement& statement = block[index];
            for (const RcLocal* local : valuesRead(statement))
                positions_[*local].push_back({&block, index});
            for (const RcLocal* local : valuesWritten(statement))
            {
                positions_[*local].push_back({&block, index});
                ++writes_[*local];
            }
            Statement& mutableStatement = const_cast<Statement&>(statement);
            traverseRvalues(mutableStatement, [&](RValue& value) {
                if (const Closure* closure = value.as<Closure>())
                    for (const Upvalue& upvalue : closure->upvalues)
                        captured_.insert(upvalue.local);
            });
            forEachNestedBlock(statement, [&](const Block& nested) { scan(nested); });
            if (const Do* scope = statement.as<Do>())
                scan(*scope->block);
        }
    }

    bool eligible(const RcLocal& local) const { return !captured_.count(local) && !protected_.count(local) && localToGroup_.count(local); }

    bool readsLocal(const Statement& statement, const RcLocal& target) const
    {
        for (const RcLocal* local : valuesRead(statement))
            if (root(*local) == target)
                return true;
        return false;
    }

    bool namesCompatible(const RcLocal& a, const RcLocal& b) const
    {
        const auto& nameA = a.name();
        const auto& nameB = b.name();
        return !nameA || !nameB || *nameA == *nameB;
    }

    void coalesce(const Block& block)
    {
        for (std::size_t j = 0; j < block.size(); ++j)
        {
            const Statement& statement = block[j];
            forEachNestedBlock(statement, [&](const Block& nested) { coalesce(nested); });
            if (const Do* scope = statement.as<Do>())
                coalesce(*scope->block);

            const Assign* assign = statement.as<Assign>();
            if (!assign || assign->prefix || assign->parallel || assign->left.size() != 1 || assign->right.size() != 1)
                continue;
            const RcLocal* target = assign->left[0].as<RcLocal>();
            if (!target || parent_.count(*target) || !eligible(*target) || writes_[*target] != 1)
                continue;
            const RcLocal b = *target;
            const std::size_t group = localToGroup_.at(b);
            for (const RcLocal* read : valuesRead(assign->right[0]))
            {
                if (!eligible(*read) || localToGroup_.at(*read) != group)
                    continue;
                const RcLocal a = root(*read);
                if (a == b || !eligible(a) || !namesCompatible(a, b))
                    continue;
                const auto& aPositions = positions_[a];
                std::size_t first = j;
                bool confined = true;
                for (const Position& position : aPositions)
                {
                    if (position.block != &block || position.index > j)
                    {
                        confined = false;
                        break;
                    }
                    first = std::min(first, position.index);
                }
                if (!confined || first == j)
                    continue;
                // A must not be live into the block: its first reference is a
                // write that does not also read it
                const Statement& firstStatement = block[first];
                bool writesA = false;
                for (const RcLocal* written : valuesWritten(firstStatement))
                    writesA |= root(*written) == a;
                if (!writesA || readsLocal(firstStatement, a))
                    continue;
                parent_[b] = a;
                auto& merged = positions_[a];
                const auto& bPositions = positions_[b];
                merged.insert(merged.end(), bPositions.begin(), bPositions.end());
                writes_[a] += 1;
                if (!a.name() && b.name())
                    a.name() = b.name();
                break;
            }
        }
    }
};

} // namespace

std::size_t coalesceRegisterChains(Block& body, const std::unordered_map<RcLocal, std::size_t, RcLocalHash>& localToGroup, const LocalSet& protectedLocals)
{
    return Coalescer(localToGroup, protectedLocals).run(body);
}

} // namespace medal
