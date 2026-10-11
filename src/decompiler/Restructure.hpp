// Medal's `restructure` crate: collapses a function's control-flow graph,
// once it is out of SSA form, into structured Luau statements (if, while,
// repeat, numeric and generic for, break, continue). A graph that does not
// collapse is lowered to a state-machine dispatcher instead.
#pragma once

#include "Cfg.hpp"

namespace medal::restructure
{

// Post-dominators: dominators of the reversed graph from a fake exit every
// terminating block flows into. The fake node is added and removed again, so
// the graph's free-slot order changes the way petgraph's does.
Dominators postDominators(cfg::CfgGraph& graph);

// `externalLocals` are the parameters and upvalues: bound outside the body,
// so the dispatcher fallback never declares them again.
// `dispatchCarried`, when given, receives the locals a dispatcher fallback
// carries between cases; the expression passes must leave them alone.
Block lift(cfg::Function function, const cfg::RecoveryFacts& recovery, const std::vector<RcLocal>& externalLocals = {},
    std::vector<RcLocal>* dispatchCarried = nullptr);

} // namespace medal::restructure
