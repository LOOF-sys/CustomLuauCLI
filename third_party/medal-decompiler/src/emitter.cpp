#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace medal::detail {
namespace {

class CodeWriter {
public:
    explicit CodeWriter(int indent = 0, std::ostream* sink = nullptr)
        : indent_(indent), sink_(sink) {}

    void indent() noexcept { ++indent_; }
    void unindent() noexcept { if (indent_ > 0) --indent_; }
    [[nodiscard]] int indent_level() const noexcept { return indent_; }

    void line(std::string_view text = {}) {
        if (!text.empty()) {
            append_indent();
            append_text(text);
        }
        append_char('\n');
    }

    void begin_line() {
        append_indent();
    }

    void raw(std::string_view text) { append_text(text); }
    void newline() { append_char('\n'); }

    void append(const CodeWriter& other) { append_text(other.output_); }
    void append(std::string_view text) { append_text(text); }
    void reserve(std::size_t bytes) { if (!sink_) output_.reserve(bytes); }

    [[nodiscard]] const std::string& str() const noexcept { return output_; }
    [[nodiscard]] std::string take() { return std::move(output_); }

private:
    void append_indent() {
        for (int i = 0; i < indent_; ++i) {
            append_text("    ");
        }
    }

    void append_text(std::string_view text) {
        if (sink_) {
            sink_->write(text.data(), static_cast<std::streamsize>(text.size()));
        } else {
            output_.append(text);
        }
    }

    void append_char(char ch) {
        if (sink_) {
            sink_->put(ch);
        } else {
            output_.push_back(ch);
        }
    }

    std::string output_;
    int indent_{};
    std::ostream* sink_{};
};

[[nodiscard]] std::string join(const std::vector<std::string>& values, std::string_view separator) {
    std::string result;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            result.append(separator);
        }
        result.append(values[i]);
    }
    return result;
}

[[nodiscard]] bool contains_identifier(std::string_view text, std::string_view identifier) {
    if (identifier.empty()) return false;
    std::size_t position = 0;
    auto identifier_char = [](unsigned char ch) {
        return std::isalnum(ch) || ch == '_';
    };
    while ((position = text.find(identifier, position)) != std::string_view::npos) {
        const bool left = position != 0 && identifier_char(
            static_cast<unsigned char>(text[position - 1])
        );
        const std::size_t end = position + identifier.size();
        const bool right = end != text.size() && identifier_char(
            static_cast<unsigned char>(text[end])
        );
        if (!left && !right) return true;
        position = end;
    }
    return false;
}

[[nodiscard]] std::string negate(std::string_view condition) {
    if (condition.starts_with("not (") && condition.ends_with(')')) {
        return std::string(condition.substr(5, condition.size() - 6));
    }
    return "not (" + std::string(condition) + ")";
}

[[nodiscard]] std::string property_or_index(std::string_view object, std::string_view key) {
    if (is_lua_identifier(key)) {
        return std::string(object) + "." + std::string(key);
    }
    return std::string(object) + "[" + escape_lua_string(key) + "]";
}

[[nodiscard]] std::string global_name(std::string_view key) {
    if (is_lua_identifier(key)) {
        return std::string(key);
    }
    return "_G[" + escape_lua_string(key) + "]";
}

[[nodiscard]] std::string observed_table_expression(std::uint64_t address) {
    std::ostringstream stream;
    stream << "__observed_tables[\"0x" << std::hex << address << "\"]";
    return stream.str();
}

struct MethodPrep {
    std::int32_t base{};
    std::string object;
    std::string method;
};

struct CapturedBinding {
    std::string name;
    bool reference_cell{};
};

struct Flow {
    enum class Kind {
        Normal,
        Jump,
        Conditional,
        Return,
        Stop,
    };

    Kind kind{Kind::Normal};
    std::uint32_t next{};
    std::int64_t target{-1};
    std::int64_t true_target{-1};
    std::int64_t false_target{-1};
    std::string condition;
    std::vector<std::string> pre;
    std::vector<std::string> true_prefix;
    std::vector<std::string> false_prefix;
};

struct LoopPattern {
    enum class Kind {
        NumericLua51,
        NumericLuau,
        GenericLua51,
        GenericLuau,
    };

    Kind kind{Kind::NumericLua51};
    std::uint32_t start{};
    std::uint32_t body_start{};
    std::uint32_t tail{};
    std::uint32_t exit{};
    std::int32_t a{};
    std::int32_t variable_count{};
};

struct RepeatPattern {
    std::uint32_t start{};
    std::uint32_t tail{};
    std::uint32_t exit{};
    std::string condition_to_exit;
};

struct ConstructorTable;

struct ConstructorExpression {
    std::string text;
    std::shared_ptr<ConstructorTable> table;
    std::optional<std::string> string_literal;
};

struct ConstructorEntry {
    std::string key;
    std::optional<std::int64_t> array_index;
    ConstructorExpression value;
};

struct ConstructorTable {
    std::vector<ConstructorEntry> entries;
    std::unordered_set<std::string> keys;
};

class SourceEmitter;

class FunctionEmitter {
public:
    FunctionEmitter(
        SourceEmitter& owner,
        const Module& module,
        ParseContext& context,
        const Prototype& prototype,
        std::vector<CapturedBinding> captured_bindings,
        bool slice_mode = false,
        bool stream_mode = false,
        std::string frame_expression = {}
    );

    void emit_body(CodeWriter& writer, bool main_chunk);
    void emit_execution_slice_body(
        CodeWriter& writer,
        std::span<const ExecutionSliceInstruction> records
    );
    void set_execution_stream_frame(std::uint32_t frame_serial);
    void emit_execution_stream_declaration(CodeWriter& writer) const;
    [[nodiscard]] bool emit_execution_stream_instruction(
        CodeWriter& writer,
        std::uint32_t program_counter,
        std::optional<std::uint32_t> preceding_conditional_program_counter
    );
    void emit_function_expression(CodeWriter& writer);

    [[nodiscard]] std::string register_name(std::int32_t index) const;
    [[nodiscard]] std::string upvalue_name(std::int32_t index) const;
    [[nodiscard]] std::string constant_expr(std::size_t index, std::size_t recursion = 0) const;
    [[nodiscard]] std::string import_expr(std::uint32_t packed) const;

private:
    SourceEmitter& owner_;
    const Module& module_;
    ParseContext& context_;
    const Prototype& prototype_;
    std::vector<CapturedBinding> captured_bindings_;
    bool slice_mode_ = false;
    bool stream_mode_ = false;
    std::string frame_expression_;
    std::optional<std::uint32_t> stream_frame_serial_;
    std::vector<std::string> registers_;
    std::vector<std::string> debug_local_names_;
    std::vector<std::string> upvalues_;
    std::vector<bool> register_cells_;
    std::vector<bool> upvalue_cells_;
    std::vector<const Instruction*> executable_;
    std::vector<const Instruction*> instruction_by_pc_;
    std::unordered_map<std::uint32_t, LoopPattern> loops_;
    std::unordered_map<std::uint32_t, RepeatPattern> repeats_;
    std::unordered_map<std::uint32_t, std::string> call_paths_;
    std::unordered_map<std::uint32_t, RuntimeCallHint> runtime_call_hints_;
    std::unordered_set<std::uint32_t> emitted_local_boundary_pcs_;
    std::unordered_set<std::size_t> folded_local_initializers_;
    mutable std::optional<std::uint32_t> naming_pc_;
    bool state_machine_mode_ = false;
    bool has_conditional_flow_ = false;

    void build_names();
    void build_instruction_index();
    void build_call_analysis();
    void discover_loops();
    void discover_repeats();

    [[nodiscard]] const Instruction* instruction_at(std::int64_t pc) const;
    [[nodiscard]] const Instruction* next_instruction(const Instruction& instruction) const;
    [[nodiscard]] const Instruction* previous_instruction(std::uint32_t pc) const;
    [[nodiscard]] std::uint32_t next_pc(const Instruction& instruction) const;
    [[nodiscard]] bool valid_pc(std::int64_t pc) const;

    [[nodiscard]] std::string lua51_rk(std::int32_t value) const;
    [[nodiscard]] std::string register_base_name(std::int32_t index) const;
    [[nodiscard]] std::string write_register_name(
        const Instruction& instruction,
        std::int32_t index
    ) const;
    [[nodiscard]] std::optional<std::size_t> direct_local_initializer(
        const Instruction& instruction,
        std::int32_t index
    ) const;
    [[nodiscard]] std::optional<std::size_t> direct_local_declaration(
        const Instruction& instruction,
        std::int32_t index
    ) const;
    [[nodiscard]] bool has_direct_local_initializer(std::size_t local_index) const;
    [[nodiscard]] std::string register_storage_name(std::int32_t index) const;
    [[nodiscard]] std::string upvalue_storage_name(std::int32_t index) const;
    [[nodiscard]] std::string index_expr(std::string_view object, std::string_view key_expr, std::optional<std::string_view> literal_key = std::nullopt) const;
    [[nodiscard]] std::string constant_key_string(std::size_t index) const;
    [[nodiscard]] std::string closure_capture_name(const Capture& capture) const;
    [[nodiscard]] std::optional<std::size_t> active_debug_local(
        std::int32_t reg,
        std::uint32_t pc
    ) const;
    [[nodiscard]] bool can_capture_value_lexically(
        const Instruction& instruction,
        std::int32_t reg
    ) const;
    [[nodiscard]] std::optional<std::int32_t> known_call_return_count(std::string_view path) const;
    [[nodiscard]] std::optional<std::int32_t> call_return_count(const Instruction& instruction) const;
    [[nodiscard]] bool dynamic_call_fuses_return(const Instruction& instruction) const;
    [[nodiscard]] const RuntimeCallHint* runtime_call_hint(const Instruction& instruction) const;
    [[nodiscard]] bool instruction_writes_register(const Instruction& instruction, std::int32_t reg) const;
    [[nodiscard]] bool instruction_reads_register(const Instruction& instruction, std::int32_t reg) const;

    void emit_declarations(
        CodeWriter& writer,
        bool main_chunk,
        std::string_view emitted_body = {}
    ) const;
    void emit_local_boundaries(CodeWriter& writer, std::uint32_t pc, bool once);
    void emit_instruction(CodeWriter& writer, const Instruction& instruction, const MethodPrep* method = nullptr);
    void emit_method_prep(CodeWriter& writer, const Instruction& instruction);
    void emit_call(CodeWriter& writer, const Instruction& instruction, const MethodPrep* method, bool tail);
    void emit_return(CodeWriter& writer, const Instruction& instruction);
    void emit_return_values(
        CodeWriter& writer,
        const std::vector<std::string>& values,
        std::optional<std::string_view> direct_call = std::nullopt
    ) const;
    void emit_closure(CodeWriter& writer, const Instruction& instruction, std::size_t child_id);
    void emit_close_upvalues(CodeWriter& writer, std::int32_t first_register);
    void emit_set_list(CodeWriter& writer, const Instruction& instruction);
    void emit_table_template(CodeWriter& writer, std::string_view target, std::size_t constant_index);
    void emit_pc_comment(CodeWriter& writer, const Instruction& instruction) const;

    [[nodiscard]] Flow flow_for(const Instruction& instruction) const;
    [[nodiscard]] bool is_unconditional_jump(const Instruction& instruction, std::int64_t* target = nullptr) const;

    [[nodiscard]] bool emit_structured(CodeWriter& writer);
    [[nodiscard]] bool emit_range(
        CodeWriter& writer,
        std::uint32_t start,
        std::uint32_t stop,
        std::size_t depth,
        std::optional<std::uint32_t> loop_header,
        std::optional<std::uint32_t> loop_exit
    );
    [[nodiscard]] bool try_emit_loop(
        CodeWriter& writer,
        std::uint32_t& pc,
        std::uint32_t stop,
        std::size_t depth
    );
    [[nodiscard]] bool try_emit_precondition_while(
        CodeWriter& writer,
        std::uint32_t& pc,
        std::uint32_t stop,
        std::size_t depth
    );
    [[nodiscard]] bool try_emit_while(
        CodeWriter& writer,
        const Instruction& instruction,
        const Flow& flow,
        std::uint32_t& pc,
        std::uint32_t stop,
        std::size_t depth
    );
    [[nodiscard]] bool try_emit_if(
        CodeWriter& writer,
        const Instruction& instruction,
        const Flow& flow,
        std::uint32_t& pc,
        std::uint32_t stop,
        std::size_t depth,
        std::optional<std::uint32_t> loop_header,
        std::optional<std::uint32_t> loop_exit
    );
    [[nodiscard]] bool try_emit_direct_call(
        CodeWriter& writer,
        std::uint32_t& pc,
        std::uint32_t stop
    );
    [[nodiscard]] bool try_emit_table_constructor(
        CodeWriter& writer,
        std::uint32_t& pc,
        std::uint32_t stop
    );
    void emit_state_machine(CodeWriter& writer);
    void emit_flow_assignment(CodeWriter& writer, std::int64_t target) const;
};

class SourceEmitter {
public:
    SourceEmitter(const Module& module, ParseContext& context)
        : module_(module), context_(context) {}

    [[nodiscard]] std::string emit() {
        CodeWriter writer;
        if (context_.options.include_banner) {
            if (module_.vm == VmKind::Lua51) {
                writer.line("-- Decompiled by Medal C++ " + std::string(medal::version()) + " (Lua 5.1)");
            } else {
                writer.line("-- Decompiled by Medal C++ " + std::string(medal::version()) + " (Luau bytecode v" + std::to_string(module_.bytecode_version) + ")");
            }
        }

        if (!module_.compiler_error.empty()) {
            writer.line("-- Luau compiler returned an error instead of a bytecode chunk:");
            writer.line("error(" + escape_lua_string(module_.compiler_error) + ")");
            return writer.take();
        }

        if (module_.main_function >= module_.functions.size()) {
            writer.line("error(\"invalid main function index\")");
            return writer.take();
        }

        active_.insert(module_.main_function);
        FunctionEmitter main(*this, module_, context_, module_.functions[module_.main_function], {});
        main.emit_body(writer, true);
        active_.erase(module_.main_function);
        return writer.take();
    }

    void emit_child_function(
        CodeWriter& writer,
        std::size_t function_id,
        std::vector<CapturedBinding> captures
    ) {
        if (function_id >= module_.functions.size()) {
            writer.raw("function(...) error(\"invalid child prototype\") end");
            return;
        }
        if (active_.contains(function_id)) {
            writer.raw("function(...) error(\"recursive prototype reference\") end");
            context_.warn(
                "emit.recursive_prototype",
                "A malformed closure graph recursively references a prototype that is already being emitted",
                0,
                function_id
            );
            return;
        }

        active_.insert(function_id);
        FunctionEmitter child(*this, module_, context_, module_.functions[function_id], std::move(captures));
        child.emit_function_expression(writer);
        active_.erase(function_id);
    }

private:
    const Module& module_;
    ParseContext& context_;
    std::unordered_set<std::size_t> active_;
};

FunctionEmitter::FunctionEmitter(
    SourceEmitter& owner,
    const Module& module,
    ParseContext& context,
    const Prototype& prototype,
    std::vector<CapturedBinding> captured_bindings,
    bool slice_mode,
    bool stream_mode,
    std::string frame_expression
)
    : owner_(owner),
      module_(module),
      context_(context),
      prototype_(prototype),
      captured_bindings_(std::move(captured_bindings)),
      slice_mode_(slice_mode),
      stream_mode_(stream_mode),
      frame_expression_(std::move(frame_expression)) {
    register_cells_.assign(prototype_.max_stack_size, false);
    for (const auto& instruction : prototype_.instructions) {
        for (const auto& capture : instruction.captures) {
            if (capture.kind == Capture::Kind::Reference &&
                capture.source >= 0 &&
                static_cast<std::size_t>(capture.source) < register_cells_.size() &&
                (!context_.options.preserve_debug_names ||
                 !active_debug_local(capture.source, instruction.pc))) {
                register_cells_[static_cast<std::size_t>(capture.source)] = true;
            }
        }
    }
    build_names();
    build_instruction_index();
    build_call_analysis();
    discover_loops();
    discover_repeats();
}

void FunctionEmitter::build_names() {
    std::unordered_set<std::string> used;

    upvalues_.resize(prototype_.num_upvalues);
    upvalue_cells_.assign(prototype_.num_upvalues, false);
    if (stream_mode_) {
        registers_.resize(prototype_.max_stack_size);
        return;
    }

    for (std::size_t i = 0; i < upvalues_.size(); ++i) {
        context_.check_cancelled();
        std::string candidate;
        if (i < captured_bindings_.size() && is_lua_identifier(captured_bindings_[i].name)) {
            candidate = captured_bindings_[i].name;
            upvalue_cells_[i] = captured_bindings_[i].reference_cell;
        } else if (context_.options.preserve_debug_names && i < prototype_.upvalue_names.size()) {
            candidate = sanitize_identifier(prototype_.upvalue_names[i], "upvalue" + std::to_string(i));
        } else {
            candidate = "upvalue" + std::to_string(i);
        }
        if (!used.insert(candidate).second) {
            const auto base = candidate;
            std::size_t suffix = 2;
            do {
                candidate = base + "_" + std::to_string(suffix++);
            } while (!used.insert(candidate).second);
        }
        upvalues_[i] = std::move(candidate);
    }

    registers_.resize(prototype_.max_stack_size);
    for (std::size_t i = 0; i < registers_.size(); ++i) {
        context_.check_cancelled();
        std::string candidate;
        if (i < prototype_.num_parameters && context_.options.preserve_debug_names) {
            const auto parameter = std::find_if(
                prototype_.locals.begin(),
                prototype_.locals.end(),
                [i](const DebugLocal& local) {
                    return local.reg == i && local.start_pc == 0 && !local.name.empty();
                }
            );
            if (parameter != prototype_.locals.end())
                candidate = sanitize_identifier(parameter->name, "arg" + std::to_string(i + 1));
        }
        if (candidate.empty())
            candidate = i < prototype_.num_parameters
                ? "arg" + std::to_string(i + 1)
                : "v" + std::to_string(i);

        if (!used.insert(candidate).second) {
            const auto base = candidate;
            std::size_t suffix = 2;
            do {
                candidate = base + "_" + std::to_string(suffix++);
            } while (!used.insert(candidate).second);
        }
        registers_[i] = std::move(candidate);
    }

    debug_local_names_.resize(prototype_.locals.size());
    if (context_.options.preserve_debug_names) {
        for (std::size_t index = 0; index < prototype_.locals.size(); ++index) {
            context_.check_cancelled();
            const DebugLocal& local = prototype_.locals[index];
            if (local.name.empty() || local.reg >= registers_.size()) continue;

            std::string candidate = sanitize_identifier(
                local.name,
                "v" + std::to_string(local.reg)
            );
            if (local.reg < prototype_.num_parameters && local.start_pc == 0 &&
                candidate == registers_[local.reg]) {
                debug_local_names_[index] = candidate;
                continue;
            }
            if (!used.insert(candidate).second) {
                const auto base = candidate;
                std::size_t suffix = 2;
                do {
                    candidate = base + "_" + std::to_string(suffix++);
                } while (!used.insert(candidate).second);
            }
            debug_local_names_[index] = std::move(candidate);
        }
    }
}

void FunctionEmitter::build_instruction_index() {
    constexpr std::size_t progress_interval = 1'000'000;
    executable_.clear();
    instruction_by_pc_.assign(prototype_.raw_code.size(), nullptr);
    executable_.reserve(prototype_.instructions.size());
    std::size_t processed = 0;
    if (prototype_.instructions.size() >= progress_interval)
        context_.progress("indexing decompiler instructions", 0, prototype_.instructions.size());
    for (const auto& instruction : prototype_.instructions) {
        context_.check_cancelled();
        instruction_by_pc_[instruction.pc] = &instruction;
        if (!instruction.data_word) {
            executable_.push_back(&instruction);
        }
        ++processed;
        if (prototype_.instructions.size() >= progress_interval &&
            (processed % progress_interval == 0 || processed == prototype_.instructions.size())) {
            context_.progress("indexing decompiler instructions", processed, prototype_.instructions.size());
        }
    }
    // Both bytecode decoders append instructions in strictly increasing PC
    // order. Sorting millions of already ordered pointers made large generated
    // autonomous functions spend most of decompilation in an unnecessary
    // O(n log n) pass.
}

const RuntimeCallHint* FunctionEmitter::runtime_call_hint(const Instruction& instruction) const {
    const auto found = runtime_call_hints_.find(instruction.pc);
    return found == runtime_call_hints_.end() ? nullptr : &found->second;
}

std::optional<std::int32_t> FunctionEmitter::known_call_return_count(std::string_view path) const {
    // Only signatures whose ordinary Luau result width is unconditionally
    // stable belong here.  A plausible/common width is not enough: this table
    // is the fallback for call sites the trap-based runtime trace never saw.
    // Variable-result functions (assert, pcall, select, next, coroutine.resume,
    // string.byte/find/gsub/match/unpack, coroutine.yield, and user functions)
    // deliberately remain unknown and can instead be refined by sparse runtime
    // observations when that exact call site executes.
    static constexpr std::array<std::string_view, 37> one_result{
        "getmetatable", "newproxy", "rawequal", "rawget", "rawlen", "rawset",
        "setmetatable", "tonumber", "tostring", "type", "typeof",
        "os.clock", "os.date", "os.difftime", "os.time",
        "math.abs", "math.acos", "math.asin", "math.atan", "math.ceil", "math.clamp",
        "math.cos", "math.deg", "math.exp", "math.floor", "math.fmod", "math.log",
        "math.max", "math.min", "math.noise", "math.rad", "math.random", "math.round",
        "math.sign", "math.sin", "math.sqrt", "math.tan"
    };
    static constexpr std::array<std::string_view, 12> one_result_library{
        "string.char", "string.format", "string.gmatch", "string.len", "string.lower",
        "string.pack", "string.rep", "string.reverse", "string.sub", "string.upper",
        "table.concat", "table.remove"
    };

    if (std::find(one_result.begin(), one_result.end(), path) != one_result.end() ||
        std::find(one_result_library.begin(), one_result_library.end(), path) != one_result_library.end()) {
        return 1;
    }
    if (path == "print" || path == "warn" || path == "table.clear" ||
        path == "table.insert" || path == "table.sort") {
        return 0;
    }
    if (path == "ipairs" || path == "pairs") {
        return 3;
    }
    if (path == "coroutine.create" || path == "coroutine.status" || path == "coroutine.isyieldable") {
        return 1;
    }
    return std::nullopt;
}

