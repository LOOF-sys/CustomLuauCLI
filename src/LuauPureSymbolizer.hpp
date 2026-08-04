#pragma once

#include "LuauSymbolizer.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

struct lua_Debug;
struct lua_State;

struct PureSymbolizerConfig
{
    bool writeDisassembly = false;
    bool decompileFinalAssembly = false;
    bool llvmEndOptimization = false;
    std::filesystem::path traceOutputPath = "symbolization-pure.bin";
    std::filesystem::path disassemblyOutputPath = "symbolization-pure.luauasm";
};

// A deliberately narrow execution tracer. Unlike LuauSymbolizer, this class
// never snapshots registers, values, tables, or symbolic provenance. Each VM
// callback appends one compact binary instruction record to a buffered file;
// text conversion and decompilation happen only after the VM has stopped.
class LuauPureSymbolizer
{
public:
    explicit LuauPureSymbolizer(PureSymbolizerConfig config);
    ~LuauPureSymbolizer();

    LuauPureSymbolizer(const LuauPureSymbolizer&) = delete;
    LuauPureSymbolizer& operator=(const LuauPureSymbolizer&) = delete;

    void captureNativeEnvironment(lua_State* state);

    bool start(
        lua_State* thread,
        std::string_view chunkName,
        std::string_view compiledBytecode,
        std::string& error
    );
    void onStep(lua_State* thread, lua_Debug* debug) noexcept;
    void onThread(lua_State* parent, lua_State* thread) noexcept;
    void finish(int status, std::string_view errorMessage, bool timedOut = false) noexcept;

    // Decodes the disk-backed trace only after execution. The returned shape
    // is shared with the existing Medal/LLVM final-assembly pipeline.
    [[nodiscard]] RuntimeDecompileSnapshot takeDecompileSnapshot();

    // Reads only the immutable chunk and final metadata. Autonomous replay and
    // optimized static decompilation do not consume the potentially enormous
    // execution-record vector, so they must not materialize it in RAM.
    [[nodiscard]] RuntimeDecompileSnapshot takeBytecodeSnapshot();

    // Scans the packed trace and retains only the unique executed prototype/PC
    // locations. This is the first-stage instrumentation input to bytecode IR.
    [[nodiscard]] RuntimeDecompileSnapshot takeInstrumentedBytecodeSnapshot();

    [[nodiscard]] std::uint64_t instructionCount() const noexcept;
    [[nodiscard]] bool traceArtifactAvailable() const noexcept;
    [[nodiscard]] bool disassemblyArtifactAvailable() const noexcept;
    [[nodiscard]] const std::string& artifactError() const noexcept;
    [[nodiscard]] const std::filesystem::path& traceOutputPath() const noexcept;
    [[nodiscard]] const std::filesystem::path& disassemblyOutputPath() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
