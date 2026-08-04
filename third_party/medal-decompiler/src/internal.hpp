#pragma once

#include <medal/decompiler.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <iosfwd>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace medal::detail {

constexpr std::size_t no_index = std::numeric_limits<std::size_t>::max();

enum class VmKind {
    Lua51,
    Luau,
};

enum class Endian {
    Little,
    Big,
};

class ParseError final : public std::runtime_error {
public:
    ParseError(std::string code, std::string message, std::size_t offset)
        : std::runtime_error(message), code_(std::move(code)), offset_(offset) {}

    [[nodiscard]] const std::string& code() const noexcept { return code_; }
    [[nodiscard]] std::size_t offset() const noexcept { return offset_; }

private:
    std::string code_;
    std::size_t offset_{};
};

class DecompileCancelled final : public std::exception {
public:
    [[nodiscard]] const char* what() const noexcept override { return "decompilation cancelled"; }
};

struct ParseContext {
    const DecompileOptions& options;
    std::vector<Diagnostic>& diagnostics;
    std::size_t total_items{};

    void check_cancelled() const {
        if (options.cancellation_requested && options.cancellation_requested()) {
            throw DecompileCancelled{};
        }
    }

    void progress(std::string_view stage, std::size_t current, std::size_t total) const {
        if (options.progress_callback)
            options.progress_callback(stage, current, total);
    }

    void add(
        DiagnosticSeverity severity,
        std::string code,
        std::string message,
        std::size_t offset,
        std::size_t function_index = no_index,
        std::int64_t pc = -1
    ) {
        check_cancelled();
        diagnostics.push_back(Diagnostic{
            severity,
            std::move(code),
            std::move(message),
            offset,
            function_index,
            pc,
        });
    }

    void note(std::string code, std::string message, std::size_t offset = 0) {
        add(DiagnosticSeverity::Note, std::move(code), std::move(message), offset);
    }

    void warn(
        std::string code,
        std::string message,
        std::size_t offset,
        std::size_t function_index = no_index,
        std::int64_t pc = -1
    ) {
        add(
            options.strict ? DiagnosticSeverity::Error : DiagnosticSeverity::Warning,
            std::move(code),
            std::move(message),
            offset,
            function_index,
            pc
        );
    }

    void count(std::size_t value, std::size_t offset, std::string_view what) {
        check_cancelled();
        if (value > options.limits.max_total_items - total_items) {
            throw ParseError(
                "limit.total_items",
                "The bytecode exceeds the configured total item limit while reading " + std::string(what),
                offset
            );
        }
        total_items += value;
    }
};

struct Lua51Header {
    Endian endian{Endian::Little};
    std::uint8_t int_width{};
    std::uint8_t size_t_width{};
    std::uint8_t instruction_width{};
    std::uint8_t number_width{};
    bool number_is_integral{};
};

struct DebugLocal {
    std::string name;
    std::uint32_t start_pc{};
    std::uint32_t end_pc{};
    std::uint8_t reg{};
};

struct TableEntry {
    std::size_t key_constant{no_index};
    std::int64_t value_constant{-1};
};

struct VectorConstant {
    double x{};
    double y{};
    double z{};
    double w{};
    bool wide{};
};

struct ClassShapeConstant {
    std::size_t class_name_constant{no_index};
    std::uint32_t property_count{};
    std::uint32_t method_count{};
    std::vector<std::size_t> member_name_constants;
};

struct Constant {
    enum class Kind {
        Nil,
        Boolean,
        Number,
        Integer,
        String,
        Import,
        Table,
        TableWithConstants,
        Closure,
        Vector,
        ClassShape,
    };

    Kind kind{Kind::Nil};
    bool boolean{};
    double number{};
    std::int64_t integer{};
    std::string string;
    std::uint32_t import_id{};
    std::vector<std::size_t> table_keys;
    std::vector<TableEntry> table_entries;
    std::size_t function_index{no_index};
    VectorConstant vector;
    ClassShapeConstant class_shape;
};

struct Capture {
    enum class Kind {
        Value,
        Reference,
        Upvalue,
        UpvalueReference,
        Unknown,
    };

    Kind kind{Kind::Unknown};
    std::uint16_t source{};
};

struct Instruction {
    std::uint32_t pc{};        // raw word PC
    // A closure can legally be followed by 255 capture descriptors, so the
    // maximum instruction width is 256 words.  uint8_t silently truncated
    // that case to 255 in both the Lua 5.1 and Luau readers.
    std::uint16_t width{1};    // words consumed, including AUX/data
    std::uint32_t raw{};
    std::uint32_t aux{};
    std::uint16_t opcode{};
    std::string name;

    std::int32_t a{};
    std::int32_t b{};
    std::int32_t c{};
    std::int32_t bx{};
    std::int32_t sbx{};
    std::int32_t d{};
    std::int32_t e{};

    bool known{true};
    bool data_word{false};
    std::vector<Capture> captures;
};

struct Prototype {
    std::size_t id{};
    std::string source_name;
    std::string debug_name;
    std::uint32_t line_defined{};
    std::uint32_t last_line_defined{};
    std::uint8_t num_upvalues{};
    std::uint8_t num_parameters{};
    std::uint8_t vararg_flags{};
    std::uint8_t max_stack_size{};
    std::uint8_t flags{};

    std::vector<std::uint8_t> type_info;
    std::vector<std::uint32_t> raw_code;
    std::vector<Instruction> instructions;
    // Dense bytecode PCs make a flat index faster and substantially more
    // compact than one unordered-map node per instruction. AUX/data words use
    // no_index as their sentinel.
    std::vector<std::size_t> pc_to_instruction;
    std::vector<Constant> constants;
    std::vector<std::size_t> children;

    std::vector<std::uint32_t> line_info;
    std::vector<DebugLocal> locals;
    std::vector<std::string> upvalue_names;
};

struct Module {
    VmKind vm{VmKind::Lua51};
    std::uint8_t bytecode_version{};
    std::uint8_t types_version{};
    std::uint8_t opcode_key{1};
    Lua51Header lua51_header{};
    std::vector<std::string> string_table;
    std::vector<Prototype> functions;
    std::size_t main_function{};
    std::string compiler_error;
};

[[nodiscard]] Module parse_lua51(std::span<const std::uint8_t> bytes, ParseContext& context);
[[nodiscard]] Module parse_luau(std::span<const std::uint8_t> bytes, ParseContext& context);

[[nodiscard]] std::string emit_source(const Module& module, ParseContext& context);
[[nodiscard]] std::string emit_execution_slice(
    const Module& module,
    std::span<const ExecutionSliceInstruction> instructions,
    ParseContext& context
);
[[nodiscard]] std::string emit_execution_stream(
    const Module& module,
    std::span<const ExecutionStreamInstruction> instructions,
    ParseContext& context,
    std::ostream* output = nullptr
);
[[nodiscard]] std::string emit_disassembly(const Module& module, ParseContext& context);

[[nodiscard]] std::string escape_lua_string(std::string_view value);
[[nodiscard]] std::string format_number(double value);
[[nodiscard]] bool is_lua_identifier(std::string_view value);
[[nodiscard]] std::string sanitize_identifier(std::string_view value, std::string_view fallback);

} // namespace medal::detail