std::optional<std::int32_t> FunctionEmitter::call_return_count(const Instruction& instruction) const {
    const bool is_call = (module_.vm == VmKind::Lua51 && (instruction.opcode == 28 || instruction.opcode == 29)) ||
        (module_.vm == VmKind::Luau && (instruction.opcode == 21 || instruction.opcode == 87));
    if (!is_call) return std::nullopt;

    if (instruction.c != 0) {
        return std::max<std::int32_t>(0, instruction.c - 1);
    }
    if (const RuntimeCallHint* hint = runtime_call_hint(instruction); hint && hint->return_count >= 0) {
        return hint->return_count;
    }
    const auto path = call_paths_.find(instruction.pc);
    return path == call_paths_.end() ? std::nullopt : known_call_return_count(path->second);
}

bool FunctionEmitter::dynamic_call_fuses_return(const Instruction& instruction) const {
    if (module_.vm != VmKind::Luau ||
        (instruction.opcode != 21 && instruction.opcode != 87) || instruction.c != 0) {
        return false;
    }

    const Instruction* consumer = instruction_at(next_pc(instruction));
    if (!consumer) {
        return false;
    }
    const Instruction* direct_return = consumer;
    if (direct_return->opcode == 11) {
        direct_return = instruction_at(next_pc(*direct_return));
    }
    if (direct_return &&
        direct_return->opcode == 22 &&
        direct_return->b == 0 &&
        direct_return->a <= instruction.a) {
        return true;
    }
    if ((consumer->opcode != 21 && consumer->opcode != 87) || consumer->b != 0 ||
        consumer->a >= instruction.a || consumer->c != 0) {
        return false;
    }

    const Instruction* result_consumer = instruction_at(next_pc(*consumer));
    if (result_consumer && result_consumer->opcode == 11) {
        result_consumer = instruction_at(next_pc(*result_consumer));
    }
    return result_consumer &&
        result_consumer->opcode == 22 &&
        result_consumer->b == 0 &&
        result_consumer->a <= consumer->a;
}

bool FunctionEmitter::instruction_writes_register(const Instruction& instruction, std::int32_t reg) const {
    if (reg < 0) return false;
    auto in_range = [reg](std::int32_t first, std::int32_t count) {
        return count > 0 && reg >= first && reg < first + count;
    };

    if (module_.vm == VmKind::Lua51) {
        switch (instruction.opcode) {
        case 0: case 1: case 2: case 4: case 5: case 6: case 10:
        case 12: case 13: case 14: case 15: case 16: case 17:
        case 18: case 19: case 20: case 21: case 36:
            return reg == instruction.a;
        case 3:
            return reg >= instruction.a && reg <= instruction.b;
        case 11:
            return reg == instruction.a || reg == instruction.a + 1;
        case 28:
            return instruction.c == 0 ? reg >= instruction.a : in_range(instruction.a, instruction.c - 1);
        case 31:
            return reg == instruction.a || reg == instruction.a + 3;
        case 32:
            return reg == instruction.a;
        case 33:
            return in_range(instruction.a + 2, std::max(1, instruction.c + 1));
        case 37:
            return instruction.b == 0 ? reg >= instruction.a : in_range(instruction.a, instruction.b - 1);
        default:
            return false;
        }
    }

    switch (instruction.opcode) {
    case 2: case 3: case 4: case 5: case 6: case 7: case 9: case 12: case 13:
    case 15: case 17: case 19: case 33: case 34: case 35: case 36: case 37: case 38:
    case 39: case 40: case 41: case 42: case 43: case 44: case 45: case 46: case 47:
    case 48: case 49: case 50: case 51: case 52: case 53: case 54: case 64: case 66:
    case 71: case 72: case 81: case 82: case 83:
        return reg == instruction.a;
    case 20: case 85:
        return reg == instruction.a || reg == instruction.a + 1;
    case 21: case 87:
        return instruction.c == 0 ? reg >= instruction.a : in_range(instruction.a, instruction.c - 1);
    case 56:
        return in_range(instruction.a, 3);
    case 57:
        return reg == instruction.a + 2;
    case 58:
        return in_range(instruction.a + 2, std::max<std::int32_t>(1, static_cast<std::int32_t>(instruction.aux & 0xffU) + 1));
    case 59: case 61: case 76:
        return reg == instruction.a + 2;
    case 63:
        return instruction.b == 0 ? reg >= instruction.a : in_range(instruction.a, instruction.b - 1);
    default:
        return false;
    }
}

bool FunctionEmitter::instruction_reads_register(const Instruction& instruction, std::int32_t reg) const {
    if (reg < 0) return false;
    const auto in_range = [reg](std::int32_t first, std::int32_t count) {
        return count > 0 && reg >= first && reg < first + count;
    };

    if (module_.vm != VmKind::Luau)
        return false;

    switch (instruction.opcode) {
    case 6:
        return reg == instruction.b;
    case 8: case 10:
        return reg == instruction.a;
    case 13:
        return reg == instruction.b || reg == instruction.c;
    case 14:
        return reg == instruction.a || reg == instruction.b || reg == instruction.c;
    case 15: case 17: case 83:
        return reg == instruction.b;
    case 16: case 18: case 84:
        return reg == instruction.a || reg == instruction.b;
    case 19: case 64:
        return std::any_of(
            instruction.captures.begin(),
            instruction.captures.end(),
            [reg](const Capture& capture) {
                return (capture.kind == Capture::Kind::Value ||
                        capture.kind == Capture::Kind::Reference) &&
                    capture.source == reg;
            }
        );
    case 20: case 85:
        return reg == instruction.b;
    case 21: case 87:
        return instruction.b == 0
            ? reg >= instruction.a
            : in_range(instruction.a, instruction.b);
    case 22:
        return instruction.b == 0
            ? reg >= instruction.a
            : in_range(instruction.a, std::max<std::int32_t>(0, instruction.b - 1));
    case 25: case 26: case 77: case 78: case 79: case 80: case 88:
        return reg == instruction.a;
    case 27: case 28: case 29: case 30: case 31: case 32:
        return reg == instruction.a ||
            reg == static_cast<std::int32_t>(instruction.aux & 0xffU);
    case 33: case 34: case 35: case 36: case 37: case 38:
    case 45: case 46: case 81:
        return reg == instruction.b || reg == instruction.c;
    case 39: case 40: case 41: case 42: case 43: case 44:
    case 47: case 48: case 82:
        return reg == instruction.b;
    case 49:
        return in_range(instruction.b, instruction.c - instruction.b + 1);
    case 50: case 51: case 52:
        return reg == instruction.b;
    case 55:
        return reg == instruction.a || (instruction.c == 0
            ? reg >= instruction.b
            : in_range(instruction.b, std::max<std::int32_t>(0, instruction.c - 1)));
    case 56: case 57:
        return in_range(instruction.a, 3);
    case 58: case 59: case 61: case 76:
        return reg >= instruction.a;
    case 60: case 62: case 68:
        return true;
    case 67:
        return false;
    case 71: case 72:
        return reg == instruction.c;
    case 73:
        return reg == instruction.b;
    case 74:
        return reg == instruction.b || reg == instruction.c;
    case 75:
        return reg == instruction.b;
    case 86:
        return reg == instruction.a || reg == instruction.c;
    default:
        return false;
    }
}

void FunctionEmitter::build_call_analysis() {
    constexpr std::size_t progress_interval = 1'000'000;
    call_paths_.clear();
    runtime_call_hints_.clear();
    has_conditional_flow_ = false;

    for (const RuntimeCallHint& hint : context_.options.runtime_call_hints) {
        if (hint.function_index != prototype_.id) continue;
        auto [iterator, inserted] = runtime_call_hints_.emplace(hint.program_counter, hint);
        if (!inserted) {
            RuntimeCallHint& merged = iterator->second;
            const auto merge_width = [](std::int32_t& current, std::int32_t observed) {
                // -1 is missing evidence; -2 is a permanent conflict marker.
                // A partial trap can omit one width while still providing the
                // other, so missing evidence must not erase a stable fact.
                if (observed < 0 || current == -2) return;
                if (current == -1) current = observed;
                else if (current != observed) current = -2;
            };
            merge_width(merged.argument_count, hint.argument_count);
            merge_width(merged.return_count, hint.return_count);
            if (hint.resolved_callee_conflicted) {
                merged.resolved_callee.clear();
                merged.resolved_callee_conflicted = true;
            } else if (!hint.resolved_callee.empty() &&
                       !merged.resolved_callee_conflicted) {
                if (merged.resolved_callee.empty())
                    merged.resolved_callee = hint.resolved_callee;
                else if (merged.resolved_callee != hint.resolved_callee) {
                    merged.resolved_callee.clear();
                    merged.resolved_callee_conflicted = true;
                }
            }
            merged.observations += hint.observations;
        }
    }

    std::unordered_set<std::uint32_t> block_starts;
    if (!executable_.empty()) block_starts.insert(executable_.front()->pc);
    std::size_t processed = 0;
    if (executable_.size() >= progress_interval)
        context_.progress("finding call-analysis blocks", 0, executable_.size());
    for (const Instruction* instruction : executable_) {
        const Flow flow = flow_for(*instruction);
        if (flow.kind == Flow::Kind::Jump) {
            if (valid_pc(flow.target)) block_starts.insert(static_cast<std::uint32_t>(flow.target));
            if (valid_pc(flow.next)) block_starts.insert(flow.next);
        } else if (flow.kind == Flow::Kind::Conditional) {
            has_conditional_flow_ = true;
            if (valid_pc(flow.true_target)) block_starts.insert(static_cast<std::uint32_t>(flow.true_target));
            if (valid_pc(flow.false_target)) block_starts.insert(static_cast<std::uint32_t>(flow.false_target));
        } else if (flow.kind == Flow::Kind::Return || flow.kind == Flow::Kind::Stop) {
            if (valid_pc(flow.next)) block_starts.insert(flow.next);
        }
        ++processed;
        if (executable_.size() >= progress_interval &&
            (processed % progress_interval == 0 || processed == executable_.size())) {
            context_.progress("finding call-analysis blocks", processed, executable_.size());
        }
    }

    std::unordered_map<std::int32_t, std::string> paths;
    paths.reserve(prototype_.max_stack_size);
    const auto erase_range = [&](std::int32_t first, std::int32_t count) {
        if (count == 1) {
            paths.erase(first);
            return;
        }
        if (count > 1) {
            for (std::int32_t reg = first; reg < first + count; ++reg)
                paths.erase(reg);
            return;
        }
        for (auto iterator = paths.begin(); iterator != paths.end();) {
            if (iterator->first >= first)
                iterator = paths.erase(iterator);
            else
                ++iterator;
        }
    };
    const auto erase_written_paths = [&](const Instruction& instruction) {
        if (module_.vm == VmKind::Lua51) {
            switch (instruction.opcode) {
            case 0: case 1: case 2: case 4: case 5: case 6: case 10:
            case 12: case 13: case 14: case 15: case 16: case 17:
            case 18: case 19: case 20: case 21: case 32: case 36:
                erase_range(instruction.a, 1);
                break;
            case 3:
                erase_range(instruction.a, instruction.b - instruction.a + 1);
                break;
            case 11:
                erase_range(instruction.a, 2);
                break;
            case 28:
                erase_range(instruction.a, instruction.c == 0 ? 0 : instruction.c - 1);
                break;
            case 31:
                erase_range(instruction.a, 1);
                erase_range(instruction.a + 3, 1);
                break;
            case 33:
                erase_range(instruction.a + 2, std::max(1, instruction.c + 1));
                break;
            case 37:
                erase_range(instruction.a, instruction.b == 0 ? 0 : instruction.b - 1);
                break;
            default:
                break;
            }
            return;
        }

        switch (instruction.opcode) {
        case 2: case 3: case 4: case 5: case 6: case 7: case 9: case 12: case 13:
        case 15: case 17: case 19: case 33: case 34: case 35: case 36: case 37: case 38:
        case 39: case 40: case 41: case 42: case 43: case 44: case 45: case 46: case 47:
        case 48: case 49: case 50: case 51: case 52: case 53: case 54: case 64: case 66:
        case 71: case 72: case 81: case 82: case 83:
            erase_range(instruction.a, 1);
            break;
        case 20: case 85:
            erase_range(instruction.a, 2);
            break;
        case 21: case 87:
            erase_range(instruction.a, instruction.c == 0 ? 0 : instruction.c - 1);
            break;
        case 56:
            erase_range(instruction.a, 3);
            break;
        case 57: case 59: case 61: case 76:
            erase_range(instruction.a + 2, 1);
            break;
        case 58:
            erase_range(
                instruction.a + 2,
                std::max<std::int32_t>(
                    1,
                    static_cast<std::int32_t>(instruction.aux & 0xffU) + 1
                )
            );
            break;
        case 63:
            erase_range(instruction.a, instruction.b == 0 ? 0 : instruction.b - 1);
            break;
        default:
            break;
        }
    };
    const auto first_pc = executable_.empty() ? 0U : executable_.front()->pc;
    processed = 0;
    if (executable_.size() >= progress_interval)
        context_.progress("tracking native call paths", 0, executable_.size());
    for (const Instruction* instruction : executable_) {
        context_.check_cancelled();
        if (instruction->pc != first_pc && block_starts.contains(instruction->pc)) paths.clear();

        const auto path_before = [&](std::int32_t reg) -> std::optional<std::string> {
            const auto found = paths.find(reg);
            return found == paths.end() ? std::nullopt : std::optional<std::string>(found->second);
        };
        const std::optional<std::string> path_a_before = path_before(instruction->a);
        const std::optional<std::string> path_b_before = path_before(instruction->b);

        const bool is_call = (module_.vm == VmKind::Lua51 && (instruction->opcode == 28 || instruction->opcode == 29)) ||
            (module_.vm == VmKind::Luau &&
                (instruction->opcode == 21 || instruction->opcode == 87));
        if (is_call && path_a_before) call_paths_[instruction->pc] = *path_a_before;

        erase_written_paths(*instruction);

        if (module_.vm == VmKind::Lua51) {
            switch (instruction->opcode) {
            case 0:
                if (path_b_before) paths[instruction->a] = *path_b_before;
                break;
            case 5:
                paths[instruction->a] = global_name(constant_key_string(static_cast<std::size_t>(instruction->bx)));
                break;
            case 6:
                if (instruction->c > 255) {
                    const auto index = static_cast<std::size_t>(instruction->c - 256);
                    if (path_b_before) paths[instruction->a] = property_or_index(*path_b_before, constant_key_string(index));
                }
                break;
            case 11:
                if (path_b_before) {
                    paths[instruction->a + 1] = *path_b_before;
                    if (instruction->c > 255) {
                        paths[instruction->a] = property_or_index(*path_b_before,
                            constant_key_string(static_cast<std::size_t>(instruction->c - 256)));
                    }
                }
                break;
            default:
                break;
            }
            continue;
        }

        switch (instruction->opcode) {
        case 6:
            if (path_b_before) paths[instruction->a] = *path_b_before;
            break;
        case 7:
            paths[instruction->a] = global_name(constant_key_string(instruction->aux));
            break;
        case 12:
            paths[instruction->a] = import_expr(instruction->aux);
            break;
        case 15: case 83:
            if (path_b_before) {
                const auto key_index = instruction->opcode == 83
                    ? static_cast<std::size_t>(instruction->aux & 0xffffU)
                    : static_cast<std::size_t>(instruction->aux);
                paths[instruction->a] = property_or_index(*path_b_before, constant_key_string(key_index));
            }
            break;
        case 20: case 85:
            if (path_b_before) {
                const auto key_index = instruction->opcode == 85
                    ? static_cast<std::size_t>(instruction->aux & 0xffffU)
                    : static_cast<std::size_t>(instruction->aux);
                paths[instruction->a + 1] = *path_b_before;
                paths[instruction->a] = property_or_index(*path_b_before, constant_key_string(key_index));
            }
            break;
        default:
            break;
        }
        ++processed;
        if (executable_.size() >= progress_interval &&
            (processed % progress_interval == 0 || processed == executable_.size())) {
            context_.progress("tracking native call paths", processed, executable_.size());
        }
    }
}

std::string FunctionEmitter::register_base_name(std::int32_t index) const {
    if (index >= 0 && static_cast<std::size_t>(index) < registers_.size()) {
        if (stream_mode_)
            return frame_expression_ + ".v" + std::to_string(index);

        // Dispatcher arms are separate lexical scopes, but VM registers live
        // across every edge.  Debug-local aliases therefore cannot safely be
        // substituted per PC in state-machine mode; use one stable physical
        // register name for the entire function.
        if (state_machine_mode_)
            return registers_[static_cast<std::size_t>(index)];

        if (naming_pc_ && context_.options.preserve_debug_names) {
            std::optional<std::size_t> best;
            for (std::size_t local_index = 0;
                 local_index < prototype_.locals.size() && local_index < debug_local_names_.size();
                 ++local_index) {
                const DebugLocal& local = prototype_.locals[local_index];
                if (local.reg != index || debug_local_names_[local_index].empty()) continue;
                const bool active = *naming_pc_ >= local.start_pc && *naming_pc_ < local.end_pc;
                if (!active) continue;
                if (!best || local.start_pc >= prototype_.locals[*best].start_pc)
                    best = local_index;
            }
            if (best)
                return debug_local_names_[*best];
        }
        return registers_[static_cast<std::size_t>(index)];
    }
    return "v" + std::to_string(index);
}

std::optional<std::size_t> FunctionEmitter::direct_local_initializer(
    const Instruction& instruction,
    std::int32_t index
) const {
    if (state_machine_mode_ || stream_mode_ ||
        !context_.options.preserve_debug_names || index < 0 ||
        !instruction_writes_register(instruction, index)) {
        return std::nullopt;
    }

    // FORNPREP may normalize the three numeric loop registers inside the VM,
    // but its source-level state-machine rendering is only a conditional
    // branch.  Treating it as a direct debug-local initializer suppresses the
    // register-to-local boundary copy at the first loop-body PC, leaving the
    // visible A+2 loop variable nil even though the physical register is set.
    if (module_.vm == VmKind::Luau && instruction.opcode == 56)
        return std::nullopt;

    const bool closure_bundle = module_.vm == VmKind::Luau &&
        (instruction.opcode == 19 || instruction.opcode == 64);
    std::uint32_t boundary = next_pc(instruction);
    if (closure_bundle) {
        // Luau debug-local lifetimes begin after the inline CAPTURE words, not
        // immediately after NEWCLOSURE/DUPCLOSURE.  The parser keeps those
        // descriptors both on the closure and as decoded instructions, while
        // Instruction::width only covers the closure opcode itself.
        boundary += static_cast<std::uint32_t>(instruction.captures.size());
    }

    std::optional<std::size_t> result;
    for (std::size_t local_index = 0;
         local_index < prototype_.locals.size() && local_index < debug_local_names_.size();
         ++local_index) {
        const DebugLocal& local = prototype_.locals[local_index];
        if (local.reg != index || local.start_pc != boundary ||
            debug_local_names_[local_index].empty()) {
            continue;
        }
        result = local_index;
    }

    if (result) {
        for (const Instruction* candidate : executable_) {
            if (!candidate || candidate == &instruction || candidate->data_word)
                continue;
            if (candidate->pc >= boundary)
                break;
            if (closure_bundle && candidate->pc > instruction.pc && candidate->pc < boundary &&
                candidate->opcode == 70) {
                continue;
            }

            const Flow flow = flow_for(*candidate);
            bool reaches_boundary = false;
            switch (flow.kind) {
            case Flow::Kind::Normal:
                reaches_boundary = flow.next == boundary;
                break;
            case Flow::Kind::Jump:
                reaches_boundary = flow.target == boundary;
                break;
            case Flow::Kind::Conditional:
                reaches_boundary = flow.true_target == boundary ||
                    flow.false_target == boundary;
                break;
            case Flow::Kind::Return:
            case Flow::Kind::Stop:
                break;
            }
            if (reaches_boundary)
                return std::nullopt;
        }
    }
    return result;
}

std::optional<std::size_t> FunctionEmitter::direct_local_declaration(
    const Instruction& instruction,
    std::int32_t index
) const {
    // Each state-machine instruction is emitted in a separate dispatcher arm.
    // A declaration inside one arm is not visible when a later arm executes,
    // so debug locals must be hoisted ahead of the dispatcher in this mode.
    if (state_machine_mode_) return std::nullopt;

    const auto local = direct_local_initializer(instruction, index);
    if (!local) return std::nullopt;
    if (index >= 0 && static_cast<std::size_t>(index) < register_cells_.size() &&
        register_cells_[static_cast<std::size_t>(index)]) {
        return std::nullopt;
    }

    std::size_t writes = 0;
    for (std::size_t reg = 0; reg < registers_.size(); ++reg) {
        if (instruction_writes_register(instruction, static_cast<std::int32_t>(reg)))
            ++writes;
    }
    return writes == 1 ? local : std::nullopt;
}

bool FunctionEmitter::has_direct_local_initializer(std::size_t local_index) const {
    if (local_index >= prototype_.locals.size()) return false;
    const DebugLocal& local = prototype_.locals[local_index];
    return std::any_of(executable_.begin(), executable_.end(), [&](const Instruction* instruction) {
        const auto direct = direct_local_initializer(*instruction, local.reg);
        return direct && *direct == local_index;
    });
}

std::string FunctionEmitter::write_register_name(
    const Instruction& instruction,
    std::int32_t index
) const {
    if (const auto local = direct_local_declaration(instruction, index)) {
        std::string name = debug_local_names_[*local];
        if (index >= 0 && static_cast<std::size_t>(index) < register_cells_.size() &&
            register_cells_[static_cast<std::size_t>(index)]) {
            name += ".value";
        }
        return "local " + name;
    }
    if (const auto local = direct_local_initializer(instruction, index)) {
        std::string name = debug_local_names_[*local];
        if (index >= 0 && static_cast<std::size_t>(index) < register_cells_.size() &&
            register_cells_[static_cast<std::size_t>(index)]) {
            name += ".value";
        }
        return name;
    }
    return register_name(index);
}

std::string FunctionEmitter::register_name(std::int32_t index) const {
    const std::string storage = register_base_name(index);
    if (index >= 0 && static_cast<std::size_t>(index) < register_cells_.size() &&
        register_cells_[static_cast<std::size_t>(index)]) {
        return storage + ".value";
    }
    return storage;
}

std::string FunctionEmitter::upvalue_name(std::int32_t index) const {
    if (index >= 0 && static_cast<std::size_t>(index) < upvalues_.size()) {
        const auto slot = static_cast<std::size_t>(index);
        const std::string storage = stream_mode_
            ? frame_expression_ + ".u" + std::to_string(index)
            : upvalues_[slot];
        return storage + (upvalue_cells_[slot] ? ".value" : "");
    }
    return "upvalue" + std::to_string(index);
}

std::string FunctionEmitter::register_storage_name(std::int32_t index) const {
    return register_base_name(index);
}

