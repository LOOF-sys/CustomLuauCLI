#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace medal {

enum class BytecodeFormat {
    Auto,
    Lua51,
    Luau,
};

enum class OutputMode {
    Decompiled,
    Disassembly,
    Both,
};

enum class DiagnosticSeverity {
    Note,
    Warning,
    Error,
};

struct Diagnostic {
    DiagnosticSeverity severity{DiagnosticSeverity::Error};
    std::string code;
    std::string message;
    std::size_t offset{};
    std::size_t function_index{static_cast<std::size_t>(-1)};
    std::int64_t program_counter{-1};
};

struct Limits {
    std::size_t max_input_bytes{64u * 1024u * 1024u};
    std::size_t max_functions{65'536};
    std::size_t max_instructions_per_function{8'000'000};
    std::size_t max_constants_per_function{2'000'000};
    std::size_t max_strings{2'000'000};
    std::size_t max_string_bytes{64u * 1024u * 1024u};
    std::size_t max_recursion_depth{512};
    std::size_t max_total_items{20'000'000};
};

// Optional, sparse facts observed while executing the same serialized Luau
// chunk.  A hint refines only the matching CALL instruction; absence of a hint
// never means that a call or path does not exist.  This is important for
// tracers that begin at a symbolization trap or otherwise observe only part of
// a program's execution.
struct RuntimeCallHint {
    std::size_t function_index{static_cast<std::size_t>(-1)};
    std::uint32_t program_counter{};
    std::int32_t argument_count{-1};
    std::int32_t return_count{-1};
    std::uint64_t observations{};
    std::string resolved_callee;
    bool resolved_callee_conflicted{};
};

// Sparse symbolization annotations observed at positions in a complete dynamic
// execution stream. The emitter writes each annotation as a line comment
// immediately after the matching instruction.
struct RuntimeSymbolizationAnnotation {
    std::uint64_t stream_index{};
    std::string text;
};

// Concrete register state observed immediately after an instruction in a
// dynamic execution stream. The payload contains the double bit pattern,
// integer/boolean value, interned string index, or table identity depending on
// kind. Keeping the record fixed-width avoids storing a std::string per write
// in traces containing millions of instructions.
enum class RuntimeValueKind : std::uint8_t {
    Nil,
    Boolean,
    Number,
    Integer,
    String,
    Table,
};

struct RuntimeRegisterValue {
    std::uint64_t stream_index{};
    std::uint64_t payload{};
    std::uint32_t register_index{};
    RuntimeValueKind kind{RuntimeValueKind::Nil};
};
static_assert(sizeof(RuntimeRegisterValue) == 24);

struct DecompileOptions {
    BytecodeFormat format{BytecodeFormat::Auto};
    OutputMode output_mode{OutputMode::Decompiled};

    // Luau opcode decoding uses decoded = encoded * key (mod 256).
    // Official/open-source chunks use 1; 203 is retained for compatibility with the original Medal workflow.
    std::uint8_t luau_opcode_key{1};

    bool include_banner{true};
    bool include_diagnostics_as_comments{true};
    bool include_instruction_comments{false};
    bool preserve_debug_names{true};
    bool prefer_structured_control_flow{true};
    bool allow_state_machine_fallback{true};
    bool strict{false};

    // Optional cooperative cancellation hook.  Parsers and emitters poll this
    // during large loops and abort without publishing partial source when it
    // becomes true.
    std::function<bool()> cancellation_requested;

    // Optional coarse progress hook for very large locally generated chunks.
    // The stage text is stable for the duration of a call; current/total are
    // work-item counts, not byte offsets unless the stage says otherwise.
    std::function<void(std::string_view stage, std::size_t current, std::size_t total)>
        progress_callback;

    // Sparse runtime evidence.  Static bytecode analysis remains the baseline
    // for the complete function and these records are used only when all
    // observations for a call site agreed on the dynamic widths.
    std::vector<RuntimeCallHint> runtime_call_hints;

    // Direct symbol-creation triggers, indexed into the
    // ExecutionStreamInstruction vector.
    std::vector<RuntimeSymbolizationAnnotation> runtime_symbolization_annotations;

    // Optional concrete post-instruction values. Strings are interned in the
    // companion array; table payloads are stable VM pointer identities and are
    // materialized as persistent address-keyed proxy tables by the emitter.
    std::span<const RuntimeRegisterValue> runtime_register_values;
    std::span<const std::string> runtime_value_strings;

    Limits limits{};
};

struct ExecutionSliceInstruction {
    std::uint64_t sequence{};
    std::size_t function_index{static_cast<std::size_t>(-1)};
    std::uint32_t program_counter{};
    std::uint32_t thread_id{};
    std::uint32_t frame_serial{};
};

// One instruction from a complete dynamic execution stream. Vector order is
// execution order; unlike ExecutionSliceInstruction, repeated PCs are
// intentionally retained.
struct ExecutionStreamInstruction {
    std::uint32_t frame_serial{};
    std::uint32_t function_index{};
    std::uint32_t program_counter{};
};
static_assert(sizeof(ExecutionStreamInstruction) == 12);

struct DecompileResult {
    bool success{};
    BytecodeFormat detected_format{BytecodeFormat::Auto};
    std::string source;
    std::string disassembly;
    std::vector<Diagnostic> diagnostics;
};

[[nodiscard]] DecompileResult decompile(
    std::span<const std::byte> bytecode,
    const DecompileOptions& options = {}
);

[[nodiscard]] DecompileResult decompile(
    std::span<const std::uint8_t> bytecode,
    const DecompileOptions& options = {}
);

// Decompile only the newly discovered instructions in an observed Luau execution slice.
// The resulting source contains non-invoked helper functions, one per VM frame,
// and therefore does not replay the script as a side effect of opening the file.
[[nodiscard]] DecompileResult decompile_luau_execution_slice(
    std::span<const std::uint8_t> bytecode,
    std::span<const ExecutionSliceInstruction> instructions,
    const DecompileOptions& options = {}
);

// Emit a clean, cumulative, instruction-by-instruction dynamic decompilation.
// No prototype helper functions or per-instruction observation comments are
// added. Return operations are retained as --[[return]] markers without
// terminating the remaining logged stream.
[[nodiscard]] DecompileResult decompile_luau_execution_stream(
    std::span<const std::uint8_t> bytecode,
    std::span<const ExecutionStreamInstruction> instructions,
    const DecompileOptions& options = {}
);

// Streaming equivalent for very large cumulative logs. Source is written
// incrementally to output and is not duplicated in DecompileResult::source.
[[nodiscard]] DecompileResult decompile_luau_execution_stream_to(
    std::span<const std::uint8_t> bytecode,
    std::span<const ExecutionStreamInstruction> instructions,
    std::ostream& output,
    const DecompileOptions& options = {}
);

[[nodiscard]] std::string_view version() noexcept;
[[nodiscard]] std::string_view format_name(BytecodeFormat format) noexcept;
[[nodiscard]] std::string_view severity_name(DiagnosticSeverity severity) noexcept;

} // namespace medal
