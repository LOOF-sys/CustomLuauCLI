// Medal's `cfg::ssa`: construction, the structuring passes that run in SSA
// form (inline, structure_jumps, structure_conditionals), and destruction.
#pragma once

#include "Cfg.hpp"

#include <map>
#include <set>
#include <unordered_map>
#include <vector>

namespace medal::cfg
{

using LocalMap = std::unordered_map<RcLocal, RcLocal, RcLocalHash>;

// An insertion-ordered map (Rust's IndexMap) from a local.
template<class V>
class LocalIndexMap
{
public:
    V* find(const RcLocal& key)
    {
        const auto it = index_.find(key);
        return it == index_.end() ? nullptr : &entries_[it->second].second;
    }
    const V* find(const RcLocal& key) const
    {
        const auto it = index_.find(key);
        return it == index_.end() ? nullptr : &entries_[it->second].second;
    }
    bool contains(const RcLocal& key) const { return index_.count(key) != 0; }
    V& getOrInsert(const RcLocal& key, V value = V())
    {
        const auto it = index_.find(key);
        if (it != index_.end())
            return entries_[it->second].second;
        index_.emplace(key, entries_.size());
        entries_.emplace_back(key, std::move(value));
        return entries_.back().second;
    }
    std::vector<std::pair<RcLocal, V>>& entries() { return entries_; }
    const std::vector<std::pair<RcLocal, V>>& entries() const { return entries_; }
    std::size_t size() const { return entries_.size(); }
    bool empty() const { return entries_.empty(); }
    void clear()
    {
        entries_.clear();
        index_.clear();
    }

private:
    std::vector<std::pair<RcLocal, V>> entries_;
    std::unordered_map<RcLocal, std::size_t, RcLocalHash> index_;
};

using UpvalueGroups = LocalIndexMap<RcLocal>;

struct SsaConstruction
{
    std::size_t localCount = 0;
    std::vector<std::set<RcLocal>> localGroups;
    std::vector<std::pair<RcLocal, std::set<RcLocal>>> upvalueInGroups;
    std::vector<std::set<RcLocal>> upvaluePassedGroups;
};

SsaConstruction constructSsa(Function& function, const std::vector<RcLocal>& upvaluesIn);

bool removeUnnecessaryParams(Function& function, LocalMap& localMap);
void applyLocalMap(Function& function, const LocalMap& localMap);
void applyLocalMapToUpvalueGroups(UpvalueGroups& upvalueToGroup, const LocalMap& localMap);
RcLocal resolveLocalMap(const LocalMap& localMap, const RcLocal& local);

// inline.rs
bool inlineFunction(Function& function, const std::unordered_map<RcLocal, std::size_t, RcLocalHash>& localToGroup,
    const UpvalueGroups& upvalueToGroup);

// structuring.rs
bool structureJumps(Function& function, const Dominators& dominators);
bool structureConditionals(Function& function);

// destruct.rs
void destructSsa(Function& function, UpvalueGroups upvalueToGroup, std::set<RcLocal> upvaluesIn, std::size_t localCount);

} // namespace medal::cfg