std::string FunctionEmitter::upvalue_storage_name(std::int32_t index) const {
    if (index >= 0 && static_cast<std::size_t>(index) < upvalues_.size()) {
        if (stream_mode_) {
            return frame_expression_ + ".u" + std::to_string(index);
        }
        return upvalues_[static_cast<std::size_t>(index)];
    }
    return "upvalue" + std::to_string(index);
}

std::string FunctionEmitter::constant_key_string(std::size_t index) const {
    if (index >= prototype_.constants.size()) {
        return "<invalid-constant-" + std::to_string(index) + ">";
    }
    const auto& constant = prototype_.constants[index];
    if (constant.kind == Constant::Kind::String) {
        return constant.string;
    }
    return "<non-string-constant-" + std::to_string(index) + ">";
}

std::string FunctionEmitter::constant_expr(std::size_t index, std::size_t recursion) const {
    if (index >= prototype_.constants.size()) {
        return "nil --[[invalid constant " + std::to_string(index) + "]]";
    }
    if (recursion > 32) {
        return "nil --[[recursive constant]]";
    }

    const auto& constant = prototype_.constants[index];
    switch (constant.kind) {
    case Constant::Kind::Nil:
        return "nil";
    case Constant::Kind::Boolean:
        return constant.boolean ? "true" : "false";
    case Constant::Kind::Number:
        return format_number(constant.number);
    case Constant::Kind::Integer:
        return std::to_string(constant.integer);
    case Constant::Kind::String:
        return escape_lua_string(constant.string);
    case Constant::Kind::Import:
        return import_expr(constant.import_id);
    case Constant::Kind::Vector: {
        std::string result = "vector.create(" + format_number(constant.vector.x) + ", " +
            format_number(constant.vector.y) + ", " + format_number(constant.vector.z);
        if (constant.vector.w != 0.0 || std::signbit(constant.vector.w)) {
            result += ", " + format_number(constant.vector.w);
        }
        result += ")";
        return result;
    }
    case Constant::Kind::Closure:
        return "nil --[[closure proto " + std::to_string(constant.function_index) + "]]";
    case Constant::Kind::Table:
        // A Luau table template stores hash-shape keys for allocation only;
        // those slots are nil until the following SETTABLE* instructions fill
        // them.  Emitting zero placeholders changes observable semantics and
        // produced misleading literals such as {flags = 0}.
        return "{}";
    case Constant::Kind::TableWithConstants: {
        std::vector<std::string> entries;
        entries.reserve(constant.table_entries.size());
        for (const auto& entry : constant.table_entries) {
            // Negative values are shape-only/nil entries and therefore do not
            // exist as Lua table fields.  Keep only genuinely pre-filled slots.
            if (entry.value_constant < 0) continue;
            const auto value = constant_expr(static_cast<std::size_t>(entry.value_constant), recursion + 1);
            entries.push_back("[" + constant_expr(entry.key_constant, recursion + 1) + "] = " + value);
        }
        return "{" + join(entries, ", ") + "}";
    }
    case Constant::Kind::ClassShape:
        return "nil --[[class shape constant]]";
    }
    return "nil";
}

std::string FunctionEmitter::import_expr(std::uint32_t packed) const {
    const auto count = packed >> 30;
    const std::array<std::size_t, 3> indices{
        static_cast<std::size_t>((packed >> 20) & 0x3ffU),
        static_cast<std::size_t>((packed >> 10) & 0x3ffU),
        static_cast<std::size_t>(packed & 0x3ffU),
    };

    if (count == 0 || count > 3) {
        return "nil --[[invalid import 0x" + [&] {
            std::ostringstream stream;
            stream << std::hex << std::uppercase << packed;
            return stream.str();
        }() + "]]";
    }

    std::string result;
    for (std::size_t i = 0; i < count; ++i) {
        const auto key = constant_key_string(indices[i]);
        if (i == 0) {
            result = global_name(key);
        } else {
            result = property_or_index(result, key);
        }
    }
    return result;
}

std::string FunctionEmitter::lua51_rk(std::int32_t value) const {
    if (value > 255) {
        return constant_expr(static_cast<std::size_t>(value - 256));
    }
    return register_name(value);
}

std::string FunctionEmitter::index_expr(
    std::string_view object,
    std::string_view key_expr,
    std::optional<std::string_view> literal_key
) const {
    if (literal_key && is_lua_identifier(*literal_key)) {
        return std::string(object) + "." + std::string(*literal_key);
    }
    return std::string(object) + "[" + std::string(key_expr) + "]";
}

const Instruction* FunctionEmitter::instruction_at(std::int64_t pc) const {
    if (pc < 0 || static_cast<std::size_t>(pc) >= instruction_by_pc_.size()) {
        return nullptr;
    }
    return instruction_by_pc_[static_cast<std::size_t>(pc)];
}

const Instruction* FunctionEmitter::next_instruction(const Instruction& instruction) const {
    return instruction_at(next_pc(instruction));
}

const Instruction* FunctionEmitter::previous_instruction(std::uint32_t pc) const {
    const Instruction* result = nullptr;
    for (const auto* instruction : executable_) {
        context_.check_cancelled();
        if (instruction->pc >= pc) {
            break;
        }
        result = instruction;
    }
    return result;
}

std::uint32_t FunctionEmitter::next_pc(const Instruction& instruction) const {
    return instruction.pc + instruction.width;
}

bool FunctionEmitter::valid_pc(std::int64_t pc) const {
    const auto* instruction = instruction_at(pc);
    return instruction != nullptr && !instruction->data_word;
}

std::string FunctionEmitter::closure_capture_name(const Capture& capture) const {
    switch (capture.kind) {
    case Capture::Kind::Value:
        return register_name(capture.source);
    case Capture::Kind::Reference:
        return register_storage_name(capture.source);
    case Capture::Kind::Upvalue:
    case Capture::Kind::UpvalueReference:
        return upvalue_storage_name(capture.source);
    case Capture::Kind::Unknown:
        return "upvalue_unknown";
    }
    return "upvalue_unknown";
}

std::optional<std::size_t> FunctionEmitter::active_debug_local(
    std::int32_t reg,
    std::uint32_t pc
) const {
    if (reg < 0) return std::nullopt;
    std::optional<std::size_t> best;
    for (std::size_t index = 0; index < prototype_.locals.size(); ++index) {
        const DebugLocal& local = prototype_.locals[index];
        if (local.reg != reg || local.name.empty() || pc < local.start_pc || pc >= local.end_pc)
            continue;
        if (!best || local.start_pc >= prototype_.locals[*best].start_pc)
            best = index;
    }
    return best;
}

bool FunctionEmitter::can_capture_value_lexically(
    const Instruction& instruction,
    std::int32_t reg
) const {
    if (!context_.options.preserve_debug_names || reg < 0 ||
        static_cast<std::size_t>(reg) >= register_cells_.size() ||
        register_cells_[static_cast<std::size_t>(reg)]) {
        return false;
    }

    const auto local_index = active_debug_local(reg, instruction.pc);
    if (!local_index || *local_index >= debug_local_names_.size() ||
        debug_local_names_[*local_index].empty()) {
        return false;
    }

    const DebugLocal& local = prototype_.locals[*local_index];
    for (const Instruction& candidate : prototype_.instructions) {
        if (candidate.data_word || candidate.pc <= instruction.pc ||
            candidate.pc >= local.end_pc) {
            continue;
        }
        if (instruction_writes_register(candidate, reg))
            return false;
    }
    return true;
}

void FunctionEmitter::emit_declarations(
    CodeWriter& writer,
    bool main_chunk,
    std::string_view emitted_body
) const {
    if (main_chunk && prototype_.num_parameters != 0 &&
        context_.options.include_diagnostics_as_comments) {
        writer.line("-- Warning: the main chunk declares parameters; they are represented as locals below.");
    }

    if (!main_chunk) {
        for (std::size_t i = 0; i < prototype_.num_parameters && i < registers_.size(); ++i) {
            if (register_cells_[i]) {
                writer.line(registers_[i] + " = { value = " + registers_[i] + " }");
            }
        }
    }

    std::vector<std::string> locals;
    std::vector<std::string> cell_locals;
    std::unordered_set<std::string> declared;
    auto declare_name = [&](const std::string& name, bool cell) {
        if (name.empty() || (!emitted_body.empty() && !contains_identifier(emitted_body, name)) ||
            !declared.insert(name).second) return;
        (cell ? cell_locals : locals).push_back(name);
    };
    for (std::size_t index = 0;
         index < prototype_.locals.size() && index < debug_local_names_.size();
         ++index) {
        const DebugLocal& local = prototype_.locals[index];
        if (!main_chunk && local.reg < prototype_.num_parameters && local.start_pc == 0)
            continue;
        const bool declared_at_initializer = std::any_of(
            executable_.begin(),
            executable_.end(),
            [&](const Instruction* instruction) {
                const auto direct = direct_local_declaration(*instruction, local.reg);
                return direct && *direct == index;
            }
        );
        if (declared_at_initializer)
            continue;
        declare_name(
            debug_local_names_[index],
            local.reg < register_cells_.size() && register_cells_[local.reg]
        );
    }
    for (std::size_t i = main_chunk ? 0 : prototype_.num_parameters; i < registers_.size(); ++i) {
        declare_name(registers_[i], register_cells_[i]);
    }
    for (std::size_t offset = 0; offset < locals.size(); offset += 12) {
        const auto end = std::min(locals.size(), offset + 12);
        std::vector<std::string> group(locals.begin() + static_cast<std::ptrdiff_t>(offset), locals.begin() + static_cast<std::ptrdiff_t>(end));
        writer.line("local " + join(group, ", "));
    }
    for (const auto& cell : cell_locals) {
        writer.line("local " + cell + " = { value = nil }");
    }
    if (!locals.empty() || !cell_locals.empty()) {
        writer.line();
    }
}

void FunctionEmitter::emit_local_boundaries(CodeWriter& writer, std::uint32_t pc, bool once) {
    if (state_machine_mode_ || stream_mode_ || !context_.options.preserve_debug_names) return;

    // Most instructions are not debug-local boundaries. Avoid materializing
    // every visited PC in emitted_local_boundary_pcs_; giant straight-line
    // autonomous functions may contain millions of PCs but only a handful of
    // local lifetime transitions.
    const bool is_local_boundary = std::any_of(
        prototype_.locals.begin(),
        prototype_.locals.end(),
        [pc](const DebugLocal& local) {
            return local.start_pc == pc || local.end_pc == pc;
        }
    );
    if (!is_local_boundary) return;
    if (once && !emitted_local_boundary_pcs_.insert(pc).second) return;

    auto storage = [&](std::string_view name, std::uint8_t reg) {
        return std::string(name) +
            (reg < register_cells_.size() && register_cells_[reg] ? ".value" : "");
    };

    for (std::size_t index = 0;
         index < prototype_.locals.size() && index < debug_local_names_.size();
         ++index) {
        const DebugLocal& local = prototype_.locals[index];
        if (local.end_pc != pc || debug_local_names_[index].empty() ||
            (local.reg < prototype_.num_parameters && local.start_pc == 0)) {
            continue;
        }
        const std::string destination = storage(registers_[local.reg], local.reg);
        const std::string source = storage(debug_local_names_[index], local.reg);
        if (destination != source)
            writer.line(destination + " = " + source);
    }

    for (std::size_t index = 0;
         index < prototype_.locals.size() && index < debug_local_names_.size();
         ++index) {
        const DebugLocal& local = prototype_.locals[index];
        if (local.start_pc != pc || debug_local_names_[index].empty() ||
            (local.reg < prototype_.num_parameters && local.start_pc == 0) ||
            has_direct_local_initializer(index) || folded_local_initializers_.contains(index)) {
            continue;
        }
        bool reads_incoming_value = false;
        for (const Instruction* candidate : executable_) {
            if (!candidate || candidate->pc < local.start_pc ||
                candidate->pc >= local.end_pc) {
                continue;
            }
            if (instruction_reads_register(*candidate, local.reg)) {
                reads_incoming_value = true;
                break;
            }
            if (instruction_writes_register(*candidate, local.reg))
                break;
        }
        if (!reads_incoming_value)
            continue;
        const std::string destination = storage(debug_local_names_[index], local.reg);
        const std::string source = storage(registers_[local.reg], local.reg);
        if (destination != source)
            writer.line(destination + " = " + source);
    }
}

void FunctionEmitter::emit_pc_comment(CodeWriter& writer, const Instruction& instruction) const {
    if (context_.options.include_instruction_comments) {
        writer.line("-- pc " + std::to_string(instruction.pc) + ": " + instruction.name);
    }
}

void FunctionEmitter::emit_table_template(CodeWriter& writer, std::string_view target, std::size_t constant_index) {
    if (constant_index >= prototype_.constants.size()) {
        writer.line(std::string(target) + " = nil --[[invalid table template]]");
        return;
    }

    writer.line(std::string(target) + " = " + constant_expr(constant_index));
}

void FunctionEmitter::emit_closure(CodeWriter& writer, const Instruction& instruction, std::size_t child_id) {
    naming_pc_ = instruction.pc;
    if (slice_mode_) {
        writer.line(register_name(instruction.a) + " = function(...) end" +
            (stream_mode_
                ? std::string{}
                : " --[[closure prototype " + std::to_string(child_id) + "]]"));
        return;
    }

    std::vector<CapturedBinding> captures;
    captures.reserve(instruction.captures.size());
    std::vector<std::string> self_value_captures;
    std::optional<std::string> self_reference_target;
    auto capture_name_used = [&](std::string_view name) {
        return std::any_of(captures.begin(), captures.end(), [&](const CapturedBinding& binding) {
            return binding.name == name;
        });
    };

    for (std::size_t capture_index = 0; capture_index < instruction.captures.size(); ++capture_index) {
        const auto& capture = instruction.captures[capture_index];
        if (capture.kind == Capture::Kind::Reference) {
            if (capture.source == instruction.a) {
                const auto target_local = direct_local_initializer(instruction, instruction.a);
                if (target_local && *target_local < debug_local_names_.size() &&
                    !debug_local_names_[*target_local].empty()) {
                    const std::string target_name = debug_local_names_[*target_local];
                    if (!self_reference_target)
                        writer.line("local " + target_name);
                    self_reference_target = target_name;
                    captures.push_back(CapturedBinding{target_name, false});
                    continue;
                }
            }
            if (capture.source >= 0 &&
                static_cast<std::size_t>(capture.source) < register_cells_.size() &&
                !register_cells_[static_cast<std::size_t>(capture.source)]) {
                captures.push_back(CapturedBinding{
                    register_storage_name(capture.source),
                    false,
                });
                continue;
            }

            auto capture_name =
                "__capture_reference_p" + std::to_string(prototype_.id) +
                "_pc" + std::to_string(instruction.pc) +
                "_u" + std::to_string(capture_index);
            while (
                std::find(registers_.begin(), registers_.end(), capture_name) != registers_.end() ||
                std::find(upvalues_.begin(), upvalues_.end(), capture_name) != upvalues_.end() ||
                capture_name_used(capture_name)
            ) {
                capture_name.push_back('_');
            }
            writer.line("local " + capture_name + " = " + register_storage_name(capture.source));
            captures.push_back(CapturedBinding{std::move(capture_name), true});
            continue;
        }

        if (capture.kind == Capture::Kind::Upvalue ||
            capture.kind == Capture::Kind::UpvalueReference) {
            const bool reference_cell =
                capture.source >= 0 &&
                static_cast<std::size_t>(capture.source) < upvalue_cells_.size() &&
                upvalue_cells_[static_cast<std::size_t>(capture.source)];
            captures.push_back(CapturedBinding{closure_capture_name(capture), reference_cell});
            continue;
        }

        if (capture.kind != Capture::Kind::Value) {
            captures.push_back(CapturedBinding{closure_capture_name(capture), false});
            continue;
        }

        if (capture.source == instruction.a) {
            const auto target_local = direct_local_initializer(instruction, instruction.a);
            if (target_local && *target_local < debug_local_names_.size() &&
                !debug_local_names_[*target_local].empty()) {
                captures.push_back(CapturedBinding{
                    debug_local_names_[*target_local],
                    false,
                });
                continue;
            }
        }

        if (capture.source != instruction.a &&
            can_capture_value_lexically(instruction, capture.source)) {
            captures.push_back(CapturedBinding{
                register_storage_name(capture.source),
                false,
            });
            continue;
        }

        // Luau LCT_VAL snapshots the register when the closure is created.
        // Referring to the register directly would instead give the generated
        // lexical closure reference semantics, so later register reuse could
        // silently replace the captured value.
        auto capture_name =
            "__capture_value_p" + std::to_string(prototype_.id) +
            "_pc" + std::to_string(instruction.pc) +
            "_u" + std::to_string(capture_index);
        while (
            std::find(registers_.begin(), registers_.end(), capture_name) != registers_.end() ||
            std::find(upvalues_.begin(), upvalues_.end(), capture_name) != upvalues_.end() ||
            capture_name_used(capture_name)
        ) {
            capture_name.push_back('_');
        }

        captures.push_back(CapturedBinding{capture_name, false});
        if (capture.source == instruction.a) {
            // The VM installs the new closure in the target register before
            // processing CAPTURE descriptors, so a value capture of that same
            // register captures the closure itself.
            writer.line("local " + capture_name);
            self_value_captures.push_back(std::move(capture_name));
        } else {
            writer.line("local " + capture_name + " = " + register_name(capture.source));
        }
    }

    const auto target = self_reference_target
        ? *self_reference_target
        : write_register_name(instruction, instruction.a);
    const auto& assignment_target = self_value_captures.empty() ? target : self_value_captures.front();
    writer.begin_line();
    writer.raw(assignment_target);
    writer.raw(" = ");
    owner_.emit_child_function(writer, child_id, std::move(captures));
    writer.newline();

    if (!self_value_captures.empty()) {
        for (std::size_t i = 1; i < self_value_captures.size(); ++i) {
            writer.line(self_value_captures[i] + " = " + assignment_target);
        }
        writer.line(target + " = " + assignment_target);
    }
}

void FunctionEmitter::emit_close_upvalues(CodeWriter& writer, std::int32_t first_register) {
    for (std::int32_t reg = std::max<std::int32_t>(0, first_register);
         reg < static_cast<std::int32_t>(registers_.size());
         ++reg) {
        if (!register_cells_[static_cast<std::size_t>(reg)]) {
            continue;
        }
        const auto storage = register_storage_name(reg);
        writer.line(storage + " = { value = " + storage + ".value }");
    }
}

void FunctionEmitter::emit_set_list(CodeWriter& writer, const Instruction& instruction) {
    if (module_.vm == VmKind::Lua51) {
        constexpr std::uint32_t fields_per_flush = 50;
        const auto block = instruction.c != 0 ? static_cast<std::uint32_t>(instruction.c) : instruction.aux;
        const auto start = block == 0 ? 1U : (block - 1U) * fields_per_flush + 1U;
        const auto count = instruction.b != 0
            ? static_cast<std::size_t>(instruction.b)
            : (prototype_.max_stack_size > instruction.a + 1
                ? static_cast<std::size_t>(prototype_.max_stack_size - instruction.a - 1)
                : std::size_t{0});
        for (std::size_t i = 0; i < count; ++i) {
            writer.line(
                register_name(instruction.a) + "[" + std::to_string(start + static_cast<std::uint32_t>(i)) + "] = " +
                register_name(instruction.a + 1 + static_cast<std::int32_t>(i))
            );
        }
        if (instruction.b == 0 && !stream_mode_ &&
            context_.options.include_diagnostics_as_comments) {
            writer.line("-- MULTRET SETLIST was conservatively expanded to the remaining stack registers.");
        }
    } else {
        if (instruction.c == 0) {
            const Instruction* producer = previous_instruction(instruction.pc);
            const bool dynamic_call =
                producer &&
                next_pc(*producer) == instruction.pc &&
                (producer->opcode == 21 || producer->opcode == 87) &&
                producer->c == 0 &&
                producer->a == instruction.b;
            if (dynamic_call) {
                // The CALL emitter already preserves and writes the exact
                // dynamic result list while its counted temporary is in scope.
                return;
            }

            const bool dynamic_varargs =
                producer &&
                next_pc(*producer) == instruction.pc &&
                producer->opcode == 63 &&
                producer->b == 0 &&
                producer->a >= instruction.b;
            if (dynamic_varargs) {
                const auto table = register_name(instruction.a);
                auto output_index = instruction.aux;
                for (auto reg = instruction.b; reg < producer->a; ++reg) {
                    writer.line(
                        table + "[" + std::to_string(output_index++) + "] = " + register_name(reg)
                    );
                }

                const auto loop_index = stream_mode_
                    ? std::string{"__stream_setlist_vararg_index"}
                    : "__setlist_vararg_p" + std::to_string(prototype_.id) +
                        "_pc" + std::to_string(instruction.pc);
                writer.line(
                    "for " + loop_index + " = 1, select(\"#\", ...) do"
                );
                writer.indent();
                writer.line(
                    table + "[" + std::to_string(output_index) + " + " + loop_index + " - 1] = " +
                    "select(" + loop_index + ", ...)"
                );
                writer.unindent();
                writer.line("end");
                return;
            }
        }

        const auto count = instruction.c != 0
            ? static_cast<std::size_t>(instruction.c - 1)
            : (prototype_.max_stack_size > instruction.b
                ? static_cast<std::size_t>(prototype_.max_stack_size - instruction.b)
                : std::size_t{0});
        const auto start = instruction.aux;
        for (std::size_t i = 0; i < count; ++i) {
            writer.line(
                register_name(instruction.a) + "[" + std::to_string(start + static_cast<std::uint32_t>(i)) + "] = " +
                register_name(instruction.b + static_cast<std::int32_t>(i))
            );
        }
        if (instruction.c == 0 && !stream_mode_ &&
            context_.options.include_diagnostics_as_comments) {
            writer.line("-- MULTRET SETLIST was conservatively expanded to the remaining stack registers.");
        }
    }
}

