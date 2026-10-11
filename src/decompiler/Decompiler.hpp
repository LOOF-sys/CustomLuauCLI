// The embedded decompiler: a C++ port of Medal (luau-lifter, cfg, restructure
// and ast), turning Luau bytecode back into Luau source.
#pragma once

#include "AstPasses.hpp"
#include "Cfg.hpp"
#include "LuauBytecode.hpp"

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace medal
{

enum class DecompilePhase
{
    Deserialize,
    Lift,
    Ssa,
    Structure,
    SsaDestruction,
    Restructure,
    AstRecovery,
    Declaration,
    Link,
    Validate,
    Format,
    Unknown,
};

const char* decompilePhaseLabel(DecompilePhase phase);

class DecompileError : public std::runtime_error
{
public:
    DecompileError(DecompilePhase phase, std::optional<std::size_t> functionId, std::optional<std::size_t> instruction, std::string invariant,
        std::string detail);

    DecompilePhase phase;
    std::optional<std::size_t> functionId;
    std::optional<std::size_t> instruction;
    std::string invariant;
    std::string detail;
};

struct LiftedFunction
{
    cfg::Function function;
    std::vector<RcLocal> upvalues;
    // the closures this prototype creates, with the prototype each one runs
    std::vector<std::pair<FunctionPtr, std::size_t>> children;
};

// Lifts one prototype into a control-flow graph of statements. Throws
// DecompileError (phase Lift).
LiftedFunction liftPrototype(const luau::Chunk& chunk, std::size_t functionId);

// Everything after lifting for one function: SSA, structuring, SSA
// destruction, restructuring, expression recovery, declarations. The body,
// parameters and variadic flag are written into `target`. Throws
// DecompileError; the caller decides whether to stub the function.
void decompileLiftedFunction(const FunctionPtr& target, cfg::Function function, const std::vector<RcLocal>& upvaluesIn);

// Replaces a function's body after a phase gave up on it, keeping the
// signature: a comment names the phase and an `error` call makes running it
// fail loudly.
void stubUnrecoveredFunction(Function& function, const std::string& reason, std::size_t parameterCount, bool isVariadic);

// Rewrites each closure body's upvalue locals to the locals the closure
// captures, then promotes unambiguous debug names onto the captured locals.
void linkUpvalues(Block& body, const std::unordered_map<const Function*, std::vector<RcLocal>>& upvalues);

// The source-level passes that run on a whole linked body: residual set-list
// lowering, function syntax, naming, scope narrowing, declaration grouping.
// `mainUpvalues` are visible from the first statement.
std::string finishAndFormat(Block& body, const LocalSet& mainUpvalues);

struct DecompileOptions
{
    std::uint8_t encodeKey = 1;
};

// Decompiles a whole chunk. A function no pass can express is stubbed; the
// chunk fails only when the bytecode itself is invalid or the linked result
// cannot be expressed. Throws DecompileError.
std::string decompileBytecode(std::string_view bytecode, const DecompileOptions& options = {});

} // namespace medal
