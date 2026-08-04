#include "byte_reader.hpp"

#include <array>
#include <cmath>
#include <functional>
#include <optional>
#include <sstream>

namespace medal::detail {
namespace {

constexpr std::array<std::string_view, 38> kLua51OpcodeNames{
    "MOVE", "LOADK", "LOADBOOL", "LOADNIL", "GETUPVAL", "GETGLOBAL", "GETTABLE",
    "SETGLOBAL", "SETUPVAL", "SETTABLE", "NEWTABLE", "SELF", "ADD", "SUB", "MUL",
    "DIV", "MOD", "POW", "UNM", "NOT", "LEN", "CONCAT", "JMP", "EQ", "LT", "LE",
    "TEST", "TESTSET", "CALL", "TAILCALL", "RETURN", "FORLOOP", "FORPREP", "TFORLOOP",
    "SETLIST", "CLOSE", "CLOSURE", "VARARG"
};

[[nodiscard]] std::size_t checked_count(
    ByteReader& reader,
    ParseContext& context,
    std::size_t maximum,
    std::string_view what,
    std::uint8_t int_width
) {
    const auto start = reader.offset();
    const auto signed_value = reader.signed_width(int_width);
    if (signed_value < 0) {
        throw ParseError("lua51.negative_count", std::string(what) + " count is negative", start);
    }
    const auto value = static_cast<std::uint64_t>(signed_value);
    if (value > maximum || value > std::numeric_limits<std::size_t>::max()) {
        throw ParseError("limit.count", std::string(what) + " count exceeds the configured limit", start);
    }
    context.count(static_cast<std::size_t>(value), start, what);
    return static_cast<std::size_t>(value);
}

[[nodiscard]] std::optional<std::string> read_lua_string(
    ByteReader& reader,
    ParseContext& context,
    const Lua51Header& header,
    std::string_view what
) {
    const auto start = reader.offset();
    const auto length64 = reader.unsigned_width(header.size_t_width);
    if (length64 == 0) {
        return std::nullopt;
    }
    if (length64 > context.options.limits.max_string_bytes || length64 > std::numeric_limits<std::size_t>::max()) {
        throw ParseError("limit.string", std::string(what) + " exceeds the configured string limit", start);
    }
    context.count(static_cast<std::size_t>(length64), start, what);
    auto value = reader.string_bytes(static_cast<std::size_t>(length64));
    if (!value.empty() && value.back() == '\0') {
        value.pop_back();
    } else {
        context.warn(
            "lua51.string_without_terminator",
            std::string(what) + " does not end with the required NUL terminator; preserving all bytes",
            start
        );
    }
    return value;
}

[[nodiscard]] double read_lua_number(ByteReader& reader, const Lua51Header& header) {
    if (header.number_width == 4) {
        return static_cast<double>(reader.f32());
    }
    if (header.number_width == 8) {
        return reader.f64();
    }
    throw ParseError(
        "lua51.number_width",
        "Unsupported lua_Number width " + std::to_string(header.number_width),
        reader.offset()
    );
}

void decode_instructions(Prototype& prototype, const Module& module, ParseContext& context) {
    std::vector<bool> consumed(prototype.raw_code.size(), false);
    prototype.instructions.clear();
    prototype.pc_to_instruction.assign(prototype.raw_code.size(), no_index);
    prototype.instructions.reserve(prototype.raw_code.size());

    for (std::size_t pc = 0; pc < prototype.raw_code.size(); ++pc) {
        context.check_cancelled();
        if (consumed[pc]) {
            continue;
        }

        const auto raw = prototype.raw_code[pc];
        Instruction instruction;
        instruction.pc = static_cast<std::uint32_t>(pc);
        instruction.raw = raw;
        instruction.opcode = static_cast<std::uint16_t>(raw & 0x3fU);
        instruction.a = static_cast<std::int32_t>((raw >> 6) & 0xffU);
        instruction.c = static_cast<std::int32_t>((raw >> 14) & 0x1ffU);
        instruction.b = static_cast<std::int32_t>((raw >> 23) & 0x1ffU);
        instruction.bx = static_cast<std::int32_t>((raw >> 14) & 0x3ffffU);
        instruction.sbx = instruction.bx - 131071;

        if (instruction.opcode < kLua51OpcodeNames.size()) {
            instruction.name = std::string(kLua51OpcodeNames[instruction.opcode]);
        } else {
            instruction.known = false;
            instruction.name = "OP_" + std::to_string(instruction.opcode);
            context.warn(
                "lua51.unknown_opcode",
                "Unknown Lua 5.1 opcode " + std::to_string(instruction.opcode),
                0,
                prototype.id,
                static_cast<std::int64_t>(pc)
            );
        }

        if (instruction.opcode == 34 && instruction.c == 0) { // SETLIST with extended C
            if (pc + 1 >= prototype.raw_code.size()) {
                context.add(
                    DiagnosticSeverity::Error,
                    "lua51.setlist_missing_extra",
                    "SETLIST with C=0 is missing its following extended-index word",
                    0,
                    prototype.id,
                    static_cast<std::int64_t>(pc)
                );
            } else {
                instruction.aux = prototype.raw_code[pc + 1];
                instruction.width = 2;
                consumed[pc + 1] = true;
            }
        }

        if (instruction.opcode == 33 && instruction.c == 0) {
            context.warn(
                "lua51.tforloop_result_count",
                "TFORLOOP declares zero iterator results; emitting one result to keep reconstructed source valid",
                0,
                prototype.id,
                static_cast<std::int64_t>(pc)
            );
        }

        if (instruction.opcode == 36) { // CLOSURE capture descriptors
            std::size_t capture_count = 0;
            if (instruction.bx >= 0 && static_cast<std::size_t>(instruction.bx) < prototype.children.size()) {
                const auto child_id = prototype.children[static_cast<std::size_t>(instruction.bx)];
                if (child_id < module.functions.size()) {
                    capture_count = module.functions[child_id].num_upvalues;
                }
            } else {
                context.warn(
                    "lua51.closure_index",
                    "CLOSURE references a child prototype outside the child table",
                    0,
                    prototype.id,
                    static_cast<std::int64_t>(pc)
                );
            }

            for (std::size_t index = 0; index < capture_count; ++index) {
                context.check_cancelled();
                const auto capture_pc = pc + 1 + index;
                if (capture_pc >= prototype.raw_code.size()) {
                    context.add(
                        DiagnosticSeverity::Error,
                        "lua51.closure_capture_truncated",
                        "CLOSURE capture descriptor list is truncated",
                        0,
                        prototype.id,
                        static_cast<std::int64_t>(pc)
                    );
                    break;
                }
                const auto capture_raw = prototype.raw_code[capture_pc];
                const auto capture_op = capture_raw & 0x3fU;
                const auto capture_b = static_cast<std::uint16_t>((capture_raw >> 23) & 0x1ffU);
                Capture capture;
                capture.source = capture_b;
                if (capture_op == 0) { // MOVE: capture parent stack slot by reference
                    capture.kind = Capture::Kind::Reference;
                } else if (capture_op == 4) { // GETUPVAL: forward parent upvalue
                    capture.kind = Capture::Kind::UpvalueReference;
                } else {
                    capture.kind = Capture::Kind::Unknown;
                    context.warn(
                        "lua51.invalid_capture",
                        "CLOSURE capture descriptor is neither MOVE nor GETUPVAL",
                        0,
                        prototype.id,
                        static_cast<std::int64_t>(capture_pc)
                    );
                }
                instruction.captures.push_back(capture);
                consumed[capture_pc] = true;
            }
            instruction.width = static_cast<std::uint16_t>(1 + instruction.captures.size());
        }

        prototype.pc_to_instruction[instruction.pc] = prototype.instructions.size();
        prototype.instructions.push_back(std::move(instruction));
    }

    // Validate all control-flow targets after data words have been identified.
    for (const auto& instruction : prototype.instructions) {
        context.check_cancelled();
        auto validate_target = [&](std::int64_t target, std::string_view code) {
            if (target < 0 || target >= static_cast<std::int64_t>(prototype.raw_code.size())) {
                context.warn(
                    std::string(code),
                    "Control-flow target " + std::to_string(target) + " is outside the function",
                    0,
                    prototype.id,
                    instruction.pc
                );
                return;
            }
            if (static_cast<std::size_t>(target) >= prototype.pc_to_instruction.size() ||
                prototype.pc_to_instruction[static_cast<std::size_t>(target)] == no_index) {
                context.warn(
                    "lua51.jump_into_data",
                    "Control flow targets an extended SETLIST word or a CLOSURE capture descriptor",
                    0,
                    prototype.id,
                    instruction.pc
                );
            }
        };

        switch (instruction.opcode) {
        case 22: // JMP
        case 31: // FORLOOP
        case 32: // FORPREP
            validate_target(
                static_cast<std::int64_t>(instruction.pc) + 1 + instruction.sbx,
                "lua51.jump_target"
            );
            break;
        default:
            break;
        }
    }
}

[[nodiscard]] std::size_t parse_prototype(
    ByteReader& reader,
    ParseContext& context,
    Module& module,
    const std::string& inherited_source,
    std::size_t depth
) {
    if (depth > context.options.limits.max_recursion_depth) {
        throw ParseError("limit.recursion", "Lua 5.1 prototype nesting is too deep", reader.offset());
    }
    if (module.functions.size() >= context.options.limits.max_functions) {
        throw ParseError("limit.functions", "Lua 5.1 chunk contains too many functions", reader.offset());
    }

    const auto id = module.functions.size();
    module.functions.emplace_back();
    module.functions[id].id = id;

    Prototype prototype;
    prototype.id = id;

    const auto source = read_lua_string(reader, context, module.lua51_header, "function source name");
    prototype.source_name = source ? *source : inherited_source;
    prototype.debug_name.clear();

    const auto line_start = reader.signed_width(module.lua51_header.int_width);
    const auto line_end = reader.signed_width(module.lua51_header.int_width);
    if (line_start < 0 || line_end < 0 || line_start > std::numeric_limits<std::uint32_t>::max() || line_end > std::numeric_limits<std::uint32_t>::max()) {
        throw ParseError("lua51.line_range", "Function line range is invalid", reader.offset());
    }
    prototype.line_defined = static_cast<std::uint32_t>(line_start);
    prototype.last_line_defined = static_cast<std::uint32_t>(line_end);
    prototype.num_upvalues = reader.u8();
    prototype.num_parameters = reader.u8();
    prototype.vararg_flags = reader.u8();
    prototype.max_stack_size = reader.u8();

    if (prototype.max_stack_size == 0) {
        context.warn(
            "lua51.stack_size",
            "Function declares a zero-sized stack frame",
            reader.offset(),
            id
        );
    }
    if (prototype.num_parameters > prototype.max_stack_size) {
        context.warn(
            "lua51.parameter_count",
            "Function parameter count exceeds its declared stack size",
            reader.offset(),
            id
        );
    }
    if (prototype.line_defined > prototype.last_line_defined && prototype.last_line_defined != 0) {
        context.warn(
            "lua51.line_order",
            "Function start line is greater than its end line",
            reader.offset(),
            id
        );
    }

    const auto code_limit = std::min<std::size_t>(
        context.options.limits.max_instructions_per_function,
        std::numeric_limits<std::uint32_t>::max()
    );
    const auto code_count = checked_count(
        reader,
        context,
        code_limit,
        "instruction",
        module.lua51_header.int_width
    );
    prototype.raw_code.reserve(code_count);
    for (std::size_t i = 0; i < code_count; ++i) {
        context.check_cancelled();
        prototype.raw_code.push_back(reader.u32());
    }

    const auto constant_count = checked_count(
        reader,
        context,
        context.options.limits.max_constants_per_function,
        "constant",
        module.lua51_header.int_width
    );
    prototype.constants.reserve(constant_count);
    for (std::size_t i = 0; i < constant_count; ++i) {
        context.check_cancelled();
        const auto tag_offset = reader.offset();
        const auto tag = reader.u8();
        Constant constant;
        switch (tag) {
        case 0:
            constant.kind = Constant::Kind::Nil;
            break;
        case 1:
            constant.kind = Constant::Kind::Boolean;
            {
                const auto value_offset = reader.offset();
                const auto value = reader.u8();
                if (value > 1) {
                    context.warn(
                        "lua51.boolean_value",
                        "Boolean constant payload is not 0 or 1; treating every nonzero value as true",
                        value_offset,
                        id
                    );
                }
                constant.boolean = value != 0;
            }
            break;
        case 3:
            if (module.lua51_header.number_is_integral) {
                constant.kind = Constant::Kind::Integer;
                constant.integer = reader.signed_width(module.lua51_header.number_width);
            } else {
                constant.kind = Constant::Kind::Number;
                constant.number = read_lua_number(reader, module.lua51_header);
            }
            break;
        case 4: {
            constant.kind = Constant::Kind::String;
            const auto value = read_lua_string(reader, context, module.lua51_header, "constant string");
            constant.string = value.value_or(std::string{});
            if (!value) {
                context.warn(
                    "lua51.null_string_constant",
                    "A string constant has a null TValue payload; representing it as an empty string",
                    tag_offset,
                    id
                );
            }
            break;
        }
        default:
            throw ParseError(
                "lua51.constant_tag",
                "Unknown Lua 5.1 constant tag " + std::to_string(tag),
                tag_offset
            );
        }
        prototype.constants.push_back(std::move(constant));
    }

    const auto child_count = checked_count(
        reader,
        context,
        context.options.limits.max_functions,
        "child function",
        module.lua51_header.int_width
    );
    prototype.children.reserve(child_count);

    // Store the partially parsed prototype before descending so nested IDs remain stable.
    module.functions[id] = prototype;
    for (std::size_t i = 0; i < child_count; ++i) {
        context.check_cancelled();
        const auto child_id = parse_prototype(reader, context, module, prototype.source_name, depth + 1);
        module.functions[id].children.push_back(child_id);
    }

    auto& target = module.functions[id];

    const auto line_info_count = checked_count(
        reader,
        context,
        code_limit,
        "line-info",
        module.lua51_header.int_width
    );
    target.line_info.reserve(line_info_count);
    for (std::size_t i = 0; i < line_info_count; ++i) {
        context.check_cancelled();
        const auto line = reader.signed_width(module.lua51_header.int_width);
        if (line < 0 || line > std::numeric_limits<std::uint32_t>::max()) {
            throw ParseError("lua51.line_info", "Line information value is invalid", reader.offset());
        }
        target.line_info.push_back(static_cast<std::uint32_t>(line));
    }
    if (line_info_count != 0 && line_info_count != target.raw_code.size()) {
        context.warn(
            "lua51.line_info_count",
            "Line-info count does not match the instruction-word count",
            reader.offset(),
            id
        );
    }

    const auto local_count = checked_count(
        reader,
        context,
        context.options.limits.max_total_items,
        "local variable",
        module.lua51_header.int_width
    );
    target.locals.reserve(local_count);
    for (std::size_t i = 0; i < local_count; ++i) {
        context.check_cancelled();
        DebugLocal local;
        local.name = read_lua_string(reader, context, module.lua51_header, "local name").value_or(std::string{});
        const auto start_pc = reader.signed_width(module.lua51_header.int_width);
        const auto end_pc = reader.signed_width(module.lua51_header.int_width);
        if (start_pc < 0 || end_pc < 0 || start_pc > std::numeric_limits<std::uint32_t>::max() || end_pc > std::numeric_limits<std::uint32_t>::max()) {
            throw ParseError("lua51.local_range", "Local-variable range is invalid", reader.offset());
        }
        local.start_pc = static_cast<std::uint32_t>(start_pc);
        local.end_pc = static_cast<std::uint32_t>(end_pc);
        if (local.start_pc > local.end_pc) {
            context.warn(
                "lua51.local_order",
                "Local-variable debug range starts after it ends",
                reader.offset(),
                id
            );
        }
        if (local.end_pc > target.raw_code.size()) {
            context.warn(
                "lua51.local_pc",
                "Local-variable debug range extends beyond the function code",
                reader.offset(),
                id
            );
        }
        // Lua 5.1 debug locals do not store a register. The declaration order is the best available hint.
        local.reg = static_cast<std::uint8_t>(std::min<std::size_t>(i, 255));
        target.locals.push_back(std::move(local));
    }

    const auto upvalue_name_count = checked_count(
        reader,
        context,
        context.options.limits.max_total_items,
        "upvalue name",
        module.lua51_header.int_width
    );
    target.upvalue_names.reserve(upvalue_name_count);
    for (std::size_t i = 0; i < upvalue_name_count; ++i) {
        context.check_cancelled();
        target.upvalue_names.push_back(
            read_lua_string(reader, context, module.lua51_header, "upvalue name").value_or(std::string{})
        );
    }
    if (upvalue_name_count != 0 && upvalue_name_count != target.num_upvalues) {
        context.warn(
            "lua51.upvalue_name_count",
            "Upvalue-name count does not match the function upvalue count",
            reader.offset(),
            id
        );
    }

    decode_instructions(target, module, context);
    return id;
}

} // namespace

Module parse_lua51(std::span<const std::uint8_t> bytes, ParseContext& context) {
    ByteReader reader(bytes);
    static constexpr std::array<std::uint8_t, 4> signature{0x1b, 'L', 'u', 'a'};
    reader.expect(signature, "Lua signature");

    const auto version_offset = reader.offset();
    const auto version = reader.u8();
    if (version != 0x51) {
        throw ParseError(
            "lua51.version",
            "Expected Lua 5.1 bytecode version 0x51, got 0x" + [&] {
                constexpr char hex[] = "0123456789ABCDEF";
                std::string result;
                result.push_back(hex[(version >> 4) & 0xf]);
                result.push_back(hex[version & 0xf]);
                return result;
            }(),
            version_offset
        );
    }

    const auto format = reader.u8();
    if (format != 0) {
        throw ParseError("lua51.format", "Only the official Lua 5.1 chunk format (0) is supported", reader.offset() - 1);
    }

    Module module;
    module.vm = VmKind::Lua51;
    module.bytecode_version = version;

    const auto endian_byte = reader.u8();
    if (endian_byte == 0) {
        module.lua51_header.endian = Endian::Big;
    } else if (endian_byte == 1) {
        module.lua51_header.endian = Endian::Little;
    } else {
        throw ParseError("lua51.endianness", "Lua 5.1 endianness byte must be 0 or 1", reader.offset() - 1);
    }

    module.lua51_header.int_width = reader.u8();
    module.lua51_header.size_t_width = reader.u8();
    module.lua51_header.instruction_width = reader.u8();
    module.lua51_header.number_width = reader.u8();
    const auto integral = reader.u8();
    if (integral > 1) {
        throw ParseError("lua51.integral_flag", "Lua 5.1 integral-number flag must be 0 or 1", reader.offset() - 1);
    }
    module.lua51_header.number_is_integral = integral != 0;

    auto valid_integer_width = [](std::uint8_t width) { return width == 1 || width == 2 || width == 4 || width == 8; };
    if (!valid_integer_width(module.lua51_header.int_width)) {
        throw ParseError("lua51.int_width", "Unsupported Lua int width", reader.offset());
    }
    if (!valid_integer_width(module.lua51_header.size_t_width)) {
        throw ParseError("lua51.size_t_width", "Unsupported Lua size_t width", reader.offset());
    }
    if (module.lua51_header.instruction_width != 4) {
        throw ParseError("lua51.instruction_width", "Lua 5.1 instruction words must be 4 bytes", reader.offset());
    }
    if (module.lua51_header.number_is_integral) {
        if (!valid_integer_width(module.lua51_header.number_width)) {
            throw ParseError("lua51.number_width", "Unsupported integral lua_Number width", reader.offset());
        }
    } else if (module.lua51_header.number_width != 4 && module.lua51_header.number_width != 8) {
        throw ParseError("lua51.number_width", "Floating-point lua_Number must be 4 or 8 bytes", reader.offset());
    }

    if (module.lua51_header.int_width != 4 || module.lua51_header.size_t_width != 4 ||
        module.lua51_header.number_width != 8 || module.lua51_header.number_is_integral) {
        context.note(
            "lua51.portable_header",
            "Parsed a non-default Lua 5.1 ABI using the widths and endianness declared by the chunk header",
            reader.offset()
        );
    }

    reader.set_endian(module.lua51_header.endian);
    module.main_function = parse_prototype(reader, context, module, std::string{}, 0);

    if (!reader.empty()) {
        context.warn(
            "lua51.trailing_bytes",
            "The Lua 5.1 chunk has " + std::to_string(reader.remaining()) + " trailing byte(s)",
            reader.offset()
        );
    }

    return module;
}

} // namespace medal::detail