void FunctionEmitter::emit_call(
    CodeWriter& writer,
    const Instruction& instruction,
    const MethodPrep* method,
    bool tail
) {
    naming_pc_ = instruction.pc;
    const auto base = instruction.a;
    const auto arg_field = instruction.b;
    const auto result_field = instruction.c;

    bool unresolved_arguments = false;
    bool unresolved_results = false;
    std::vector<std::string> arguments;
    const auto first_arg = method ? base + 2 : base + 1;
    if (arg_field != 0) {
        const auto last_exclusive = base + arg_field;
        for (auto reg = first_arg; reg < last_exclusive; ++reg) {
            arguments.push_back(register_name(reg));
        }
    } else {
        bool resolved = false;
        const Instruction* producer = previous_instruction(instruction.pc);
        if (producer && next_pc(*producer) == instruction.pc) {
            const bool dynamic_varargs =
                (module_.vm == VmKind::Lua51 && producer->opcode == 37 && producer->b == 0) ||
                (module_.vm == VmKind::Luau && producer->opcode == 63 && producer->b == 0);
            if (dynamic_varargs && producer->a >= first_arg) {
                for (auto reg = first_arg; reg < producer->a; ++reg) {
                    arguments.push_back(register_name(reg));
                }
                arguments.push_back("...");
                resolved = true;
            } else if (producer->a >= first_arg) {
                if (const auto producer_results = call_return_count(*producer)) {
                    const auto count = producer->a - first_arg + *producer_results;
                    for (auto reg = first_arg; reg < first_arg + count && reg < prototype_.max_stack_size; ++reg) {
                        arguments.push_back(register_name(reg));
                    }
                    resolved = true;
                }
            }
        }

        // An immediately preceding MULTRET producer is authoritative static
        // evidence.  In particular, GETVARARGS followed by CALL B=0 must keep
        // `...`; a trap-time stack-top observation can see only the first nil
        // vararg and incorrectly narrow calls such as select("#", ...).
        if (!resolved) {
            if (const RuntimeCallHint* hint = runtime_call_hint(instruction); hint && hint->argument_count >= 0) {
                const auto displayed = std::max<std::int32_t>(0, hint->argument_count - (method ? 1 : 0));
                for (auto reg = first_arg; reg < first_arg + displayed && reg < prototype_.max_stack_size; ++reg) {
                    arguments.push_back(register_name(reg));
                }
                resolved = true;
            }
        }

        if (!resolved) {
            unresolved_arguments = true;
            for (auto reg = first_arg; reg < prototype_.max_stack_size; ++reg) {
                arguments.push_back(register_name(reg));
            }
        }
    }

    std::string call;
    if (method) {
        if (is_lua_identifier(method->method)) {
            call = method->object + ":" + method->method + "(" + join(arguments, ", ") + ")";
        } else {
            arguments.insert(arguments.begin(), method->object);
            call = method->object + "[" + escape_lua_string(method->method) + "](" + join(arguments, ", ") + ")";
        }
    } else {
        const RuntimeCallHint* hint = runtime_call_hint(instruction);
        const auto analyzed_path = call_paths_.find(instruction.pc);
        const std::string callee = hint && !hint->resolved_callee_conflicted &&
                !hint->resolved_callee.empty()
            ? hint->resolved_callee
            : analyzed_path != call_paths_.end()
                ? analyzed_path->second
                : register_name(base);
        call = callee + "(" + join(arguments, ", ") + ")";
    }

    if (tail) {
        if (slice_mode_ || stream_mode_) {
            emit_return_values(writer, {call}, call);
        } else {
            writer.line("return " + call);
        }
        return;
    }

    if (!stream_mode_ && dynamic_call_fuses_return(instruction)) {
        const Instruction* consumer = instruction_at(next_pc(instruction));
        std::vector<std::string> returned_values;
        const Instruction* direct_return = consumer;
        if (direct_return->opcode == 11) {
            direct_return = instruction_at(next_pc(*direct_return));
        }
        if (direct_return && direct_return->opcode == 22) {
            for (auto reg = direct_return->a; reg < base; ++reg) {
                returned_values.push_back(register_name(reg));
            }
            returned_values.push_back(call);
        } else {
            std::vector<std::string> consumer_arguments;
            for (auto reg = consumer->a + 1; reg < base; ++reg) {
                consumer_arguments.push_back(register_name(reg));
            }
            consumer_arguments.push_back(call);
            const auto consumer_call =
                register_name(consumer->a) + "(" + join(consumer_arguments, ", ") + ")";
            const Instruction* result_consumer = instruction_at(next_pc(*consumer));
            if (result_consumer && result_consumer->opcode == 11) {
                result_consumer = instruction_at(next_pc(*result_consumer));
            }
            for (auto reg = result_consumer->a; reg < consumer->a; ++reg) {
                returned_values.push_back(register_name(reg));
            }
            returned_values.push_back(consumer_call);
        }
        if (slice_mode_) {
            const std::optional<std::string_view> direct_call =
                returned_values.size() == 1 ? std::optional<std::string_view>(returned_values.front()) : std::nullopt;
            emit_return_values(writer, returned_values, direct_call);
        } else {
            writer.line("return " + join(returned_values, ", "));
        }
        return;
    }

    if (module_.vm == VmKind::Luau && result_field == 0) {
        const Instruction* consumer = instruction_at(next_pc(instruction));
        const bool dynamic_set_list =
            consumer &&
            consumer->opcode == 55 &&
            consumer->c == 0 &&
            consumer->b == base;
        if (dynamic_set_list) {
            // SETLIST C=0 consumes the exact dynamic result count from the
            // preceding CALL. Expanding only through max_stack_size loses
            // results (and trailing nil positions) before the table write.
            const auto packed = stream_mode_
                ? frame_expression_ + ".setlist_results_" + std::to_string(instruction.pc)
                : "__setlist_results_p" + std::to_string(prototype_.id) +
                    "_pc" + std::to_string(instruction.pc);
            if (stream_mode_) {
                writer.line(packed + " = table.pack(" + call + ")");
            } else {
                writer.line(
                    "local " + packed +
                    " = (function(...) return { n = select(\"#\", ...), ... } end)(" + call + ")"
                );
            }
            for (auto reg = base; reg < prototype_.max_stack_size; ++reg) {
                writer.line(
                    write_register_name(instruction, reg) + " = " + packed + "[" +
                    std::to_string(reg - base + 1) + "]"
                );
            }

            const auto loop_index = stream_mode_
                ? std::string{"__stream_setlist_result_index"}
                : packed + "_index";
            writer.line("for " + loop_index + " = 1, " + packed + ".n do");
            writer.indent();
            writer.line(
                register_name(consumer->a) + "[" + std::to_string(consumer->aux) + " + " +
                loop_index + " - 1] = " + packed + "[" + loop_index + "]"
            );
            writer.unindent();
            writer.line("end");
            if (unresolved_arguments && !stream_mode_ &&
                context_.options.include_diagnostics_as_comments) {
                writer.line("-- MULTRET call argument width was conservatively expanded to the function stack frame.");
            }
            return;
        }
    }

    if (result_field == 1) {
        writer.line(call);
    } else {
        std::vector<std::string> results;
        std::optional<std::int32_t> result_count;
        if (result_field == 0) result_count = call_return_count(instruction);
        else result_count = std::max<std::int32_t>(0, result_field - 1);

        if (result_count) {
            for (auto reg = base; reg < base + *result_count && reg < prototype_.max_stack_size; ++reg) {
                results.push_back(write_register_name(instruction, reg));
            }
        } else {
            unresolved_results = true;
            for (auto reg = base; reg < prototype_.max_stack_size; ++reg) {
                results.push_back(write_register_name(instruction, reg));
            }
        }
        if (results.empty()) {
            writer.line(call);
        } else {
            writer.line(join(results, ", ") + " = " + call);
        }
    }

    if ((unresolved_arguments || unresolved_results) && !stream_mode_ &&
        context_.options.include_diagnostics_as_comments) {
        writer.line("-- MULTRET call width was conservatively expanded to the function stack frame.");
    }
}

void FunctionEmitter::emit_return_values(
    CodeWriter& writer,
    const std::vector<std::string>& values,
    std::optional<std::string_view> direct_call
) const {
    if (!slice_mode_ && !stream_mode_) {
        writer.line(values.empty() ? "return" : "return " + join(values, ", "));
        return;
    }

    if (direct_call) {
        writer.line("--[[return]] " + std::string(*direct_call));
    } else if (values.empty()) {
        writer.line("--[[return]]");
    } else {
        // A bare variable or comma-separated expression list is not a valid
        // Luau statement. Keep the returned values visible on the ignored
        // return marker without manufacturing one closure per dynamic return.
        writer.line("--[[return]] -- values: " + join(values, ", "));
    }
}

void FunctionEmitter::emit_return(CodeWriter& writer, const Instruction& instruction) {
    naming_pc_ = instruction.pc;
    const auto first = instruction.a;
    const auto count_field = instruction.b;
    if (count_field == 1) {
        emit_return_values(writer, {});
        return;
    }

    bool unresolved = false;
    std::vector<std::string> values;
    if (count_field == 0) {
        bool resolved = false;
        const Instruction* producer = previous_instruction(instruction.pc);
        if (producer && next_pc(*producer) == instruction.pc) {
            const bool dynamic_varargs =
                (module_.vm == VmKind::Lua51 && producer->opcode == 37 && producer->b == 0) ||
                (module_.vm == VmKind::Luau && producer->opcode == 63 && producer->b == 0);
            if (dynamic_varargs && producer->a >= first) {
                for (auto reg = first; reg < producer->a; ++reg) values.push_back(register_name(reg));
                values.push_back("...");
                resolved = true;
            } else if (producer->a >= first) {
                if (const auto producer_results = call_return_count(*producer)) {
                    const auto count = producer->a - first + *producer_results;
                    for (auto reg = first; reg < first + count && reg < prototype_.max_stack_size; ++reg) {
                        values.push_back(register_name(reg));
                    }
                    resolved = true;
                }
            }
        }
        if (!resolved) {
            unresolved = true;
            for (auto reg = first; reg < prototype_.max_stack_size; ++reg) {
                values.push_back(register_name(reg));
            }
        }
    } else {
        for (auto reg = first; reg < first + count_field - 1; ++reg) {
            values.push_back(register_name(reg));
        }
    }
    emit_return_values(writer, values);
    if (unresolved && !stream_mode_ && context_.options.include_diagnostics_as_comments) {
        writer.line("-- MULTRET return width was conservatively expanded to the function stack frame.");
    }
}

void FunctionEmitter::emit_method_prep(CodeWriter& writer, const Instruction& instruction) {
    naming_pc_ = instruction.pc;
    if (module_.vm == VmKind::Lua51) {
        const auto object = register_name(instruction.b);
        const auto key = lua51_rk(instruction.c);
        std::optional<std::string_view> literal;
        std::string literal_storage;
        if (instruction.c > 255) {
            const auto index = static_cast<std::size_t>(instruction.c - 256);
            if (index < prototype_.constants.size() && prototype_.constants[index].kind == Constant::Kind::String) {
                literal_storage = prototype_.constants[index].string;
                literal = literal_storage;
            }
        }
        writer.line(register_name(instruction.a + 1) + " = " + object);
        writer.line(register_name(instruction.a) + " = " + index_expr(object, key, literal));
    } else {
        const auto key_index = instruction.opcode == 85
            ? static_cast<std::size_t>(instruction.aux & 0xffffU)
            : static_cast<std::size_t>(instruction.aux);
        const auto method = constant_key_string(key_index);
        const auto object = register_name(instruction.b);
        writer.line(register_name(instruction.a + 1) + " = " + object);
        writer.line(register_name(instruction.a) + " = " + property_or_index(object, method));
    }
}

void FunctionEmitter::emit_instruction(
    CodeWriter& writer,
    const Instruction& instruction,
    const MethodPrep* method
) {
    naming_pc_ = instruction.pc;
    emit_pc_comment(writer, instruction);

    if (module_.vm == VmKind::Lua51) {
        switch (instruction.opcode) {
        case 0: // MOVE
            writer.line(register_name(instruction.a) + " = " + register_name(instruction.b));
            break;
        case 1: // LOADK
            writer.line(register_name(instruction.a) + " = " + constant_expr(static_cast<std::size_t>(instruction.bx)));
            break;
        case 2: // LOADBOOL
            writer.line(register_name(instruction.a) + " = " + (instruction.b != 0 ? "true" : "false"));
            break;
        case 3: // LOADNIL
            for (auto reg = instruction.a; reg <= instruction.b; ++reg) {
                writer.line(register_name(reg) + " = nil");
            }
            break;
        case 4: // GETUPVAL
            writer.line(register_name(instruction.a) + " = " + upvalue_name(instruction.b));
            break;
        case 5: { // GETGLOBAL
            const auto key = constant_key_string(static_cast<std::size_t>(instruction.bx));
            writer.line(register_name(instruction.a) + " = " + global_name(key));
            break;
        }
        case 6: { // GETTABLE
            std::optional<std::string_view> literal;
            std::string storage;
            if (instruction.c > 255) {
                const auto index = static_cast<std::size_t>(instruction.c - 256);
                if (index < prototype_.constants.size() && prototype_.constants[index].kind == Constant::Kind::String) {
                    storage = prototype_.constants[index].string;
                    literal = storage;
                }
            }
            writer.line(
                register_name(instruction.a) + " = " +
                index_expr(register_name(instruction.b), lua51_rk(instruction.c), literal)
            );
            break;
        }
        case 7: { // SETGLOBAL
            const auto key = constant_key_string(static_cast<std::size_t>(instruction.bx));
            writer.line(global_name(key) + " = " + register_name(instruction.a));
            break;
        }
        case 8: // SETUPVAL
            writer.line(upvalue_name(instruction.b) + " = " + register_name(instruction.a));
            break;
        case 9: { // SETTABLE
            std::optional<std::string_view> literal;
            std::string storage;
            if (instruction.b > 255) {
                const auto index = static_cast<std::size_t>(instruction.b - 256);
                if (index < prototype_.constants.size() && prototype_.constants[index].kind == Constant::Kind::String) {
                    storage = prototype_.constants[index].string;
                    literal = storage;
                }
            }
            writer.line(
                index_expr(register_name(instruction.a), lua51_rk(instruction.b), literal) + " = " +
                lua51_rk(instruction.c)
            );
            break;
        }
        case 10: // NEWTABLE
            writer.line(register_name(instruction.a) + " = {}");
            break;
        case 11: // SELF
            if (method) {
                emit_call(writer, *next_instruction(instruction), method, false);
            } else {
                emit_method_prep(writer, instruction);
            }
            break;
        case 12: case 13: case 14: case 15: case 16: case 17: {
            static constexpr std::array<std::string_view, 6> operations{"+", "-", "*", "/", "%", "^"};
            writer.line(
                register_name(instruction.a) + " = (" + lua51_rk(instruction.b) + " " +
                std::string(operations[instruction.opcode - 12]) + " " + lua51_rk(instruction.c) + ")"
            );
            break;
        }
        case 18:
            writer.line(register_name(instruction.a) + " = -(" + register_name(instruction.b) + ")");
            break;
        case 19:
            writer.line(register_name(instruction.a) + " = not (" + register_name(instruction.b) + ")");
            break;
        case 20:
            writer.line(register_name(instruction.a) + " = #(" + register_name(instruction.b) + ")");
            break;
        case 21: { // CONCAT
            std::vector<std::string> values;
            for (auto reg = instruction.b; reg <= instruction.c; ++reg) {
                values.push_back(register_name(reg));
            }
            writer.line(register_name(instruction.a) + " = " + join(values, " .. "));
            break;
        }
        case 28:
            emit_call(writer, instruction, method, false);
            break;
        case 29:
            emit_call(writer, instruction, method, true);
            break;
        case 30:
            emit_return(writer, instruction);
            break;
        case 34:
            emit_set_list(writer, instruction);
            break;
        case 35:
            emit_close_upvalues(writer, instruction.a);
            if (context_.options.include_instruction_comments) {
                writer.line("-- CLOSE upvalues at and above " + register_name(instruction.a));
            }
            break;
        case 36: {
            if (instruction.bx >= 0 && static_cast<std::size_t>(instruction.bx) < prototype_.children.size()) {
                emit_closure(writer, instruction, prototype_.children[static_cast<std::size_t>(instruction.bx)]);
            } else {
                writer.line(register_name(instruction.a) + " = function(...) error(\"invalid child prototype\") end");
            }
            break;
        }
        case 37: { // VARARG
            if (instruction.b == 1) {
                break;
            }
            std::vector<std::string> targets;
            if (instruction.b == 0) {
                for (auto reg = instruction.a; reg < prototype_.max_stack_size; ++reg) {
                    targets.push_back(register_name(reg));
                }
            } else {
                for (auto reg = instruction.a; reg < instruction.a + instruction.b - 1; ++reg) {
                    targets.push_back(register_name(reg));
                }
            }
            if (!targets.empty()) {
                writer.line(join(targets, ", ") + " = ...");
            }
            if (instruction.b == 0 && !stream_mode_ &&
                context_.options.include_diagnostics_as_comments) {
                writer.line("-- MULTRET vararg width was conservatively expanded to the function stack frame.");
            }
            break;
        }
        default:
            if (instruction.opcode >= 22 && instruction.opcode <= 33) {
                // Control-flow opcodes are emitted by the flow/structuring layer.
                break;
            }
            if (!stream_mode_ && context_.options.include_diagnostics_as_comments) {
                writer.line("-- unsupported Lua 5.1 opcode " + instruction.name);
            }
            break;
        }
        return;
    }

    // Luau
    switch (instruction.opcode) {
    case 0:
        if (context_.options.include_instruction_comments) writer.line("-- NOP");
        break;
    case 1:
        if (!stream_mode_ && context_.options.include_diagnostics_as_comments)
            writer.line("-- debugger BREAK opcode");
        break;
    case 2:
        writer.line(write_register_name(instruction, instruction.a) + " = nil");
        break;
    case 3:
        writer.line(write_register_name(instruction, instruction.a) + " = " +
            (instruction.b != 0 ? "true" : "false"));
        break;
    case 4:
        writer.line(write_register_name(instruction, instruction.a) + " = " +
            std::to_string(instruction.d));
        break;
    case 5:
        writer.line(write_register_name(instruction, instruction.a) + " = " +
            constant_expr(static_cast<std::size_t>(instruction.d)));
        break;
    case 6:
        writer.line(write_register_name(instruction, instruction.a) + " = " +
            register_name(instruction.b));
        break;
    case 7: {
        const auto key = constant_key_string(instruction.aux);
        writer.line(write_register_name(instruction, instruction.a) + " = " + global_name(key));
        break;
    }
    case 8: {
        const auto key = constant_key_string(instruction.aux);
        writer.line(global_name(key) + " = " + register_name(instruction.a));
        break;
    }
    case 9:
        writer.line(write_register_name(instruction, instruction.a) + " = " + upvalue_name(instruction.b));
        break;
    case 10:
        writer.line(upvalue_name(instruction.b) + " = " + register_name(instruction.a));
        break;
    case 11:
        emit_close_upvalues(writer, instruction.a);
        if (context_.options.include_instruction_comments) {
            writer.line("-- CLOSEUPVALS at and above " + register_name(instruction.a));
        }
        break;
    case 12:
        writer.line(write_register_name(instruction, instruction.a) + " = " + import_expr(instruction.aux));
        break;
    case 13:
        writer.line(write_register_name(instruction, instruction.a) + " = " +
            register_name(instruction.b) + "[" + register_name(instruction.c) + "]");
        break;
    case 14:
        writer.line(register_name(instruction.b) + "[" + register_name(instruction.c) + "] = " + register_name(instruction.a));
        break;
    case 15: case 83: {
        const auto key_index = instruction.opcode == 83
            ? static_cast<std::size_t>(instruction.aux & 0xffffU)
            : static_cast<std::size_t>(instruction.aux);
        const auto key = constant_key_string(key_index);
        writer.line(write_register_name(instruction, instruction.a) + " = " +
            property_or_index(register_name(instruction.b), key));
        break;
    }
    case 16: case 84: {
        const auto key_index = instruction.opcode == 84
            ? static_cast<std::size_t>(instruction.aux & 0xffffU)
            : static_cast<std::size_t>(instruction.aux);
        const auto key = constant_key_string(key_index);
        writer.line(property_or_index(register_name(instruction.b), key) + " = " + register_name(instruction.a));
        break;
    }
    case 17:
        writer.line(write_register_name(instruction, instruction.a) + " = " +
            register_name(instruction.b) + "[" + std::to_string(instruction.c + 1) + "]");
        break;
    case 18:
        writer.line(register_name(instruction.b) + "[" + std::to_string(instruction.c + 1) + "] = " + register_name(instruction.a));
        break;
    case 19: {
        if (instruction.d >= 0 && static_cast<std::size_t>(instruction.d) < prototype_.children.size()) {
            emit_closure(writer, instruction, prototype_.children[static_cast<std::size_t>(instruction.d)]);
        } else {
            writer.line(register_name(instruction.a) + " = function(...) error(\"invalid child prototype\") end");
        }
        break;
    }
    case 20: case 85:
        if (method) {
            emit_call(writer, *next_instruction(instruction), method, false);
        } else {
            emit_method_prep(writer, instruction);
        }
        break;
    case 21: case 87:
        emit_call(writer, instruction, method, false);
        break;
    case 22:
        emit_return(writer, instruction);
        break;
    case 33: case 34: case 35: case 36: case 37: case 38:
    case 45: case 46: case 81: {
        std::string op;
        switch (instruction.opcode) {
        case 33: op = "+"; break;
        case 34: op = "-"; break;
        case 35: op = "*"; break;
        case 36: op = "/"; break;
        case 37: op = "%"; break;
        case 38: op = "^"; break;
        case 45: op = "and"; break;
        case 46: op = "or"; break;
        case 81: op = "//"; break;
        default: break;
        }
        writer.line(write_register_name(instruction, instruction.a) + " = (" +
            register_name(instruction.b) + " " + op + " " + register_name(instruction.c) + ")");
        break;
    }
    case 39: case 40: case 41: case 42: case 43: case 44:
    case 47: case 48: case 82: {
        std::string op;
        switch (instruction.opcode) {
        case 39: op = "+"; break;
        case 40: op = "-"; break;
        case 41: op = "*"; break;
        case 42: op = "/"; break;
        case 43: op = "%"; break;
        case 44: op = "^"; break;
        case 47: op = "and"; break;
        case 48: op = "or"; break;
        case 82: op = "//"; break;
        default: break;
        }
        writer.line(write_register_name(instruction, instruction.a) + " = (" +
            register_name(instruction.b) + " " + op + " " +
            constant_expr(static_cast<std::size_t>(instruction.c)) + ")");
        break;
    }
    case 49: {
        std::vector<std::string> values;
        for (auto reg = instruction.b; reg <= instruction.c; ++reg) {
            values.push_back(register_name(reg));
        }
        writer.line(write_register_name(instruction, instruction.a) + " = " + join(values, " .. "));
        break;
    }
    case 50:
        writer.line(write_register_name(instruction, instruction.a) + " = not (" +
            register_name(instruction.b) + ")");
        break;
    case 51:
        writer.line(write_register_name(instruction, instruction.a) + " = -(" +
            register_name(instruction.b) + ")");
        break;
    case 52:
        writer.line(write_register_name(instruction, instruction.a) + " = #(" +
            register_name(instruction.b) + ")");
        break;
    case 53:
        writer.line(write_register_name(instruction, instruction.a) + " = {}");
        break;
    case 54:
        emit_table_template(
            writer,
            write_register_name(instruction, instruction.a),
            static_cast<std::size_t>(instruction.d)
        );
        break;
    case 55:
        emit_set_list(writer, instruction);
        break;
    case 62:
        if (!stream_mode_ && context_.options.include_diagnostics_as_comments)
            writer.line("-- NATIVECALL pseudo-instruction");
        break;
    case 63: {
        if (instruction.b == 1) break;
        std::vector<std::string> targets;
        if (instruction.b == 0) {
            for (auto reg = instruction.a; reg < prototype_.max_stack_size; ++reg) {
                targets.push_back(write_register_name(instruction, reg));
            }
        } else {
            for (auto reg = instruction.a; reg < instruction.a + instruction.b - 1; ++reg) {
                targets.push_back(write_register_name(instruction, reg));
            }
        }
        if (!targets.empty()) writer.line(join(targets, ", ") + " = ...");
        if (instruction.b == 0 && !stream_mode_ &&
            context_.options.include_diagnostics_as_comments)
            writer.line("-- MULTRET vararg width was conservatively expanded to the function stack frame.");
        break;
    }
    case 64: {
        if (instruction.d >= 0 && static_cast<std::size_t>(instruction.d) < prototype_.constants.size() &&
            prototype_.constants[static_cast<std::size_t>(instruction.d)].kind == Constant::Kind::Closure) {
            emit_closure(
                writer,
                instruction,
                prototype_.constants[static_cast<std::size_t>(instruction.d)].function_index
            );
        } else {
            writer.line(register_name(instruction.a) + " = function(...) error(\"invalid closure constant\") end");
        }
        break;
    }
    case 65:
        if (context_.options.include_instruction_comments) writer.line("-- PREPVARARGS");
        break;
    case 66:
        writer.line(write_register_name(instruction, instruction.a) + " = " +
            constant_expr(instruction.aux));
        break;
    case 86: {
        const auto key = constant_key_string(static_cast<std::size_t>(instruction.aux));
        writer.line(property_or_index(register_name(instruction.a), key) + " = " +
            register_name(instruction.c));
        break;
    }
    case 68: case 73: case 74: case 75: case 60:
        if (context_.options.include_instruction_comments) writer.line("-- " + instruction.name + " optimization hint");
        break;
    case 69:
        if (context_.options.include_instruction_comments) writer.line("-- COVERAGE");
        break;
    case 70:
        if (context_.options.include_instruction_comments) writer.line("-- CAPTURE descriptor");
        break;
    case 71:
        writer.line(write_register_name(instruction, instruction.a) + " = (" +
            constant_expr(static_cast<std::size_t>(instruction.b)) + " - " +
            register_name(instruction.c) + ")");
        break;
    case 72:
        writer.line(write_register_name(instruction, instruction.a) + " = (" +
            constant_expr(static_cast<std::size_t>(instruction.b)) + " / " +
            register_name(instruction.c) + ")");
        break;
    default:
        if ((instruction.opcode >= 23 && instruction.opcode <= 32) ||
            (instruction.opcode >= 56 && instruction.opcode <= 61) || instruction.opcode == 67 ||
            (instruction.opcode >= 76 && instruction.opcode <= 80)) {
            break;
        }
        if (!stream_mode_ && context_.options.include_diagnostics_as_comments) {
            writer.line("-- unsupported Luau opcode " + instruction.name);
        }
        break;
    }
}

Flow FunctionEmitter::flow_for(const Instruction& instruction) const {
    naming_pc_ = instruction.pc;
    Flow flow;
    flow.next = next_pc(instruction);

    if (module_.vm == VmKind::Lua51) {
        auto comparison_with_following_jump = [&](std::string condition) {
            flow.kind = Flow::Kind::Conditional;
            flow.condition = std::move(condition);
            const auto* next = instruction_at(static_cast<std::int64_t>(instruction.pc) + 1);
            if (next && next->opcode == 22) {
                flow.true_target = static_cast<std::int64_t>(next->pc) + 1 + next->sbx;
                flow.false_target = static_cast<std::int64_t>(next->pc) + next->width;
                flow.next = static_cast<std::uint32_t>(flow.false_target);
            } else {
                flow.true_target = static_cast<std::int64_t>(instruction.pc) + 1;
                flow.false_target = static_cast<std::int64_t>(instruction.pc) + 2;
                flow.next = static_cast<std::uint32_t>(flow.false_target);
            }
        };

        switch (instruction.opcode) {
        case 2:
            if (instruction.c != 0) {
                flow.kind = Flow::Kind::Jump;
                flow.pre.push_back(
                    register_name(instruction.a) + " = " + (instruction.b != 0 ? "true" : "false")
                );
                flow.target = static_cast<std::int64_t>(instruction.pc) + 2;
            }
            break;
        case 22:
            flow.kind = Flow::Kind::Jump;
            flow.target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.sbx;
            break;
        case 23: case 24: case 25: {
            std::string op = instruction.opcode == 23 ? "==" : instruction.opcode == 24 ? "<" : "<=";
            const auto predicate = "(" + lua51_rk(instruction.b) + " " + op + " " + lua51_rk(instruction.c) + ")";
            comparison_with_following_jump(instruction.a != 0 ? predicate : negate(predicate));
            break;
        }
        case 26: {
            const auto predicate = instruction.c != 0
                ? register_name(instruction.a)
                : negate(register_name(instruction.a));
            comparison_with_following_jump(predicate);
            break;
        }
        case 27: {
            const auto predicate = instruction.c != 0
                ? register_name(instruction.b)
                : negate(register_name(instruction.b));
            comparison_with_following_jump(predicate);
            flow.true_prefix.push_back(register_name(instruction.a) + " = " + register_name(instruction.b));
            break;
        }
        case 29:
        case 30:
            flow.kind = Flow::Kind::Return;
            break;
        case 31: {
            flow.kind = Flow::Kind::Conditional;
            flow.pre.push_back(register_name(instruction.a) + " = " + register_name(instruction.a) + " + " + register_name(instruction.a + 2));
            flow.condition = "((" + register_name(instruction.a + 2) + " > 0 and " + register_name(instruction.a) + " <= " + register_name(instruction.a + 1) + ") or (" +
                register_name(instruction.a + 2) + " <= 0 and " + register_name(instruction.a) + " >= " + register_name(instruction.a + 1) + "))";
            flow.true_prefix.push_back(register_name(instruction.a + 3) + " = " + register_name(instruction.a));
            flow.true_target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.sbx;
            flow.false_target = static_cast<std::int64_t>(instruction.pc) + 1;
            break;
        }
        case 32:
            flow.kind = Flow::Kind::Jump;
            flow.pre.push_back(register_name(instruction.a) + " = " + register_name(instruction.a) + " - " + register_name(instruction.a + 2));
            flow.target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.sbx;
            break;
        case 33: {
            const auto variable_count = std::max<std::int32_t>(1, instruction.c);
            std::vector<std::string> variables;
            variables.reserve(static_cast<std::size_t>(variable_count));
            for (auto i = 0; i < variable_count; ++i) {
                variables.push_back(register_name(instruction.a + 3 + i));
            }
            flow.pre.push_back(
                join(variables, ", ") + " = " + register_name(instruction.a) + "(" +
                register_name(instruction.a + 1) + ", " + register_name(instruction.a + 2) + ")"
            );
            const auto condition = register_name(instruction.a + 3) + " ~= nil";
            comparison_with_following_jump(condition);
            flow.true_prefix.push_back(register_name(instruction.a + 2) + " = " + register_name(instruction.a + 3));
            break;
        }
        default:
            break;
        }
        return flow;
    }

    switch (instruction.opcode) {
    case 3:
        if (instruction.c != 0) {
            flow.kind = Flow::Kind::Jump;
            flow.pre.push_back(
                register_name(instruction.a) + " = " + (instruction.b != 0 ? "true" : "false")
            );
            flow.target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.c;
        }
        break;
    case 21: case 87:
        if (dynamic_call_fuses_return(instruction)) {
            flow.kind = Flow::Kind::Return;
        }
        break;
    case 88:
        flow.kind = Flow::Kind::Conditional;
        flow.condition = "true";
        flow.true_target = next_pc(instruction);
        flow.false_target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.d;
        break;
    case 22:
        flow.kind = Flow::Kind::Return;
        break;
    case 23: case 24:
        flow.kind = Flow::Kind::Jump;
        flow.target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.d;
        break;
    case 25:
        flow.kind = Flow::Kind::Conditional;
        flow.condition = register_name(instruction.a);
        flow.true_target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.d;
        flow.false_target = next_pc(instruction);
        break;
    case 26:
        flow.kind = Flow::Kind::Conditional;
        flow.condition = negate(register_name(instruction.a));
        flow.true_target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.d;
        flow.false_target = next_pc(instruction);
        break;
    case 27: case 28: case 29: case 30: case 31: case 32: {
        std::string op;
        switch (instruction.opcode) {
        case 27: op = "=="; break;
        case 28: op = "<="; break;
        case 29: op = "<"; break;
        case 30: op = "~="; break;
        case 31: op = ">"; break;
        case 32: op = ">="; break;
        default: break;
        }
        flow.kind = Flow::Kind::Conditional;
        flow.condition = "(" + register_name(instruction.a) + " " + op + " " + register_name(static_cast<std::int32_t>(instruction.aux & 0xffU)) + ")";
        flow.true_target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.d;
        flow.false_target = next_pc(instruction);
        break;
    }
    case 56:
        flow.kind = Flow::Kind::Conditional;
        flow.condition = "((" + register_name(instruction.a + 1) + " > 0 and " + register_name(instruction.a + 2) + " <= " + register_name(instruction.a) + ") or (" +
            register_name(instruction.a + 1) + " <= 0 and " + register_name(instruction.a) + " <= " + register_name(instruction.a + 2) + "))";
        flow.true_target = next_pc(instruction);
        flow.false_target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.d;
        break;
    case 57:
        flow.kind = Flow::Kind::Conditional;
        flow.pre.push_back(register_name(instruction.a + 2) + " = " + register_name(instruction.a + 2) + " + " + register_name(instruction.a + 1));
        flow.condition = "((" + register_name(instruction.a + 1) + " > 0 and " + register_name(instruction.a + 2) + " <= " + register_name(instruction.a) + ") or (" +
            register_name(instruction.a + 1) + " <= 0 and " + register_name(instruction.a) + " <= " + register_name(instruction.a + 2) + "))";
        flow.true_target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.d;
        flow.false_target = next_pc(instruction);
        break;
    case 58: {
        const auto variable_count = std::max<std::int32_t>(
            1,
            static_cast<std::int32_t>(instruction.aux & 0xffU)
        );
        std::vector<std::string> variables;
        for (auto i = 0; i < variable_count; ++i) {
            variables.push_back(register_name(instruction.a + 3 + i));
        }
        flow.pre.push_back(
            join(variables, ", ") + " = " + register_name(instruction.a) + "(" +
            register_name(instruction.a + 1) + ", " + register_name(instruction.a + 2) + ")"
        );
        flow.kind = Flow::Kind::Conditional;
        flow.condition = register_name(instruction.a + 3) + " ~= nil";
        flow.true_prefix.push_back(register_name(instruction.a + 2) + " = " + register_name(instruction.a + 3));
        flow.true_target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.d;
        flow.false_target = next_pc(instruction);
        break;
    }
    case 59: case 61: case 76:
        flow.kind = Flow::Kind::Jump;
        flow.target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.d;
        break;
    case 67:
        flow.kind = Flow::Kind::Jump;
        flow.target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.e;
        break;
    case 77: case 78: case 79: case 80: {
        std::string rhs;
        if (instruction.opcode == 77) {
            rhs = "nil";
        } else if (instruction.opcode == 78) {
            rhs = (instruction.aux & 1U) != 0 ? "true" : "false";
        } else {
            rhs = constant_expr(static_cast<std::size_t>(instruction.aux & 0xffffffU));
        }
        auto condition = "(" + register_name(instruction.a) + " == " + rhs + ")";
        if ((instruction.aux >> 31) != 0) {
            condition = negate(condition);
        }
        flow.kind = Flow::Kind::Conditional;
        flow.condition = std::move(condition);
        flow.true_target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.d;
        flow.false_target = next_pc(instruction);
        break;
    }
    default:
        break;
    }
    return flow;
}

bool FunctionEmitter::is_unconditional_jump(const Instruction& instruction, std::int64_t* target) const {
    const auto flow = flow_for(instruction);
    if (flow.kind != Flow::Kind::Jump) {
        return false;
    }
    if (target) {
        *target = flow.target;
    }
    return true;
}

void FunctionEmitter::discover_loops() {
    constexpr std::size_t progress_interval = 1'000'000;
    // Explicit numeric and generic loop opcodes are substantially more reliable than
    // trying to infer these loops from generic dominance relationships.
    std::size_t processed = 0;
    if (executable_.size() >= progress_interval)
        context_.progress("discovering loop structure", 0, executable_.size());
    for (const auto* instruction : executable_) {
        context_.check_cancelled();
        if (module_.vm == VmKind::Lua51 && instruction->opcode == 32) { // FORPREP
            const auto tail_pc = static_cast<std::int64_t>(instruction->pc) + 1 + instruction->sbx;
            const auto* tail = instruction_at(tail_pc);
            if (tail && tail->opcode == 31) {
                const auto body_start = instruction->pc + 1;
                const auto back = static_cast<std::int64_t>(tail->pc) + 1 + tail->sbx;
                if (back == body_start) {
                    loops_[instruction->pc] = LoopPattern{
                        LoopPattern::Kind::NumericLua51,
                        instruction->pc,
                        body_start,
                        tail->pc,
                        tail->pc + tail->width,
                        instruction->a,
                        1,
                    };
                }
            }
        }

        if (module_.vm == VmKind::Luau && instruction->opcode == 56) { // FORNPREP
            const auto body_start = next_pc(*instruction);
            const auto exit = static_cast<std::int64_t>(instruction->pc) + 1 + instruction->d;
            if (exit > static_cast<std::int64_t>(body_start)) {
                for (const auto* candidate : executable_) {
                    if (candidate->pc < body_start || candidate->pc >= static_cast<std::uint32_t>(exit)) continue;
                    if (candidate->opcode != 57) continue;
                    const auto back = static_cast<std::int64_t>(candidate->pc) + 1 + candidate->d;
                    if (back == body_start && next_pc(*candidate) == static_cast<std::uint32_t>(exit)) {
                        loops_[instruction->pc] = LoopPattern{
                            LoopPattern::Kind::NumericLuau,
                            instruction->pc,
                            body_start,
                            candidate->pc,
                            static_cast<std::uint32_t>(exit),
                            instruction->a,
                            1,
                        };
                        break;
                    }
                }
            }
        }

        if (module_.vm == VmKind::Luau && (instruction->opcode == 59 || instruction->opcode == 61 || instruction->opcode == 76)) {
            const auto body_start = next_pc(*instruction);
            const auto tail_pc = static_cast<std::int64_t>(instruction->pc) + 1 + instruction->d;
            const auto* tail = instruction_at(tail_pc);
            if (tail && tail->opcode == 58) {
                const auto back = static_cast<std::int64_t>(tail->pc) + 1 + tail->d;
                if (back == body_start) {
                    loops_[instruction->pc] = LoopPattern{
                        LoopPattern::Kind::GenericLuau,
                        instruction->pc,
                        body_start,
                        tail->pc,
                        next_pc(*tail),
                        instruction->a,
                        static_cast<std::int32_t>(tail->aux & 0xffU),
                    };
                }
            }
        }

        if (module_.vm == VmKind::Lua51 && instruction->opcode == 33) { // TFORLOOP + JMP back
            const auto* jump = instruction_at(static_cast<std::int64_t>(instruction->pc) + 1);
            if (!jump || jump->opcode != 22) continue;
            const auto body_start = static_cast<std::int64_t>(jump->pc) + 1 + jump->sbx;
            if (body_start >= 0 && body_start < static_cast<std::int64_t>(instruction->pc)) {
                loops_[static_cast<std::uint32_t>(body_start)] = LoopPattern{
                    LoopPattern::Kind::GenericLua51,
                    static_cast<std::uint32_t>(body_start),
                    static_cast<std::uint32_t>(body_start),
                    instruction->pc,
                    jump->pc + jump->width,
                    instruction->a,
                    instruction->c,
                };
            }
        }
        ++processed;
        if (executable_.size() >= progress_interval &&
            (processed % progress_interval == 0 || processed == executable_.size())) {
            context_.progress("discovering loop structure", processed, executable_.size());
        }
    }
}

void FunctionEmitter::discover_repeats() {
    constexpr std::size_t progress_interval = 1'000'000;
    std::size_t processed = 0;
    if (executable_.size() >= progress_interval)
        context_.progress("discovering repeat structure", 0, executable_.size());
    for (const auto* instruction : executable_) {
        context_.check_cancelled();
        const auto flow = flow_for(*instruction);
        if (flow.kind != Flow::Kind::Conditional || !flow.pre.empty() || !flow.true_prefix.empty() || !flow.false_prefix.empty()) {
            continue;
        }

        std::int64_t start = -1;
        std::int64_t exit = -1;
        std::string condition_to_exit;
        if (flow.true_target < static_cast<std::int64_t>(instruction->pc) && flow.false_target > static_cast<std::int64_t>(instruction->pc)) {
            start = flow.true_target;
            exit = flow.false_target;
            condition_to_exit = negate(flow.condition);
        } else if (flow.false_target < static_cast<std::int64_t>(instruction->pc) && flow.true_target > static_cast<std::int64_t>(instruction->pc)) {
            start = flow.false_target;
            exit = flow.true_target;
            condition_to_exit = flow.condition;
        }
        if (start >= 0 && exit >= 0 && valid_pc(start)) {
            repeats_[static_cast<std::uint32_t>(start)] = RepeatPattern{
                static_cast<std::uint32_t>(start),
                instruction->pc,
                static_cast<std::uint32_t>(exit),
                std::move(condition_to_exit),
            };
        }
        ++processed;
        if (executable_.size() >= progress_interval &&
            (processed % progress_interval == 0 || processed == executable_.size())) {
            context_.progress("discovering repeat structure", processed, executable_.size());
        }
    }
}

bool FunctionEmitter::try_emit_loop(
    CodeWriter& writer,
    std::uint32_t& pc,
    std::uint32_t stop,
    std::size_t depth
) {
    const auto repeat = repeats_.find(pc);
    if (repeat != repeats_.end() && repeat->second.exit <= stop) {
        const auto pattern = repeat->second;
        writer.line("repeat");
        writer.indent();
        if (!emit_range(writer, pattern.start, pattern.tail, depth + 1, pattern.start, pattern.exit)) {
            return false;
        }
        writer.unindent();
        writer.line("until " + pattern.condition_to_exit);
        pc = pattern.exit;
        return true;
    }

    const auto found = loops_.find(pc);
    if (found == loops_.end() || found->second.exit > stop) {
        return false;
    }
    const auto pattern = found->second;
    naming_pc_ = pattern.start;

    switch (pattern.kind) {
    case LoopPattern::Kind::NumericLua51:
        writer.line(
            "for " + register_name(pattern.a + 3) + " = " + register_name(pattern.a) + ", " +
            register_name(pattern.a + 1) + ", " + register_name(pattern.a + 2) + " do"
        );
        break;
    case LoopPattern::Kind::NumericLuau:
        if (const Instruction* prep = instruction_at(pattern.start)) {
            writer.line(
                "for " + write_register_name(*prep, pattern.a + 2) + " = " +
                register_name(pattern.a + 2) + ", " + register_name(pattern.a) + ", " +
                register_name(pattern.a + 1) + " do"
            );
            break;
        }
        writer.line(
            "for " + register_name(pattern.a + 2) + " = " + register_name(pattern.a + 2) + ", " +
            register_name(pattern.a) + ", " + register_name(pattern.a + 1) + " do"
        );
        break;
    case LoopPattern::Kind::GenericLua51:
    case LoopPattern::Kind::GenericLuau: {
        std::vector<std::string> variables;
        for (auto i = 0; i < pattern.variable_count; ++i) {
            variables.push_back(register_name(pattern.a + 3 + i));
        }
        if (variables.empty()) variables.push_back(register_name(pattern.a + 3));
        writer.line(
            "for " + join(variables, ", ") + " in " + register_name(pattern.a) + ", " +
            register_name(pattern.a + 1) + ", " + register_name(pattern.a + 2) + " do"
        );
        break;
    }
    }

    writer.indent();
    if (!emit_range(writer, pattern.body_start, pattern.tail, depth + 1, pattern.body_start, pattern.exit)) {
        return false;
    }
    writer.unindent();
    writer.line("end");
    pc = pattern.exit;
    return true;
}

bool FunctionEmitter::try_emit_precondition_while(
    CodeWriter& writer,
    std::uint32_t& pc,
    std::uint32_t stop,
    std::size_t depth
) {
    const auto header = pc;
    auto cursor = pc;
    const Instruction* condition_instruction = nullptr;
    Flow condition_flow;

    // Luau commonly evaluates a while condition through several ordinary
    // instructions (GETIMPORT/CALL/etc.) and jumps back to the start of that
    // prelude, not to the final conditional instruction.  Walk only a straight
    // line of side-effecting condition setup; any other control flow belongs to
    // the normal structurer.
    std::size_t scanned = 0;
    constexpr std::size_t max_condition_prelude_instructions = 256;
    while (cursor < stop && ++scanned <= max_condition_prelude_instructions) {
        const Instruction* instruction = instruction_at(cursor);
        if (!instruction || instruction->data_word) return false;
        const Flow flow = flow_for(*instruction);
        if (flow.kind == Flow::Kind::Conditional) {
            if (instruction->pc == header) return false; // handled by try_emit_while
            condition_instruction = instruction;
            condition_flow = flow;
            break;
        }
        if (flow.kind != Flow::Kind::Normal || flow.next <= cursor || flow.next > stop) return false;
        cursor = flow.next;
    }
    if (!condition_instruction) return false;
    if (condition_flow.true_target <= static_cast<std::int64_t>(condition_instruction->pc) ||
        condition_flow.false_target <= static_cast<std::int64_t>(condition_instruction->pc)) {
        return false;
    }

    const auto body_target = static_cast<std::uint32_t>(
        std::min(condition_flow.true_target, condition_flow.false_target)
    );
    const auto exit_target = static_cast<std::uint32_t>(
        std::max(condition_flow.true_target, condition_flow.false_target)
    );
    if (body_target >= exit_target || exit_target > stop) return false;

    const Instruction* tail = previous_instruction(exit_target);
    std::int64_t back_target = -1;
    if (!tail || tail->pc < body_target || !is_unconditional_jump(*tail, &back_target) ||
        back_target != static_cast<std::int64_t>(header)) {
        return false;
    }

    const bool body_on_true = condition_flow.true_target == static_cast<std::int64_t>(body_target);
    const std::string body_condition = body_on_true
        ? condition_flow.condition
        : negate(condition_flow.condition);
    const auto& body_prefix = body_on_true
        ? condition_flow.true_prefix
        : condition_flow.false_prefix;
    const auto& exit_prefix = body_on_true
        ? condition_flow.false_prefix
        : condition_flow.true_prefix;

    writer.line("while true do");
    writer.indent();

    // Mark the prelude with this loop's header so the recursive call cannot
    // rediscover the same pattern, while still allowing nested loops whose
    // headers differ from this one.
    if (!emit_range(writer, header, condition_instruction->pc, depth + 1, header, exit_target)) {
        return false;
    }
    for (const auto& line : condition_flow.pre) writer.line(line);
    writer.line("if " + negate(body_condition) + " then");
    writer.indent();
    for (const auto& line : exit_prefix) writer.line(line);
    writer.line("break");
    writer.unindent();
    writer.line("end");
    for (const auto& line : body_prefix) writer.line(line);

    if (!emit_range(writer, body_target, tail->pc, depth + 1, header, exit_target)) {
        return false;
    }
    writer.unindent();
    writer.line("end");
    pc = exit_target;
    return true;
}

bool FunctionEmitter::try_emit_while(
    CodeWriter& writer,
    const Instruction& instruction,
    const Flow& flow,
    std::uint32_t& pc,
    std::uint32_t stop,
    std::size_t depth
) {
    if (flow.kind != Flow::Kind::Conditional || flow.true_target <= static_cast<std::int64_t>(instruction.pc) ||
        flow.false_target <= static_cast<std::int64_t>(instruction.pc)) {
        return false;
    }

    const auto low = static_cast<std::uint32_t>(std::min(flow.true_target, flow.false_target));
    const auto high = static_cast<std::uint32_t>(std::max(flow.true_target, flow.false_target));
    if (high > stop || low >= high) {
        return false;
    }

    const auto* tail = previous_instruction(high);
    if (!tail || tail->pc < low) {
        return false;
    }
    std::int64_t back_target = -1;
    if (!is_unconditional_jump(*tail, &back_target) || back_target != instruction.pc) {
        return false;
    }

    const auto body_target = low;
    const auto exit_target = high;
    const auto body_is_true = flow.true_target == body_target;
    const auto body_condition = body_is_true ? flow.condition : negate(flow.condition);
    const auto& body_prefix = body_is_true ? flow.true_prefix : flow.false_prefix;
    const auto& exit_prefix = body_is_true ? flow.false_prefix : flow.true_prefix;

    const bool simple = flow.pre.empty() && body_prefix.empty() && exit_prefix.empty();
    if (simple) {
        writer.line("while " + body_condition + " do");
    } else {
        writer.line("while true do");
    }
    writer.indent();

    if (!simple) {
        for (const auto& line : flow.pre) writer.line(line);
        writer.line("if " + negate(body_condition) + " then");
        writer.indent();
        for (const auto& line : exit_prefix) writer.line(line);
        writer.line("break");
        writer.unindent();
        writer.line("end");
        for (const auto& line : body_prefix) writer.line(line);
    }

    if (!emit_range(writer, body_target, tail->pc, depth + 1, instruction.pc, exit_target)) {
        return false;
    }
    writer.unindent();
    writer.line("end");
    pc = exit_target;
    return true;
}

bool FunctionEmitter::try_emit_if(
    CodeWriter& writer,
    const Instruction& instruction,
    const Flow& flow,
    std::uint32_t& pc,
    std::uint32_t stop,
    std::size_t depth,
    std::optional<std::uint32_t> loop_header,
    std::optional<std::uint32_t> loop_exit
) {
    if (flow.kind != Flow::Kind::Conditional || flow.true_target < 0 || flow.false_target < 0) {
        return false;
    }

    // Conditional break from inside a loop.
    if (loop_exit && (flow.true_target == *loop_exit || flow.false_target == *loop_exit)) {
        const bool exit_on_true = flow.true_target == *loop_exit;
        const auto continuation = exit_on_true ? flow.false_target : flow.true_target;
        if (continuation == flow.next || continuation == static_cast<std::int64_t>(next_pc(instruction))) {
            for (const auto& line : flow.pre) writer.line(line);
            writer.line("if " + (exit_on_true ? flow.condition : negate(flow.condition)) + " then");
            writer.indent();
            const auto& prefix = exit_on_true ? flow.true_prefix : flow.false_prefix;
            for (const auto& line : prefix) writer.line(line);
            writer.line("break");
            writer.unindent();
            writer.line("end");
            const auto& continuation_prefix = exit_on_true ? flow.false_prefix : flow.true_prefix;
            for (const auto& line : continuation_prefix) writer.line(line);
            pc = static_cast<std::uint32_t>(continuation);
            return true;
        }
    }

    // Conditional continue in Luau. Lua 5.1 has no continue statement, so it falls back
    // to the state-machine representation when this pattern appears.
    if (module_.vm == VmKind::Luau && loop_header &&
        (flow.true_target == *loop_header || flow.false_target == *loop_header)) {
        const bool continue_on_true = flow.true_target == *loop_header;
        const auto continuation = continue_on_true ? flow.false_target : flow.true_target;
        if (continuation == flow.next || continuation == static_cast<std::int64_t>(next_pc(instruction))) {
            for (const auto& line : flow.pre) writer.line(line);
            writer.line("if " + (continue_on_true ? flow.condition : negate(flow.condition)) + " then");
            writer.indent();
            const auto& prefix = continue_on_true ? flow.true_prefix : flow.false_prefix;
            for (const auto& line : prefix) writer.line(line);
            writer.line("continue");
            writer.unindent();
            writer.line("end");
            const auto& continuation_prefix = continue_on_true ? flow.false_prefix : flow.true_prefix;
            for (const auto& line : continuation_prefix) writer.line(line);
            pc = static_cast<std::uint32_t>(continuation);
            return true;
        }
    }

    if (flow.true_target <= static_cast<std::int64_t>(instruction.pc) ||
        flow.false_target <= static_cast<std::int64_t>(instruction.pc)) {
        return false;
    }

    const auto low = static_cast<std::uint32_t>(std::min(flow.true_target, flow.false_target));
    const auto high = static_cast<std::uint32_t>(std::max(flow.true_target, flow.false_target));
    if (high > stop || low >= high) {
        return false;
    }

    const bool low_is_true = flow.true_target == low;
    const auto low_condition = low_is_true ? flow.condition : negate(flow.condition);
    const auto& low_prefix = low_is_true ? flow.true_prefix : flow.false_prefix;
    const auto& high_prefix = low_is_true ? flow.false_prefix : flow.true_prefix;

    // Canonical if/else: the low-address branch ends with a forward jump over the high branch.
    const auto* low_tail = previous_instruction(high);
    std::int64_t join_target = -1;
    if (low_tail && low_tail->pc >= low && is_unconditional_jump(*low_tail, &join_target) &&
        join_target > static_cast<std::int64_t>(high) && join_target <= static_cast<std::int64_t>(stop)) {
        const Flow low_tail_flow = flow_for(*low_tail);
        std::string combined_condition = low_condition;
        std::uint32_t low_body = low;

        // Luau lowers `a and b and c` in an if/elseif header as a run of
        // guards that all jump to the same else block. Treating those guards
        // as nested if statements loses the else association, so fold the
        // leading run into one source condition before emitting either arm.
        while (low_body < low_tail->pc) {
            const Instruction* guard = instruction_at(low_body);
            if (!guard || guard->data_word) break;
            const Flow guard_flow = flow_for(*guard);
            std::string continuation_condition;
            std::uint32_t next = next_pc(*guard);
            if (guard_flow.kind == Flow::Kind::Conditional && guard_flow.pre.empty() &&
                guard_flow.true_prefix.empty() && guard_flow.false_prefix.empty()) {
                if (guard_flow.true_target == static_cast<std::int64_t>(next) &&
                    guard_flow.false_target == static_cast<std::int64_t>(high)) {
                    continuation_condition = guard_flow.condition;
                } else if (guard_flow.false_target == static_cast<std::int64_t>(next) &&
                           guard_flow.true_target == static_cast<std::int64_t>(high)) {
                    continuation_condition = negate(guard_flow.condition);
                }
            }

            // A short-circuit operand such as `payload.step` is lowered to a
            // table load followed by JUMPIF/JUMPIFNOT. Inline that pure load in
            // the combined condition so the following else still belongs to
            // the complete source-level `and` expression.
            if (continuation_condition.empty() && guard_flow.kind == Flow::Kind::Normal) {
                std::optional<std::string> expression;
                switch (guard->opcode) {
                case 6:
                    expression = register_name(guard->b);
                    break;
                case 7:
                    expression = global_name(constant_key_string(guard->aux));
                    break;
                case 12:
                    expression = import_expr(guard->aux);
                    break;
                case 13:
                    expression = register_name(guard->b) + "[" + register_name(guard->c) + "]";
                    break;
                case 15: case 83: {
                    const auto key_index = guard->opcode == 83
                        ? static_cast<std::size_t>(guard->aux & 0xffffU)
                        : static_cast<std::size_t>(guard->aux);
                    expression = property_or_index(
                        register_name(guard->b),
                        constant_key_string(key_index)
                    );
                    break;
                }
                case 17:
                    expression = register_name(guard->b) + "[" +
                        std::to_string(guard->c + 1) + "]";
                    break;
                default:
                    break;
                }

                const Instruction* test = expression ? instruction_at(next) : nullptr;
                const Flow test_flow = test ? flow_for(*test) : Flow{};
                if (test && (test->opcode == 25 || test->opcode == 26) &&
                    test->a == guard->a && test_flow.pre.empty() &&
                    test_flow.true_prefix.empty() && test_flow.false_prefix.empty()) {
                    const auto after_test = next_pc(*test);
                    const std::string test_condition = test->opcode == 25
                        ? *expression
                        : negate(*expression);
                    if (test_flow.true_target == static_cast<std::int64_t>(after_test) &&
                        test_flow.false_target == static_cast<std::int64_t>(high)) {
                        continuation_condition = test_condition;
                        next = after_test;
                    } else if (test_flow.false_target == static_cast<std::int64_t>(after_test) &&
                               test_flow.true_target == static_cast<std::int64_t>(high)) {
                        continuation_condition = negate(test_condition);
                        next = after_test;
                    }
                }
            }

            if (continuation_condition.empty()) break;
            combined_condition = "(" + combined_condition + " and " +
                continuation_condition + ")";
            low_body = next;
        }

        for (const auto& line : flow.pre) writer.line(line);
        writer.line("if " + combined_condition + " then");
        writer.indent();
        for (const auto& line : low_prefix) writer.line(line);
        if (!emit_range(writer, low_body, low_tail->pc, depth + 1, loop_header, loop_exit)) return false;
        // Luau LOADB and Lua 5.1 LOADBOOL can combine an assignment with a
        // skip.  The low branch's terminating jump therefore may have a real
        // side effect that must be emitted before the branch joins.
        for (const auto& line : low_tail_flow.pre) writer.line(line);
        writer.unindent();
        writer.line("else");
        writer.indent();
        for (const auto& line : high_prefix) writer.line(line);
        if (!emit_range(writer, high, static_cast<std::uint32_t>(join_target), depth + 1, loop_header, loop_exit)) return false;
        writer.unindent();
        writer.line("end");
        pc = static_cast<std::uint32_t>(join_target);
        return true;
    }

    // Canonical if-without-else: one branch starts the body and the other points at the join.
    for (const auto& line : flow.pre) writer.line(line);
    writer.line("if " + low_condition + " then");
    writer.indent();
    for (const auto& line : low_prefix) writer.line(line);
    if (!emit_range(writer, low, high, depth + 1, loop_header, loop_exit)) return false;
    writer.unindent();
    writer.line("end");
    for (const auto& line : high_prefix) writer.line(line);
    pc = high;
    return true;
}

bool FunctionEmitter::try_emit_table_constructor(
    CodeWriter& writer,
    std::uint32_t& pc,
    std::uint32_t stop
) {
    if (module_.vm != VmKind::Luau || stream_mode_ || slice_mode_) return false;

    // Constructor folding is a readability optimization, not a correctness
    // requirement. Its safety proof scans the surrounding prototype for
    // register uses and incoming branches; repeating that proof for millions
    // of generated table writes is quadratic. Emit the ordinary NEWTABLE and
    // SETTABLE instructions for giant autonomous functions instead.
    constexpr std::size_t max_constructor_analysis_instructions = 1'000'000;
    if (executable_.size() > max_constructor_analysis_instructions)
        return false;

    const Instruction* first = instruction_at(pc);
    if (!first || first->data_word || (first->opcode != 53 && first->opcode != 54))
        return false;

    using TableLiteral = ConstructorTable;
    using Expression = ConstructorExpression;
    using LiteralEntry = ConstructorEntry;

    std::unordered_map<std::int32_t, Expression> values;
    std::unordered_set<std::int32_t> written_registers;
    auto root = std::make_shared<TableLiteral>();
    values[first->a] = Expression{{}, root};
    written_registers.insert(first->a);

    const auto read = [&](std::int32_t reg) {
        if (const auto found = values.find(reg); found != values.end())
            return found->second;
        return Expression{register_name(reg), {}};
    };
    const auto constant_expression = [&](std::size_t index) {
        Expression result{constant_expr(index), {}};
        if (index < prototype_.constants.size() &&
            prototype_.constants[index].kind == Constant::Kind::String) {
            result.string_literal = prototype_.constants[index].string;
        }
        return result;
    };

    std::function<std::string(const Expression&, std::size_t)> render_expression;
    std::function<std::string(const TableLiteral&, std::size_t)> render_table;
    render_table = [&](const TableLiteral& table, std::size_t depth) {
        if (depth > 32) return std::string{"{}"};
        std::vector<std::string> entries;
        entries.reserve(table.entries.size());
        std::int64_t next_array_index = 1;
        for (const LiteralEntry& entry : table.entries) {
            const std::string value = render_expression(entry.value, depth + 1);
            if (entry.array_index && *entry.array_index == next_array_index) {
                entries.push_back(value);
                ++next_array_index;
            } else {
                entries.push_back(entry.key + " = " + value);
            }
        }
        return "{" + join(entries, ", ") + "}";
    };
    render_expression = [&](const Expression& expression, std::size_t depth) {
        return expression.table ? render_table(*expression.table, depth) : expression.text;
    };

    const auto append_entry = [&](TableLiteral* table,
                                  std::string key,
                                  std::optional<std::int64_t> array_index,
                                  Expression value) {
        if (!table || !table->keys.insert(key).second)
            return false;
        table->entries.push_back(LiteralEntry{
            std::move(key),
            array_index,
            std::move(value),
        });
        return true;
    };

    const auto initialize_template = [&](const Instruction& instruction,
                                         TableLiteral* table) {
        if (instruction.opcode != 54 || instruction.d < 0 ||
            static_cast<std::size_t>(instruction.d) >= prototype_.constants.size()) {
            return true;
        }
        const Constant& constant = prototype_.constants[static_cast<std::size_t>(instruction.d)];
        if (constant.kind != Constant::Kind::TableWithConstants)
            return true;
        for (const auto& entry : constant.table_entries) {
            if (entry.value_constant < 0) continue;
            const std::string key_expression = constant_expr(entry.key_constant);
            if (!append_entry(
                    table,
                    "[" + key_expression + "]",
                    std::nullopt,
                    Expression{
                        constant_expr(static_cast<std::size_t>(entry.value_constant)),
                        {},
                    })) {
                return false;
            }
        }
        return true;
    };
    if (!initialize_template(*first, root.get())) return false;

    const auto store_value = [&](std::int32_t destination, Expression value) {
        values[destination] = std::move(value);
        written_registers.insert(destination);
    };

    bool stored_field = !root->entries.empty();
    std::uint32_t cursor = next_pc(*first);
    for (std::size_t scanned = 1; cursor < stop && scanned < 256; ++scanned) {
        const bool root_local_starts = std::any_of(
            prototype_.locals.begin(),
            prototype_.locals.end(),
            [&](const DebugLocal& local) {
                return local.reg == first->a && local.start_pc == cursor;
            }
        );
        if (root_local_starts)
            break;

        const Instruction* instruction = instruction_at(cursor);
        if (!instruction || instruction->data_word) break;
        naming_pc_ = instruction->pc;

        const Flow flow = flow_for(*instruction);
        if (flow.kind != Flow::Kind::Normal || flow.next != next_pc(*instruction))
            break;

        bool accepted = true;
        switch (instruction->opcode) {
        case 2:
            store_value(instruction->a, Expression{"nil", {}});
            break;
        case 3:
            if (instruction->c != 0) accepted = false;
            else store_value(instruction->a, Expression{instruction->b != 0 ? "true" : "false", {}});
            break;
        case 4:
            store_value(instruction->a, Expression{std::to_string(instruction->d), {}});
            break;
        case 5:
            store_value(instruction->a, constant_expression(static_cast<std::size_t>(instruction->d)));
            break;
        case 6:
            store_value(instruction->a, read(instruction->b));
            break;
        case 7:
            store_value(instruction->a, Expression{global_name(constant_key_string(instruction->aux)), {}});
            break;
        case 9:
            store_value(instruction->a, Expression{upvalue_name(instruction->b), {}});
            break;
        case 12:
            store_value(instruction->a, Expression{import_expr(instruction->aux), {}});
            break;
        case 13: {
            const Expression object = read(instruction->b);
            const Expression key = read(instruction->c);
            if (object.table) accepted = false;
            else store_value(instruction->a, Expression{
                render_expression(object, 0) + "[" + render_expression(key, 0) + "]",
                {},
            });
            break;
        }
        case 15: case 83: {
            const Expression object = read(instruction->b);
            if (object.table) {
                accepted = false;
                break;
            }
            const auto key_index = instruction->opcode == 83
                ? static_cast<std::size_t>(instruction->aux & 0xffffU)
                : static_cast<std::size_t>(instruction->aux);
            store_value(instruction->a, Expression{
                property_or_index(render_expression(object, 0), constant_key_string(key_index)),
                {},
            });
            break;
        }
        case 17: {
            const Expression object = read(instruction->b);
            if (object.table) accepted = false;
            else store_value(instruction->a, Expression{
                render_expression(object, 0) + "[" + std::to_string(instruction->c + 1) + "]",
                {},
            });
            break;
        }
        case 14: {
            const Expression object = read(instruction->b);
            const Expression key = read(instruction->c);
            const std::string rendered_key = key.string_literal &&
                    is_lua_identifier(*key.string_literal)
                ? *key.string_literal
                : "[" + render_expression(key, 0) + "]";
            if (!object.table || !append_entry(
                    object.table.get(),
                    rendered_key,
                    std::nullopt,
                    read(instruction->a))) {
                accepted = false;
            } else {
                stored_field = true;
            }
            break;
        }
        case 16: case 84: {
            const Expression object = read(instruction->b);
            const auto key_index = instruction->opcode == 84
                ? static_cast<std::size_t>(instruction->aux & 0xffffU)
                : static_cast<std::size_t>(instruction->aux);
            const std::string key = constant_key_string(key_index);
            const std::string rendered_key = is_lua_identifier(key)
                ? key
                : "[" + escape_lua_string(key) + "]";
            if (!object.table || !append_entry(
                    object.table.get(),
                    rendered_key,
                    std::nullopt,
                    read(instruction->a))) {
                accepted = false;
            } else {
                stored_field = true;
            }
            break;
        }
        case 18: {
            const Expression object = read(instruction->b);
            const std::int64_t index = instruction->c + 1;
            if (!object.table || !append_entry(
                    object.table.get(),
                    "[" + std::to_string(index) + "]",
                    index,
                    read(instruction->a))) {
                accepted = false;
            } else {
                stored_field = true;
            }
            break;
        }
        case 19: case 64: {
            if (!instruction->captures.empty()) {
                accepted = false;
                break;
            }
            std::size_t child_id = no_index;
            if (instruction->opcode == 19 && instruction->d >= 0 &&
                static_cast<std::size_t>(instruction->d) < prototype_.children.size()) {
                child_id = prototype_.children[static_cast<std::size_t>(instruction->d)];
            } else if (instruction->opcode == 64 && instruction->d >= 0 &&
                static_cast<std::size_t>(instruction->d) < prototype_.constants.size()) {
                const Constant& constant = prototype_.constants[static_cast<std::size_t>(instruction->d)];
                if (constant.kind == Constant::Kind::Closure)
                    child_id = constant.function_index;
            }
            if (child_id == no_index || child_id >= module_.functions.size()) {
                accepted = false;
                break;
            }
            CodeWriter function_writer;
            owner_.emit_child_function(function_writer, child_id, {});
            std::string function_source = function_writer.take();
            while (!function_source.empty() &&
                   (function_source.back() == '\n' || function_source.back() == '\r')) {
                function_source.pop_back();
            }
            store_value(instruction->a, Expression{std::move(function_source), {}});
            break;
        }
        case 21: case 87: {
            if (instruction->b == 0 || instruction->c != 2) {
                accepted = false;
                break;
            }
            std::vector<std::string> arguments;
            for (std::int32_t reg = instruction->a + 1;
                 reg < instruction->a + instruction->b;
                 ++reg) {
                arguments.push_back(render_expression(read(reg), 0));
            }
            const RuntimeCallHint* hint = runtime_call_hint(*instruction);
            const std::string callee = hint && !hint->resolved_callee_conflicted &&
                    !hint->resolved_callee.empty()
                ? hint->resolved_callee
                : render_expression(read(instruction->a), 0);
            store_value(instruction->a, Expression{
                callee + "(" + join(arguments, ", ") + ")",
                {},
            });
            break;
        }
        case 33: case 34: case 35: case 36: case 37: case 38:
        case 45: case 46: case 81: {
            static constexpr std::array<std::string_view, 9> operations{
                "+", "-", "*", "/", "%", "^", "and", "or", "//",
            };
            const std::size_t operation = instruction->opcode <= 38
                ? static_cast<std::size_t>(instruction->opcode - 33)
                : instruction->opcode == 45 ? 6u : instruction->opcode == 46 ? 7u : 8u;
            store_value(instruction->a, Expression{
                "(" + render_expression(read(instruction->b), 0) + " " +
                    std::string(operations[operation]) + " " +
                    render_expression(read(instruction->c), 0) + ")",
                {},
            });
            break;
        }
        case 39: case 40: case 41: case 42: case 43: case 44:
        case 47: case 48: case 82: {
            static constexpr std::array<std::string_view, 9> operations{
                "+", "-", "*", "/", "%", "^", "and", "or", "//",
            };
            const std::size_t operation = instruction->opcode <= 44
                ? static_cast<std::size_t>(instruction->opcode - 39)
                : instruction->opcode == 47 ? 6u : instruction->opcode == 48 ? 7u : 8u;
            store_value(instruction->a, Expression{
                "(" + render_expression(read(instruction->b), 0) + " " +
                    std::string(operations[operation]) + " " +
                    constant_expr(static_cast<std::size_t>(instruction->c)) + ")",
                {},
            });
            break;
        }
        case 49: {
            std::vector<std::string> parts;
            for (std::int32_t reg = instruction->b; reg <= instruction->c; ++reg)
                parts.push_back(render_expression(read(reg), 0));
            store_value(instruction->a, Expression{join(parts, " .. "), {}});
            break;
        }
        case 50:
            store_value(instruction->a, Expression{
                "not (" + render_expression(read(instruction->b), 0) + ")",
                {},
            });
            break;
        case 51:
            store_value(instruction->a, Expression{
                "-(" + render_expression(read(instruction->b), 0) + ")",
                {},
            });
            break;
        case 52:
            store_value(instruction->a, Expression{
                "#(" + render_expression(read(instruction->b), 0) + ")",
                {},
            });
            break;
        case 53: case 54: {
            auto table = std::make_shared<TableLiteral>();
            if (!initialize_template(*instruction, table.get())) {
                accepted = false;
                break;
            }
            store_value(instruction->a, Expression{{}, std::move(table)});
            break;
        }
        case 55: {
            const Expression object = read(instruction->a);
            if (!object.table || instruction->c == 0) {
                accepted = false;
                break;
            }
            const std::int32_t count = instruction->c - 1;
            for (std::int32_t index = 0; index < count; ++index) {
                const std::int64_t output_index =
                    static_cast<std::int64_t>(instruction->aux) + index;
                if (!append_entry(
                        object.table.get(),
                        "[" + std::to_string(output_index) + "]",
                        output_index,
                        read(instruction->b + index))) {
                    accepted = false;
                    break;
                }
            }
            if (accepted) stored_field = true;
            break;
        }
        case 66:
            store_value(instruction->a, constant_expression(instruction->aux));
            break;
        default:
            accepted = false;
            break;
        }

        if (!accepted) break;
        cursor = next_pc(*instruction);
    }

    if (!stored_field || cursor == next_pc(*first)) return false;

    for (const std::int32_t reg : written_registers) {
        if (reg == first->a) continue;
        for (const Instruction* candidate : executable_) {
            if (!candidate || candidate->pc < cursor) continue;
            if (instruction_reads_register(*candidate, reg))
                return false;
            if (instruction_writes_register(*candidate, reg))
                break;
        }
    }

    for (const DebugLocal& local : prototype_.locals) {
        if (local.reg == first->a || !written_registers.contains(local.reg))
            continue;
        if (local.start_pc < cursor && local.end_pc > first->pc)
            return false;
    }

    for (const Instruction* candidate : executable_) {
        if (!candidate || (candidate->pc >= first->pc && candidate->pc < cursor))
            continue;
        const Flow flow = flow_for(*candidate);
        const auto enters = [&](std::int64_t target) {
            return target > static_cast<std::int64_t>(first->pc) &&
                target < static_cast<std::int64_t>(cursor);
        };
        if ((flow.kind == Flow::Kind::Jump && enters(flow.target)) ||
            (flow.kind == Flow::Kind::Conditional &&
             (enters(flow.true_target) || enters(flow.false_target)))) {
            return false;
        }
    }

    naming_pc_ = first->pc;
    std::string target = register_name(first->a);
    for (std::size_t index = 0;
         index < prototype_.locals.size() && index < debug_local_names_.size();
         ++index) {
        const DebugLocal& local = prototype_.locals[index];
        if (local.reg == first->a && local.start_pc == cursor &&
            !debug_local_names_[index].empty()) {
            target = debug_local_names_[index];
            folded_local_initializers_.insert(index);
            break;
        }
    }

    writer.line(target + " = " + render_table(*root, 0));
    pc = cursor;
    return true;
}

bool FunctionEmitter::try_emit_direct_call(
    CodeWriter& writer,
    std::uint32_t& pc,
    std::uint32_t stop
) {
    if (module_.vm != VmKind::Luau || stream_mode_ || slice_mode_) return false;

    // This optional expression-folding pass looks ahead as many as 32
    // instructions from every candidate PC. On multi-million-instruction
    // autonomous graphs, ordinary emission is exact and avoids hundreds of
    // millions of redundant lookahead operations.
    constexpr std::size_t max_direct_call_analysis_instructions = 1'000'000;
    if (executable_.size() > max_direct_call_analysis_instructions)
        return false;

    struct PendingExpression {
        std::string text;
        std::unordered_set<std::int32_t> register_dependencies;
        bool replay_safe = true;
    };
    std::unordered_map<std::int32_t, PendingExpression> values;
    std::optional<std::pair<std::int32_t, std::string>> dynamic_tail;

    const auto boundary_at = [&](std::uint32_t candidate) {
        return std::any_of(prototype_.locals.begin(), prototype_.locals.end(),
            [&](const DebugLocal& local) {
                return local.start_pc == candidate || local.end_pc == candidate;
            });
    };
    const auto read_value = [&](std::int32_t reg) {
        if (const auto found = values.find(reg); found != values.end())
            return found->second;
        PendingExpression expression;
        expression.text = register_name(reg);
        expression.register_dependencies.insert(reg);
        return expression;
    };
    const auto decode_load = [&](const Instruction& instruction)
        -> std::optional<PendingExpression> {
        naming_pc_ = instruction.pc;
        PendingExpression expression;
        switch (instruction.opcode) {
        case 2:
            expression.text = "nil";
            break;
        case 3:
            if (instruction.c != 0) return std::nullopt;
            expression.text = instruction.b != 0 ? "true" : "false";
            break;
        case 4:
            expression.text = std::to_string(instruction.d);
            break;
        case 5:
            expression.text = constant_expr(static_cast<std::size_t>(instruction.d));
            break;
        case 6:
            if (const auto found = values.find(instruction.b);
                found != values.end() && !found->second.replay_safe) {
                return std::nullopt;
            }
            expression = read_value(instruction.b);
            break;
        case 7:
            expression.text = global_name(constant_key_string(instruction.aux));
            break;
        case 9:
            expression.text = upvalue_name(instruction.b);
            break;
        case 12:
            expression.text = import_expr(instruction.aux);
            break;
        case 13: {
            const PendingExpression object = read_value(instruction.b);
            const PendingExpression key = read_value(instruction.c);
            expression.text = object.text + "[" + key.text + "]";
            expression.register_dependencies = object.register_dependencies;
            expression.register_dependencies.insert(
                key.register_dependencies.begin(),
                key.register_dependencies.end()
            );
            expression.replay_safe = false;
            break;
        }
        case 15: case 83: {
            const PendingExpression object = read_value(instruction.b);
            const auto key_index = instruction.opcode == 83
                ? static_cast<std::size_t>(instruction.aux & 0xffffU)
                : static_cast<std::size_t>(instruction.aux);
            expression.text = property_or_index(object.text, constant_key_string(key_index));
            expression.register_dependencies = object.register_dependencies;
            expression.replay_safe = false;
            break;
        }
        case 17: {
            const PendingExpression object = read_value(instruction.b);
            expression.text = object.text + "[" + std::to_string(instruction.c + 1) + "]";
            expression.register_dependencies = object.register_dependencies;
            expression.replay_safe = false;
            break;
        }
        case 66:
            expression.text = constant_expr(instruction.aux);
            break;
        default:
            return std::nullopt;
        }
        return expression;
    };

    const Instruction* first = instruction_at(pc);
    if (!first || first->data_word) return false;
    if (first->opcode != 6 && first->opcode != 7 && first->opcode != 9 &&
        first->opcode != 12 && first->opcode != 13 && first->opcode != 15 &&
        first->opcode != 17 && first->opcode != 83) {
        return false;
    }
    const auto first_expression = decode_load(*first);
    if (!first_expression || first->a < 0 ||
        static_cast<std::size_t>(first->a) >= registers_.size() ||
        register_cells_[static_cast<std::size_t>(first->a)] ||
        register_base_name(first->a) != registers_[static_cast<std::size_t>(first->a)] ||
        direct_local_initializer(*first, first->a)) {
        return false;
    }
    values.emplace(first->a, *first_expression);
    const std::int32_t base = first->a;

    std::uint32_t cursor = next_pc(*first);
    for (std::size_t scanned = 1; cursor < stop && scanned < 32; ++scanned) {
        if (boundary_at(cursor)) return false;
        const Instruction* instruction = instruction_at(cursor);
        if (!instruction || instruction->data_word) return false;

        if (instruction->opcode == 21 || instruction->opcode == 87) {
            if (instruction->a > base && instruction->b != 0 &&
                instruction->c == 0 && !dynamic_tail) {
                const auto callee_value = values.find(instruction->a);
                if (callee_value == values.end()) return false;

                const std::int32_t argument_count = instruction->b - 1;
                std::vector<std::string> nested_arguments;
                nested_arguments.reserve(static_cast<std::size_t>(std::max(0, argument_count)));
                for (std::int32_t index = 0; index < argument_count; ++index)
                    nested_arguments.push_back(read_value(instruction->a + 1 + index).text);

                const RuntimeCallHint* hint = runtime_call_hint(*instruction);
                const std::string nested_callee = hint && !hint->resolved_callee_conflicted &&
                        !hint->resolved_callee.empty()
                    ? hint->resolved_callee
                    : callee_value->second.text;
                dynamic_tail = std::pair{
                    instruction->a,
                    nested_callee + "(" + join(nested_arguments, ", ") + ")"
                };
                cursor = next_pc(*instruction);
                continue;
            }

            if (instruction->a != base) return false;

            if (instruction->b == 0) {
                if (!dynamic_tail || instruction->c == 0) return false;

                std::vector<std::string> outer_arguments;
                for (std::int32_t reg = base + 1; reg < dynamic_tail->first; ++reg)
                    outer_arguments.push_back(read_value(reg).text);
                outer_arguments.push_back(dynamic_tail->second);

                const RuntimeCallHint* hint = runtime_call_hint(*instruction);
                const std::string outer_callee = hint && !hint->resolved_callee_conflicted &&
                        !hint->resolved_callee.empty()
                    ? hint->resolved_callee
                    : values.at(base).text;
                const std::string outer_expression =
                    outer_callee + "(" + join(outer_arguments, ", ") + ")";

                emit_pc_comment(writer, *instruction);
                const std::int32_t result_count = instruction->c - 1;
                if (result_count == 0) {
                    writer.line(outer_expression);
                } else {
                    std::vector<std::string> results;
                    for (std::int32_t index = 0;
                         index < result_count && base + index < prototype_.max_stack_size;
                         ++index) {
                        results.push_back(write_register_name(*instruction, base + index));
                    }
                    if (results.empty()) writer.line(outer_expression);
                    else writer.line(join(results, ", ") + " = " + outer_expression);
                }
                pc = next_pc(*instruction);
                return true;
            }

            const std::int32_t argument_count = instruction->b - 1;
            std::vector<std::string> arguments;
            arguments.reserve(static_cast<std::size_t>(std::max(0, argument_count)));
            for (std::int32_t index = 0; index < argument_count; ++index)
                arguments.push_back(read_value(base + 1 + index).text);

            const RuntimeCallHint* hint = runtime_call_hint(*instruction);
            const std::string callee = hint && !hint->resolved_callee_conflicted &&
                    !hint->resolved_callee.empty()
                ? hint->resolved_callee
                : values.at(base).text;
            const std::string call = callee + "(" + join(arguments, ", ") + ")";

            if (instruction->c == 0) {
                const Instruction* fastcall = instruction_at(next_pc(*instruction));
                if (!fastcall || (fastcall->opcode != 60 && fastcall->opcode != 68 &&
                    fastcall->opcode != 73 && fastcall->opcode != 74 &&
                    fastcall->opcode != 75)) {
                    return false;
                }

                const Instruction* fallback_load = instruction_at(next_pc(*fastcall));
                if (!fallback_load || fallback_load->data_word || fallback_load->a < 0 ||
                    fallback_load->a >= base) {
                    return false;
                }
                const auto fallback_expression = decode_load(*fallback_load);
                if (!fallback_expression) return false;

                const Instruction* outer_call = instruction_at(next_pc(*fallback_load));
                if (!outer_call || (outer_call->opcode != 21 && outer_call->opcode != 87) ||
                    outer_call->a != fallback_load->a || outer_call->b != 0 ||
                    outer_call->c == 0) {
                    return false;
                }

                const std::int32_t outer_base = outer_call->a;
                std::vector<std::string> outer_arguments;
                for (std::int32_t reg = outer_base + 1; reg < base; ++reg)
                    outer_arguments.push_back(read_value(reg).text);
                outer_arguments.push_back(call);

                const RuntimeCallHint* outer_hint = runtime_call_hint(*outer_call);
                const std::string outer_callee = outer_hint &&
                        !outer_hint->resolved_callee_conflicted &&
                        !outer_hint->resolved_callee.empty()
                    ? outer_hint->resolved_callee
                    : fallback_expression->text;
                const std::string outer_expression =
                    outer_callee + "(" + join(outer_arguments, ", ") + ")";

                emit_pc_comment(writer, *instruction);
                const std::int32_t outer_result_count = outer_call->c - 1;
                if (outer_result_count == 0) {
                    writer.line(outer_expression);
                } else {
                    std::vector<std::string> results;
                    for (std::int32_t index = 0;
                         index < outer_result_count && outer_base + index < prototype_.max_stack_size;
                         ++index) {
                        results.push_back(write_register_name(*outer_call, outer_base + index));
                    }
                    if (results.empty()) writer.line(outer_expression);
                    else writer.line(join(results, ", ") + " = " + outer_expression);
                }
                pc = next_pc(*outer_call);
                return true;
            }

            emit_pc_comment(writer, *instruction);
            const std::int32_t result_count = instruction->c - 1;
            if (result_count == 0) {
                writer.line(call);
            } else {
                std::vector<std::string> results;
                for (std::int32_t index = 0;
                     index < result_count && base + index < prototype_.max_stack_size;
                     ++index) {
                    results.push_back(write_register_name(*instruction, base + index));
                }
                if (results.empty()) writer.line(call);
                else writer.line(join(results, ", ") + " = " + call);
            }
            pc = next_pc(*instruction);
            return true;
        }

        const Flow flow = flow_for(*instruction);
        if (flow.kind != Flow::Kind::Normal || flow.next != next_pc(*instruction) ||
            instruction->a < 0 || static_cast<std::size_t>(instruction->a) >= registers_.size() ||
            instruction->a < base ||
            register_cells_[static_cast<std::size_t>(instruction->a)] ||
            register_base_name(instruction->a) != registers_[static_cast<std::size_t>(instruction->a)] ||
            direct_local_initializer(*instruction, instruction->a)) {
            return false;
        }
        const auto expression = decode_load(*instruction);
        if (!expression) return false;

        for (const auto& [_, pending] : values) {
            if (pending.register_dependencies.contains(instruction->a))
                return false;
        }
        values[instruction->a] = *expression;
        cursor = next_pc(*instruction);
    }
    return false;
}

bool FunctionEmitter::emit_range(
    CodeWriter& writer,
    std::uint32_t start,
    std::uint32_t stop,
    std::size_t depth,
    std::optional<std::uint32_t> loop_header,
    std::optional<std::uint32_t> loop_exit
) {
    if (depth > 512) {
        return false;
    }

    auto pc = start;
    std::size_t steps = 0;
    constexpr std::size_t progress_interval = 1'000'000;
    const bool report_progress = depth == 0 && prototype_.instructions.size() >= progress_interval;
    if (report_progress)
        context_.progress("emitting structured Luau", 0, prototype_.instructions.size());
    while (pc < stop) {
        context_.check_cancelled();
        if (++steps > prototype_.instructions.size() * 4 + 16) {
            return false;
        }
        if (report_progress && steps % progress_interval == 0)
            context_.progress("emitting structured Luau", steps, prototype_.instructions.size());

        emit_local_boundaries(writer, pc, true);

        if (try_emit_loop(writer, pc, stop, depth)) {
            continue;
        }
        if (has_conditional_flow_ && (!loop_header || *loop_header != pc) &&
            try_emit_precondition_while(writer, pc, stop, depth)) {
            continue;
        }

        const auto* instruction = instruction_at(pc);
        if (!instruction || instruction->data_word) {
            return false;
        }

        if (try_emit_table_constructor(writer, pc, stop)) {
            continue;
        }

        // Fold SELF/NAMECALL immediately followed by CALL into a method call.
        const bool method_prep = (module_.vm == VmKind::Lua51 && instruction->opcode == 11) ||
            (module_.vm == VmKind::Luau && (instruction->opcode == 20 || instruction->opcode == 85));
        if (method_prep) {
            const auto* call = next_instruction(*instruction);
            if (call && ((module_.vm == VmKind::Lua51 && call->opcode == 28) ||
                         (module_.vm == VmKind::Luau &&
                             (call->opcode == 21 || call->opcode == 87))) &&
                call->a == instruction->a && next_pc(*call) <= stop) {
                MethodPrep prep;
                prep.base = instruction->a;
                if (module_.vm == VmKind::Lua51) {
                    prep.object = register_name(instruction->b);
                    if (instruction->c > 255) {
                        prep.method = constant_key_string(static_cast<std::size_t>(instruction->c - 256));
                    }
                } else {
                    prep.object = register_name(instruction->b);
                    const auto key_index = instruction->opcode == 85
                        ? static_cast<std::size_t>(instruction->aux & 0xffffU)
                        : static_cast<std::size_t>(instruction->aux);
                    prep.method = constant_key_string(key_index);
                }
                if (!prep.method.empty()) {
                    emit_pc_comment(writer, *instruction);
                    emit_call(writer, *call, &prep, false);
                    pc = next_pc(*call);
                    continue;
                }
            }
        }

        if (try_emit_direct_call(writer, pc, stop)) {
            continue;
        }

        const auto flow = flow_for(*instruction);
        switch (flow.kind) {
        case Flow::Kind::Normal:
            emit_instruction(writer, *instruction);
            pc = flow.next;
            break;
        case Flow::Kind::Return:
            if (module_.vm == VmKind::Lua51 && instruction->opcode == 29) {
                emit_call(writer, *instruction, nullptr, true);
            } else {
                emit_instruction(writer, *instruction);
            }
            return true;
        case Flow::Kind::Jump:
            emit_pc_comment(writer, *instruction);
            for (const auto& line : flow.pre) writer.line(line);
            if (loop_exit && flow.target == *loop_exit) {
                writer.line("break");
                return true;
            }
            if (module_.vm == VmKind::Luau && loop_header && flow.target == *loop_header) {
                writer.line("continue");
                return true;
            }
            if (flow.target == stop) {
                return true;
            }
            if (flow.target > static_cast<std::int64_t>(pc) && flow.target <= static_cast<std::int64_t>(stop)) {
                pc = static_cast<std::uint32_t>(flow.target);
                break;
            }
            return false;
        case Flow::Kind::Conditional:
            emit_pc_comment(writer, *instruction);
            if (try_emit_while(writer, *instruction, flow, pc, stop, depth)) {
                break;
            }
            if (try_emit_if(writer, *instruction, flow, pc, stop, depth, loop_header, loop_exit)) {
                break;
            }
            return false;
        case Flow::Kind::Stop:
            emit_pc_comment(writer, *instruction);
            return true;
        }
    }
    if (report_progress)
        context_.progress("emitting structured Luau", prototype_.instructions.size(), prototype_.instructions.size());
    return pc == stop;
}

bool FunctionEmitter::emit_structured(CodeWriter& writer) {
    emitted_local_boundary_pcs_.clear();
    if (prototype_.raw_code.empty()) {
        return true;
    }
    const auto* first = executable_.empty() ? nullptr : executable_.front();
    if (!first) {
        return true;
    }
    return emit_range(
        writer,
        first->pc,
        static_cast<std::uint32_t>(prototype_.raw_code.size()),
        0,
        std::nullopt,
        std::nullopt
    );
}

void FunctionEmitter::emit_flow_assignment(CodeWriter& writer, std::int64_t target) const {
    if (valid_pc(target)) {
        writer.line("__pc = " + std::to_string(target));
    } else if (target == static_cast<std::int64_t>(prototype_.raw_code.size())) {
        writer.line("return");
    } else {
        writer.line("error(" + escape_lua_string("invalid bytecode target " + std::to_string(target)) + ")");
    }
}

void FunctionEmitter::emit_state_machine(CodeWriter& writer) {
    emitted_local_boundary_pcs_.clear();
    context_.warn(
        "emit.state_machine_fallback",
        "Control flow could not be fully restructured; emitted a valid register/state-machine representation",
        0,
        prototype_.id
    );

    const auto* first = executable_.empty() ? nullptr : executable_.front();
    if (!first) {
        writer.line("return");
        return;
    }

    writer.line("local __pc = " + std::to_string(first->pc));
    writer.line("while true do");
    writer.indent();

    const auto emit_branch_body = [&](const Instruction& instruction) {
        emit_local_boundaries(writer, instruction.pc, false);
        const auto flow = flow_for(instruction);
        switch (flow.kind) {
        case Flow::Kind::Normal:
            emit_instruction(writer, instruction);
            emit_flow_assignment(writer, flow.next);
            break;
        case Flow::Kind::Jump:
            emit_pc_comment(writer, instruction);
            // Jump-classified instructions expose all non-control side effects in flow.pre.
            for (const auto& line : flow.pre) writer.line(line);
            emit_flow_assignment(writer, flow.target);
            break;
        case Flow::Kind::Conditional:
            emit_pc_comment(writer, instruction);
            for (const auto& line : flow.pre) writer.line(line);
            writer.line("if " + flow.condition + " then");
            writer.indent();
            for (const auto& line : flow.true_prefix) writer.line(line);
            emit_flow_assignment(writer, flow.true_target);
            writer.unindent();
            writer.line("else");
            writer.indent();
            for (const auto& line : flow.false_prefix) writer.line(line);
            emit_flow_assignment(writer, flow.false_target);
            writer.unindent();
            writer.line("end");
            break;
        case Flow::Kind::Return:
            emit_instruction(writer, instruction);
            break;
        case Flow::Kind::Stop:
            emit_pc_comment(writer, instruction);
            writer.line("return");
            break;
        }
    };
    const auto emit_invalid_state = [&] {
        writer.line("error(\"invalid decompiler state: \" .. tostring(__pc))");
    };
    const auto emit_dispatch_range = [&](std::size_t begin, std::size_t end) {
        bool first_branch = true;
        for (std::size_t index = begin; index < end; ++index) {
            context_.check_cancelled();
            const Instruction& instruction = *executable_[index];
            writer.line(
                std::string(first_branch ? "if" : "elseif") +
                " __pc == " + std::to_string(instruction.pc) + " then"
            );
            first_branch = false;
            writer.indent();
            emit_branch_body(instruction);
            writer.unindent();
        }
        writer.line("else");
        writer.indent();
        emit_invalid_state();
        writer.unindent();
        writer.line("end");
    };

    // Luau parses an elseif chain recursively.  Flattened/obfuscated
    // prototypes can contain several thousand executable instructions, which
    // previously made an otherwise complete decompile fail with "Exceeded
    // allowed recursion depth".  Bucket the dispatcher so neither the outer
    // nor an inner chain approaches the parser's recursion ceiling.
    constexpr std::size_t kMaxBranchesPerDispatch = 128;
    if (executable_.size() <= kMaxBranchesPerDispatch) {
        emit_dispatch_range(0, executable_.size());
    } else {
        bool first_bucket = true;
        for (std::size_t begin = 0; begin < executable_.size(); begin += kMaxBranchesPerDispatch) {
            context_.check_cancelled();
            const std::size_t end = std::min(begin + kMaxBranchesPerDispatch, executable_.size());
            const std::uint32_t last_pc = executable_[end - 1]->pc;
            writer.line(
                std::string(first_bucket ? "if" : "elseif") +
                " __pc <= " + std::to_string(last_pc) + " then"
            );
            first_bucket = false;
            writer.indent();
            emit_dispatch_range(begin, end);
            writer.unindent();
        }
        writer.line("else");
        writer.indent();
        emit_invalid_state();
        writer.unindent();
        writer.line("end");
    }

    writer.unindent();
    writer.line("end");
}

void FunctionEmitter::emit_execution_slice_body(
    CodeWriter& writer,
    std::span<const ExecutionSliceInstruction> records
) {
    emit_declarations(writer, true);

    for (const auto& record : records) {
        context_.check_cancelled();
        const Instruction* found = instruction_at(record.program_counter);
        if (!found || found->data_word) {
            if (context_.options.include_instruction_comments) {
                writer.line(
                    "-- sequence " + std::to_string(record.sequence) +
                    ", T" + std::to_string(record.thread_id) +
                    "/F" + std::to_string(record.frame_serial) +
                    ": unavailable instruction at pc " + std::to_string(record.program_counter)
                );
            }
            context_.warn(
                "emit.slice_pc",
                "Execution slice references a program counter that is not an instruction boundary",
                0,
                prototype_.id,
                record.program_counter
            );
            continue;
        }

        const Instruction& instruction = *found;
        if (context_.options.include_instruction_comments) {
            writer.line(
                "-- sequence " + std::to_string(record.sequence) +
                ", T" + std::to_string(record.thread_id) +
                "/F" + std::to_string(record.frame_serial) +
                ", pc " + std::to_string(instruction.pc) + ": " + instruction.name
            );
        }
        const Flow flow = flow_for(instruction);
        switch (flow.kind) {
        case Flow::Kind::Normal:
            emit_instruction(writer, instruction);
            break;
        case Flow::Kind::Return:
            // A slice is an inventory, not a callable control-flow body.
            // Return opcodes are rendered as ignored-return markers so later
            // observed PCs remain part of the same decompilation.
            emit_instruction(writer, instruction);
            break;
        case Flow::Kind::Jump:
            for (const auto& line : flow.pre) writer.line(line);
            if (context_.options.include_instruction_comments)
                writer.line("-- observed jump target: pc " + std::to_string(flow.target));
            break;
        case Flow::Kind::Conditional:
            for (const auto& line : flow.pre) writer.line(line);
            if (context_.options.include_instruction_comments) {
                writer.line(
                    "-- observed branch condition: " + flow.condition +
                    "; true pc " + std::to_string(flow.true_target) +
                    ", false pc " + std::to_string(flow.false_target)
                );
            }
            break;
        case Flow::Kind::Stop:
            if (context_.options.include_instruction_comments)
                writer.line("-- observed execution stop");
            break;
        }
    }
}

void FunctionEmitter::set_execution_stream_frame(std::uint32_t frame_serial) {
    if (stream_frame_serial_ == frame_serial) return;
    stream_frame_serial_ = frame_serial;
    frame_expression_ = "__frames[" + std::to_string(frame_serial) + "]";
}

void FunctionEmitter::emit_execution_stream_declaration(CodeWriter& writer) const {
    writer.line(frame_expression_ + " = {}");
    for (std::size_t i = 0; i < register_cells_.size(); ++i) {
        if (register_cells_[i]) {
            writer.line(register_storage_name(static_cast<std::int32_t>(i)) + " = { value = nil }");
        }
    }
}

bool FunctionEmitter::emit_execution_stream_instruction(
    CodeWriter& writer,
    std::uint32_t program_counter,
    std::optional<std::uint32_t> preceding_conditional_program_counter
) {
    // Finish the branch-specific register effects from this frame's preceding
    // conditional now that its actually executed successor is known.
    if (preceding_conditional_program_counter) {
        const Instruction* preceding = instruction_at(*preceding_conditional_program_counter);
        if (preceding && !preceding->data_word) {
            const Flow pending = flow_for(*preceding);
            const std::vector<std::string>* prefix = nullptr;
            if (program_counter == pending.true_target) {
                prefix = &pending.true_prefix;
            } else if (program_counter == pending.false_target) {
                prefix = &pending.false_prefix;
            }
            if (prefix) {
                for (const auto& line : *prefix) writer.line(line);
            }
        }
    }

    const Instruction* found = instruction_at(program_counter);
    if (!found || found->data_word) {
        context_.warn(
            "emit.stream_pc",
            "Execution stream references a program counter that is not an instruction boundary",
            0,
            prototype_.id,
            program_counter
        );
        return false;
    }

    const Instruction& instruction = *found;
    const Flow flow = flow_for(instruction);
    switch (flow.kind) {
    case Flow::Kind::Normal:
    case Flow::Kind::Return:
        emit_instruction(writer, instruction);
        break;
    case Flow::Kind::Jump:
        for (const auto& line : flow.pre) writer.line(line);
        break;
    case Flow::Kind::Conditional:
        for (const auto& line : flow.pre) writer.line(line);
        return true;
    case Flow::Kind::Stop:
        break;
    }
    return false;
}

void FunctionEmitter::emit_body(CodeWriter& writer, bool main_chunk) {
    CodeWriter structured(writer.indent_level());
    const bool structured_ok =
        context_.options.prefer_structured_control_flow &&
        emit_structured(structured);
    if (structured_ok) {
        emit_declarations(writer, main_chunk, structured.str());
        writer.append(structured);
        return;
    }

    if (context_.options.allow_state_machine_fallback) {
        CodeWriter state_machine(writer.indent_level());
        state_machine_mode_ = true;
        emit_state_machine(state_machine);
        emit_declarations(writer, main_chunk, state_machine.str());
        state_machine_mode_ = false;
        writer.append(state_machine);
        return;
    }

    writer.line("error(\"control flow could not be restructured\")");
    context_.add(
        DiagnosticSeverity::Error,
        "emit.unstructured",
        "Control flow could not be restructured and state-machine fallback is disabled",
        0,
        prototype_.id
    );
}

void FunctionEmitter::emit_function_expression(CodeWriter& writer) {
    naming_pc_ = executable_.empty()
        ? std::optional<std::uint32_t>{0}
        : std::optional<std::uint32_t>{executable_.front()->pc};
    std::vector<std::string> parameters;
    for (std::size_t i = 0; i < prototype_.num_parameters; ++i) {
        context_.check_cancelled();
        parameters.push_back(register_storage_name(static_cast<std::int32_t>(i)));
    }
    if (prototype_.vararg_flags != 0) {
        parameters.push_back("...");
    }

    writer.raw("function(" + join(parameters, ", ") + ")\n");
    writer.indent();
    emit_body(writer, false);
    writer.unindent();
    writer.begin_line();
    writer.raw("end");
}

[[nodiscard]] std::string operand_summary(const Module& module, const Prototype& prototype, const Instruction& instruction) {
    std::ostringstream stream;
    if (module.vm == VmKind::Lua51) {
        stream << "A=" << instruction.a << " B=" << instruction.b << " C=" << instruction.c
               << " Bx=" << instruction.bx << " sBx=" << instruction.sbx;
        if (instruction.width > 1) stream << " extra=0x" << std::hex << std::uppercase << instruction.aux;
    } else {
        stream << "A=" << instruction.a << " B=" << instruction.b << " C=" << instruction.c
               << " D=" << instruction.d << " E=" << instruction.e;
        if (instruction.aux != 0 || instruction.width > 1) stream << " AUX=0x" << std::hex << std::uppercase << instruction.aux;
    }
    (void)prototype;
    return stream.str();
}

} // namespace

std::string emit_source(const Module& module, ParseContext& context) {
    SourceEmitter emitter(module, context);
    auto source = emitter.emit();

    if (context.options.include_diagnostics_as_comments && !context.diagnostics.empty()) {
        CodeWriter prefix;
        bool emitted = false;
        for (const auto& diagnostic : context.diagnostics) {
            context.check_cancelled();
            if (diagnostic.severity == DiagnosticSeverity::Note) continue;
            emitted = true;
            prefix.line(
                "-- [" + std::string(severity_name(diagnostic.severity)) + "] " +
                diagnostic.code + ": " + diagnostic.message
            );
        }
        if (emitted) prefix.line();
        prefix.append(source);
        return prefix.take();
    }
    return source;
}

std::string emit_execution_slice(
    const Module& module,
    std::span<const ExecutionSliceInstruction> instructions,
    ParseContext& context
) {
    CodeWriter writer;
    if (!module.compiler_error.empty()) {
        writer.line("-- Luau compiler returned an error instead of a bytecode chunk:");
        writer.line("error(" + escape_lua_string(module.compiler_error) + ")");
        return writer.take();
    }

    struct PrototypeGroup {
        std::size_t function_index{};
        std::vector<ExecutionSliceInstruction> records;
    };

    std::vector<PrototypeGroup> groups;
    std::unordered_map<std::size_t, std::size_t> group_by_prototype;
    for (const auto& record : instructions) {
        context.check_cancelled();
        auto [iterator, inserted] = group_by_prototype.emplace(record.function_index, groups.size());
        if (inserted) {
            PrototypeGroup group;
            group.function_index = record.function_index;
            groups.push_back(std::move(group));
        }
        groups[iterator->second].records.push_back(record);
    }
    for (PrototypeGroup& group : groups) {
        std::stable_sort(
            group.records.begin(),
            group.records.end(),
            [](const ExecutionSliceInstruction& left, const ExecutionSliceInstruction& right) {
                return left.program_counter < right.program_counter;
            }
        );
    }

    if (context.options.include_instruction_comments) {
        writer.line("-- Newly discovered dynamic Luau execution slice.");
        writer.line("-- Instruction bodies are grouped by prototype and ordered by bytecode PC.");
        writer.line("-- Observation comments retain the first dynamic sequence and VM frame.");
        writer.line("-- Helper functions are intentionally not invoked by this file.");
        writer.line();
    }

    SourceEmitter owner(module, context);
    std::size_t emitted_group = 0;
    for (const PrototypeGroup& group : groups) {
        context.check_cancelled();
        if (group.function_index >= module.functions.size()) {
            context.warn(
                "emit.slice_function",
                "Execution slice references an invalid function index",
                0,
                group.function_index
            );
            if (context.options.include_instruction_comments) {
                writer.line(
                    "-- skipped invalid function " + std::to_string(group.function_index)
                );
            }
            continue;
        }

        const Prototype& prototype = module.functions[group.function_index];
        const std::string helper =
            "__decompiled_slice_" + std::to_string(++emitted_group) +
            "_p" + std::to_string(group.function_index);
        writer.line("local function " + helper + "(...)");
        writer.indent();
        if (context.options.include_instruction_comments) {
            writer.line(
                "-- prototype: " + std::to_string(group.function_index) +
                (prototype.debug_name.empty() ? std::string{} : " (" + prototype.debug_name + ")")
            );
        }
        FunctionEmitter emitter(owner, module, context, prototype, {}, true);
        emitter.emit_execution_slice_body(writer, group.records);
        writer.unindent();
        writer.line("end");
        writer.line();
    }

    if (emitted_group == 0 && context.options.include_instruction_comments)
        writer.line("-- No newly discovered instruction bodies were available in this segment.");
    return writer.take();
}

std::string emit_execution_stream(
    const Module& module,
    std::span<const ExecutionStreamInstruction> instructions,
    ParseContext& context,
    std::ostream* output
) {
    CodeWriter writer(0, output);
    constexpr std::size_t max_preallocation = 512u * 1024u * 1024u;
    constexpr std::size_t estimated_bytes_per_instruction = 24;
    writer.reserve(
        std::min(instructions.size(), max_preallocation / estimated_bytes_per_instruction) *
        estimated_bytes_per_instruction
    );
    writer.line("local __frames = {}");

    const std::span<const RuntimeRegisterValue> runtime_values =
        context.options.runtime_register_values;
    const bool runtime_values_sorted = std::is_sorted(
        runtime_values.begin(),
        runtime_values.end(),
        [](const RuntimeRegisterValue& left, const RuntimeRegisterValue& right) {
            return left.stream_index < right.stream_index;
        }
    );
    if (!runtime_values_sorted) {
        context.warn(
            "emit.runtime_value_order",
            "Concrete runtime register values were not ordered by execution-stream index and were ignored",
            0
        );
    }
    const bool has_observed_tables = runtime_values_sorted && std::any_of(
        runtime_values.begin(),
        runtime_values.end(),
        [](const RuntimeRegisterValue& value) {
            return value.kind == RuntimeValueKind::Table && value.payload != 0;
        }
    );
    if (has_observed_tables) {
        writer.line("local __observed_tables = {}");
    }
    const bool has_observed_strings = runtime_values_sorted && std::any_of(
        runtime_values.begin(),
        runtime_values.end(),
        [&](const RuntimeRegisterValue& value) {
            return value.kind == RuntimeValueKind::String &&
                value.payload < context.options.runtime_value_strings.size();
        }
    );
    if (has_observed_strings) {
        writer.line("local __observed_strings = {}");
    }

    struct FrameState {
        // Both fields use zero as "unset"; real values are stored plus one.
        std::uint32_t function_index_plus_one{};
        std::uint32_t pending_conditional_pc_plus_one{};
    };

    SourceEmitter owner(module, context);
    std::vector<std::unique_ptr<FunctionEmitter>> prototype_emitters(module.functions.size());
    std::vector<FrameState> frames;
    std::vector<const RuntimeSymbolizationAnnotation*> symbolization_annotations;
    symbolization_annotations.reserve(context.options.runtime_symbolization_annotations.size());
    for (const RuntimeSymbolizationAnnotation& annotation :
         context.options.runtime_symbolization_annotations) {
        if (!annotation.text.empty() && annotation.stream_index < instructions.size()) {
            symbolization_annotations.push_back(&annotation);
        }
    }
    std::stable_sort(
        symbolization_annotations.begin(),
        symbolization_annotations.end(),
        [](const RuntimeSymbolizationAnnotation* left,
           const RuntimeSymbolizationAnnotation* right) {
            return left->stream_index < right->stream_index;
        }
    );
    std::size_t symbolization_annotation_cursor = 0;
    std::size_t runtime_value_cursor = 0;
    std::unordered_set<std::uint64_t> materialized_table_addresses;
    std::unordered_set<std::uint64_t> materialized_string_indices;
    bool warned_invalid_runtime_string = false;
    bool warned_invalid_runtime_register = false;

    for (std::size_t stream_index = 0; stream_index < instructions.size(); ++stream_index) {
        context.check_cancelled();
        const ExecutionStreamInstruction& record = instructions[stream_index];
        if (record.function_index >= module.functions.size()) {
            context.warn(
                "emit.stream_function",
                "Execution stream references an invalid function index",
                0,
                record.function_index,
                record.program_counter
            );
            continue;
        }

        const std::size_t frame_slot = record.frame_serial;
        if (frame_slot >= frames.size()) {
            frames.resize(frame_slot + 1);
        }
        FrameState& frame = frames[frame_slot];
        const std::uint32_t encoded_function = record.function_index + 1;
        const bool new_frame = frame.function_index_plus_one == 0;
        if (new_frame) {
            frame.function_index_plus_one = encoded_function;
        } else if (frame.function_index_plus_one != encoded_function) {
            context.warn(
                "emit.stream_frame",
                "One runtime frame was associated with multiple prototypes",
                0,
                record.function_index,
                record.program_counter
            );
            continue;
        }

        std::unique_ptr<FunctionEmitter>& prototype_emitter =
            prototype_emitters[record.function_index];
        if (!prototype_emitter) {
            prototype_emitter = std::make_unique<FunctionEmitter>(
                owner,
                module,
                context,
                module.functions[record.function_index],
                std::vector<CapturedBinding>{},
                true,
                true,
                std::string{}
            );
        }
        FunctionEmitter& emitter = *prototype_emitter;
        emitter.set_execution_stream_frame(record.frame_serial);
        if (new_frame) {
            emitter.emit_execution_stream_declaration(writer);
        }

        const std::optional<std::uint32_t> preceding_conditional =
            frame.pending_conditional_pc_plus_one == 0
            ? std::nullopt
            : std::optional<std::uint32_t>(frame.pending_conditional_pc_plus_one - 1);
        const bool conditional = emitter.emit_execution_stream_instruction(
            writer,
            record.program_counter,
            preceding_conditional
        );
        frame.pending_conditional_pc_plus_one =
            conditional ? record.program_counter + 1 : 0;

        if (runtime_values_sorted) {
            while (runtime_value_cursor < runtime_values.size() &&
                   runtime_values[runtime_value_cursor].stream_index < stream_index) {
                ++runtime_value_cursor;
            }
            while (runtime_value_cursor < runtime_values.size() &&
                   runtime_values[runtime_value_cursor].stream_index == stream_index) {
                const RuntimeRegisterValue& observed = runtime_values[runtime_value_cursor++];
                if (observed.register_index >= module.functions[record.function_index].max_stack_size) {
                    if (!warned_invalid_runtime_register) {
                        context.warn(
                            "emit.runtime_value_register",
                            "Concrete runtime evidence referenced a register outside its prototype stack",
                            0,
                            record.function_index,
                            record.program_counter
                        );
                        warned_invalid_runtime_register = true;
                    }
                    continue;
                }

                std::string expression;
                switch (observed.kind) {
                case RuntimeValueKind::Nil:
                    expression = "nil";
                    break;
                case RuntimeValueKind::Boolean:
                    expression = observed.payload == 0 ? "false" : "true";
                    break;
                case RuntimeValueKind::Number:
                    expression = format_number(std::bit_cast<double>(observed.payload));
                    break;
                case RuntimeValueKind::Integer:
                    expression = std::to_string(std::bit_cast<std::int64_t>(observed.payload));
                    break;
                case RuntimeValueKind::String:
                    if (observed.payload >= context.options.runtime_value_strings.size()) {
                        if (!warned_invalid_runtime_string) {
                            context.warn(
                                "emit.runtime_value_string",
                                "Concrete runtime evidence referenced a missing interned string",
                                0,
                                record.function_index,
                                record.program_counter
                            );
                            warned_invalid_runtime_string = true;
                        }
                        continue;
                    }
                    expression = "__observed_strings[" +
                        std::to_string(observed.payload + 1) + "]";
                    if (materialized_string_indices.insert(observed.payload).second) {
                        writer.line(
                            expression + " = " + escape_lua_string(
                                context.options.runtime_value_strings[
                                    static_cast<std::size_t>(observed.payload)
                                ]
                            )
                        );
                    }
                    break;
                case RuntimeValueKind::Table:
                    if (observed.payload == 0)
                        continue;
                    expression = observed_table_expression(observed.payload);
                    if (materialized_table_addresses.insert(observed.payload).second) {
                        writer.line(expression + " = {}");
                    }
                    break;
                }
                writer.line(
                    emitter.register_name(static_cast<std::int32_t>(observed.register_index)) +
                    " = " + expression
                );
            }
        }

        while (symbolization_annotation_cursor < symbolization_annotations.size() &&
               symbolization_annotations[symbolization_annotation_cursor]->stream_index < stream_index) {
            ++symbolization_annotation_cursor;
        }
        while (symbolization_annotation_cursor < symbolization_annotations.size() &&
               symbolization_annotations[symbolization_annotation_cursor]->stream_index == stream_index) {
            std::string text = symbolization_annotations[symbolization_annotation_cursor]->text;
            for (char& ch : text) {
                if (ch == '\r' || ch == '\n' || ch == '\0') {
                    ch = ' ';
                }
            }
            writer.line("-- symbolize: " + text);
            ++symbolization_annotation_cursor;
        }
    }

    return writer.take();
}

std::string emit_disassembly(const Module& module, ParseContext& context) {
    CodeWriter writer;
    if (!module.compiler_error.empty()) {
        writer.line("Luau compiler error: " + module.compiler_error);
        return writer.take();
    }

    writer.line(module.vm == VmKind::Lua51
        ? "format: Lua 5.1"
        : "format: Luau v" + std::to_string(module.bytecode_version) + " (opcode key " + std::to_string(module.opcode_key) + ")");
    writer.line("functions: " + std::to_string(module.functions.size()));
    writer.line("main: " + std::to_string(module.main_function));
    writer.line();

    for (const auto& function : module.functions) {
        context.check_cancelled();
        writer.line(
            "function[" + std::to_string(function.id) + "] " +
            (function.debug_name.empty() ? "<anonymous>" : function.debug_name) +
            " params=" + std::to_string(function.num_parameters) +
            " upvalues=" + std::to_string(function.num_upvalues) +
            " stack=" + std::to_string(function.max_stack_size)
        );
        writer.indent();
        for (const auto& instruction : function.instructions) {
            context.check_cancelled();
            std::ostringstream line;
            line << std::setw(6) << std::setfill('0') << instruction.pc << "  "
                 << std::left << std::setw(18) << std::setfill(' ') << instruction.name
                 << operand_summary(module, function, instruction)
                 << "  raw=0x" << std::hex << std::uppercase << std::right
                 << std::setw(8) << std::setfill('0') << instruction.raw;
            if (instruction.data_word) line << "  ; closure metadata";
            writer.line(line.str());
        }
        writer.unindent();
        writer.line();
    }
    return writer.take();
}

} // namespace medal::detail
