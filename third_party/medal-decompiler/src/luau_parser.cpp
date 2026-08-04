#include "byte_reader.hpp"

#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <sstream>

namespace medal::detail {
namespace {

constexpr std::array<std::string_view, 89> kLuauOpcodeNames{
    "NOP", "BREAK", "LOADNIL", "LOADB", "LOADN", "LOADK", "MOVE", "GETGLOBAL",
    "SETGLOBAL", "GETUPVAL", "SETUPVAL", "CLOSEUPVALS", "GETIMPORT", "GETTABLE",
    "SETTABLE", "GETTABLEKS", "SETTABLEKS", "GETTABLEN", "SETTABLEN", "NEWCLOSURE",
    "NAMECALL", "CALL", "RETURN", "JUMP", "JUMPBACK", "JUMPIF", "JUMPIFNOT",
    "JUMPIFEQ", "JUMPIFLE", "JUMPIFLT", "JUMPIFNOTEQ", "JUMPIFNOTLE", "JUMPIFNOTLT",
    "ADD", "SUB", "MUL", "DIV", "MOD", "POW", "ADDK", "SUBK", "MULK", "DIVK",
    "MODK", "POWK", "AND", "OR", "ANDK", "ORK", "CONCAT", "NOT", "MINUS",
    "LENGTH", "NEWTABLE", "DUPTABLE", "SETLIST", "FORNPREP", "FORNLOOP", "FORGLOOP",
    "FORGPREP_INEXT", "FASTCALL3", "FORGPREP_NEXT", "NATIVECALL", "GETVARARGS",
    "DUPCLOSURE", "PREPVARARGS", "LOADKX", "JUMPX", "FASTCALL", "COVERAGE", "CAPTURE",
    "SUBRK", "DIVRK", "FASTCALL1", "FASTCALL2", "FASTCALL2K", "FORGPREP",
    "JUMPXEQKNIL", "JUMPXEQKB", "JUMPXEQKN", "JUMPXEQKS", "IDIV", "IDIVK",
    "GETUDATAKS", "SETUDATAKS", "NAMECALLUDATA", "NEWCLASSMEMBER", "CALLFB",
    "CMPPROTO"
};

enum class Layout {
    ABC,
    AD,
    E,
};

[[nodiscard]] Layout opcode_layout(std::uint16_t opcode) {
    switch (opcode) {
    case 4: case 5: case 12: case 19:
    case 23: case 24: case 25: case 26: case 27: case 28: case 29: case 30: case 31: case 32:
    case 54: case 56: case 57: case 58: case 59: case 61: case 62: case 64:
    case 76: case 77: case 78: case 79: case 80: case 88:
        return Layout::AD;
    case 67: case 69:
        return Layout::E;
    default:
        return Layout::ABC;
    }
}

[[nodiscard]] bool has_aux(std::uint16_t opcode) {
    switch (opcode) {
    case 7: case 8: case 12: case 15: case 16: case 20:
    case 27: case 28: case 29: case 30: case 31: case 32:
    case 53: case 55: case 58: case 60: case 66: case 74: case 75:
    case 77: case 78: case 79: case 80:
    case 83: case 84: case 85: case 86: case 87: case 88:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] std::size_t read_count(
    ByteReader& reader,
    ParseContext& context,
    std::size_t maximum,
    std::string_view what
) {
    const auto start = reader.offset();
    const auto value = reader.usize_uleb(maximum, what);
    context.count(value, start, what);
    return value;
}

[[nodiscard]] std::uint32_t read_u32_uleb(ByteReader& reader, std::string_view what) {
    const auto start = reader.offset();
    const auto value = reader.uleb128();
    if (value > std::numeric_limits<std::uint32_t>::max()) {
        throw ParseError(
            "luau.integer_width",
            std::string(what) + " exceeds the 32-bit range used by Luau bytecode",
            start
        );
    }
    return static_cast<std::uint32_t>(value);
}

[[nodiscard]] std::size_t read_index_uleb(
    ByteReader& reader,
    std::size_t maximum,
    std::string_view what
) {
    const auto start = reader.offset();
    const auto value = reader.uleb128();
    if (value > maximum || value > std::numeric_limits<std::size_t>::max()) {
        throw ParseError(
            "luau.index_width",
            std::string(what) + " exceeds the supported index range",
            start
        );
    }
    return static_cast<std::size_t>(value);
}

[[nodiscard]] std::optional<std::string> string_by_id(
    const Module& module,
    std::uint64_t id,
    ParseContext& context,
    std::size_t offset,
    std::string_view what,
    std::size_t function_id = no_index
) {
    if (id == 0) {
        return std::nullopt;
    }
    const auto index = id - 1;
    if (index >= module.string_table.size()) {
        context.warn(
            "luau.string_index",
            std::string(what) + " references string ID " + std::to_string(id) + " outside the string table",
            offset,
            function_id
        );
        return std::string("<invalid-string-") + std::to_string(id) + ">";
    }
    return module.string_table[static_cast<std::size_t>(index)];
}

[[nodiscard]] std::int64_t decode_integer_constant(
    bool negative,
    std::uint64_t magnitude,
    std::size_t offset
) {
    if (negative) {
        constexpr auto min_magnitude = std::uint64_t{1} << 63;
        if (magnitude > min_magnitude) {
            throw ParseError("luau.integer_overflow", "Negative integer constant exceeds int64 range", offset);
        }
        if (magnitude == min_magnitude) {
            return std::numeric_limits<std::int64_t>::min();
        }
        return -static_cast<std::int64_t>(magnitude);
    }

    if (magnitude > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        throw ParseError("luau.integer_overflow", "Positive integer constant exceeds int64 range", offset);
    }
    return static_cast<std::int64_t>(magnitude);
}

[[nodiscard]] Constant parse_constant(
    ByteReader& reader,
    ParseContext& context,
    Module& module,
    std::uint8_t version,
    std::size_t function_id
) {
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
                    "luau.boolean_value",
                    "Boolean constant payload is not 0 or 1; treating every nonzero value as true",
                    value_offset,
                    function_id
                );
            }
            constant.boolean = value != 0;
        }
        break;
    case 2:
        constant.kind = Constant::Kind::Number;
        constant.number = reader.f64();
        break;
    case 3: {
        constant.kind = Constant::Kind::String;
        const auto id_offset = reader.offset();
        const auto id = reader.uleb128();
        constant.string = string_by_id(module, id, context, id_offset, "String constant", function_id).value_or(std::string{});
        break;
    }
    case 4:
        constant.kind = Constant::Kind::Import;
        constant.import_id = reader.u32();
        break;
    case 5: {
        constant.kind = Constant::Kind::Table;
        const auto key_count = read_count(
            reader,
            context,
            context.options.limits.max_constants_per_function,
            "table-template key"
        );
        constant.table_keys.reserve(key_count);
        for (std::size_t i = 0; i < key_count; ++i) {
            constant.table_keys.push_back(read_index_uleb(
                reader,
                context.options.limits.max_constants_per_function,
                "Table-template constant index"
            ));
        }
        break;
    }
    case 6:
        constant.kind = Constant::Kind::Closure;
        constant.function_index = read_index_uleb(
            reader,
            context.options.limits.max_functions,
            "Closure function index"
        );
        break;
    case 7:
        if (version < 5) {
            context.warn(
                "luau.constant_version",
                "Vector constant appeared before bytecode version 5",
                tag_offset,
                function_id
            );
        }
        constant.kind = Constant::Kind::Vector;
        constant.vector = VectorConstant{
            reader.f32(), reader.f32(), reader.f32(), reader.f32(), false
        };
        break;
    case 8: {
        if (version < 7) {
            context.warn(
                "luau.constant_version",
                "Table-with-constants appeared before bytecode version 7",
                tag_offset,
                function_id
            );
        }
        constant.kind = Constant::Kind::TableWithConstants;
        const auto entry_count = read_count(
            reader,
            context,
            context.options.limits.max_constants_per_function,
            "pre-filled table entry"
        );
        constant.table_entries.reserve(entry_count);
        for (std::size_t i = 0; i < entry_count; ++i) {
            TableEntry entry;
            entry.key_constant = read_index_uleb(
                reader,
                context.options.limits.max_constants_per_function,
                "Pre-filled table key constant index"
            );
            entry.value_constant = reader.i32();
            constant.table_entries.push_back(entry);
        }
        break;
    }
    case 9: {
        if (version < 8) {
            context.warn(
                "luau.constant_version",
                "Integer constant appeared before bytecode version 8",
                tag_offset,
                function_id
            );
        }
        constant.kind = Constant::Kind::Integer;
        const auto sign_offset = reader.offset();
        const auto sign = reader.u8();
        if (sign > 1) {
            context.warn(
                "luau.integer_sign",
                "Integer sign payload is not 0 or 1; treating every nonzero value as negative",
                sign_offset,
                function_id
            );
        }
        const auto negative = sign != 0;
        const auto magnitude_offset = reader.offset();
        const auto magnitude = reader.uleb128();
        constant.integer = decode_integer_constant(negative, magnitude, magnitude_offset);
        break;
    }
    case 11:
        if (version < 9) {
            context.warn(
                "luau.constant_version",
                "Double-precision vector constant appeared before bytecode version 9",
                tag_offset,
                function_id
            );
        }
        constant.kind = Constant::Kind::Vector;
        constant.vector = VectorConstant{
            reader.f64(), reader.f64(), reader.f64(), reader.f64(), true
        };
        break;
    case 10:
        throw ParseError(
            "luau.experimental_constant",
            "Class-shape constants require experimental Luau bytecode version 10, which is intentionally not accepted",
            tag_offset
        );
    default:
        throw ParseError(
            "luau.constant_tag",
            "Unsupported Luau constant tag " + std::to_string(tag) +
                "; supported stable chunks use tags 0-9 and 11",
            tag_offset
        );
    }

    return constant;
}

void decode_instructions(Prototype& prototype, const Module& module, ParseContext& context) {
    constexpr std::size_t progress_interval = 1'000'000;
    prototype.instructions.clear();
    prototype.pc_to_instruction.assign(prototype.raw_code.size(), no_index);
    prototype.instructions.reserve(prototype.raw_code.size());

    std::size_t pc = 0;
    if (prototype.raw_code.size() >= progress_interval)
        context.progress("decoding Luau instructions", 0, prototype.raw_code.size());
    while (pc < prototype.raw_code.size()) {
        context.check_cancelled();
        const auto raw = prototype.raw_code[pc];
        const auto encoded_opcode = static_cast<std::uint8_t>(raw & 0xffU);
        const auto decoded_byte = static_cast<std::uint8_t>(encoded_opcode * module.opcode_key);
        std::uint16_t opcode = decoded_byte;

        Instruction instruction;
        instruction.pc = static_cast<std::uint32_t>(pc);
        instruction.raw = raw;
        instruction.opcode = opcode;
        instruction.a = static_cast<std::int32_t>((raw >> 8) & 0xffU);
        instruction.b = static_cast<std::int32_t>((raw >> 16) & 0xffU);
        instruction.c = static_cast<std::int32_t>((raw >> 24) & 0xffU);
        instruction.d = static_cast<std::int16_t>((raw >> 16) & 0xffffU);
        instruction.e = static_cast<std::int32_t>(raw) >> 8;

        if (opcode == 97) {
            // The Rust project treated 97 as padding/NOP for a legacy encoded stream.
            instruction.opcode = 0;
            opcode = 0;
            instruction.name = "NOP";
            context.warn(
                "luau.legacy_padding_opcode",
                "Decoded legacy opcode 97 as NOP for compatibility with the original project",
                0,
                prototype.id,
                static_cast<std::int64_t>(pc)
            );
        } else if (opcode < kLuauOpcodeNames.size()) {
            instruction.name = std::string(kLuauOpcodeNames[opcode]);
        } else {
            instruction.known = false;
            instruction.name = "OP_" + std::to_string(opcode);
            throw ParseError(
                "luau.unknown_opcode",
                "Decoded opcode " + std::to_string(opcode) +
                    " at PC " + std::to_string(pc) +
                    "; the opcode key may be wrong or the chunk may use an unsupported experimental version",
                0
            );
        }

        switch (opcode_layout(opcode)) {
        case Layout::ABC:
            break;
        case Layout::AD:
            instruction.d = static_cast<std::int16_t>((raw >> 16) & 0xffffU);
            break;
        case Layout::E:
            instruction.e = static_cast<std::int32_t>(raw) >> 8;
            break;
        }

        if (has_aux(opcode)) {
            if (pc + 1 >= prototype.raw_code.size()) {
                throw ParseError(
                    "luau.missing_aux",
                    instruction.name + " at PC " + std::to_string(pc) + " is missing its AUX word",
                    0
                );
            }
            instruction.aux = prototype.raw_code[pc + 1];
            instruction.width = 2;
        }

        if (opcode == 58 && (instruction.aux & 0xffU) == 0) {
            context.warn(
                "luau.forgloop_result_count",
                "FORGLOOP declares zero iterator results; emitting one result to keep reconstructed source valid",
                0,
                prototype.id,
                static_cast<std::int64_t>(pc)
            );
        }

        prototype.pc_to_instruction[instruction.pc] = prototype.instructions.size();
        prototype.instructions.push_back(std::move(instruction));
        pc += prototype.instructions.back().width;
        if (prototype.raw_code.size() >= progress_interval &&
            (pc % progress_interval < prototype.instructions.back().width ||
             pc == prototype.raw_code.size())) {
            context.progress("decoding Luau instructions", pc, prototype.raw_code.size());
        }
    }

    // Attach capture descriptors to NEWCLOSURE and DUPCLOSURE while retaining them in
    // the disassembly. The high-level emitter treats the descriptors as closure metadata.
    for (auto& instruction : prototype.instructions) {
        context.check_cancelled();
        if (instruction.opcode != 19 && instruction.opcode != 64) {
            continue;
        }

        std::size_t child_id = no_index;
        if (instruction.opcode == 19) {
            if (instruction.d >= 0 && static_cast<std::size_t>(instruction.d) < prototype.children.size()) {
                child_id = prototype.children[static_cast<std::size_t>(instruction.d)];
            }
        } else if (instruction.d >= 0 && static_cast<std::size_t>(instruction.d) < prototype.constants.size()) {
            const auto& constant = prototype.constants[static_cast<std::size_t>(instruction.d)];
            if (constant.kind == Constant::Kind::Closure) {
                child_id = constant.function_index;
            }
        }

        if (child_id == no_index || child_id >= module.functions.size()) {
            context.warn(
                "luau.closure_index",
                instruction.name + " references an invalid child function",
                0,
                prototype.id,
                instruction.pc
            );
            continue;
        }

        const auto capture_count = module.functions[child_id].num_upvalues;
        std::uint32_t capture_pc = instruction.pc + 1;
        for (std::size_t capture_index = 0; capture_index < capture_count; ++capture_index, ++capture_pc) {
            context.check_cancelled();
            const std::size_t found = capture_pc < prototype.pc_to_instruction.size()
                ? prototype.pc_to_instruction[capture_pc]
                : no_index;
            if (found == no_index) {
                context.warn(
                    "luau.capture_truncated",
                    instruction.name + " capture list is truncated or crosses an AUX word",
                    0,
                    prototype.id,
                    instruction.pc
                );
                break;
            }
            auto& descriptor = prototype.instructions[found];
            if (descriptor.opcode != 70) {
                context.warn(
                    "luau.invalid_capture",
                    instruction.name + " is not followed by the expected CAPTURE descriptor",
                    0,
                    prototype.id,
                    descriptor.pc
                );
                break;
            }

            Capture capture;
            capture.source = static_cast<std::uint8_t>(descriptor.b);
            switch (descriptor.a) {
            case 0: capture.kind = Capture::Kind::Value; break;
            case 1: capture.kind = Capture::Kind::Reference; break;
            case 2: capture.kind = Capture::Kind::UpvalueReference; break;
            default:
                capture.kind = Capture::Kind::Unknown;
                context.warn(
                    "luau.capture_type",
                    "Unknown Luau capture type " + std::to_string(descriptor.a),
                    0,
                    prototype.id,
                    descriptor.pc
                );
                break;
            }
            instruction.captures.push_back(capture);
            descriptor.data_word = true;
        }
        instruction.width = static_cast<std::uint16_t>(1 + instruction.captures.size());
    }

    auto instruction_at = [&](std::uint32_t target) -> const Instruction* {
        if (target >= prototype.pc_to_instruction.size()) return nullptr;
        const std::size_t found = prototype.pc_to_instruction[target];
        return found == no_index ? nullptr : &prototype.instructions[found];
    };

    for (const auto& instruction : prototype.instructions) {
        context.check_cancelled();
        if (instruction.data_word) {
            continue;
        }
        std::optional<std::int64_t> target;
        switch (instruction.opcode) {
        case 3: // LOADB with skip
            if (instruction.c != 0) {
                target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.c;
            }
            break;
        case 23: case 24: case 25: case 26:
        case 27: case 28: case 29: case 30: case 31: case 32:
        case 56: case 57: case 58: case 59: case 61: case 76:
        case 77: case 78: case 79: case 80: case 88:
            target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.d;
            break;
        case 67:
            target = static_cast<std::int64_t>(instruction.pc) + 1 + instruction.e;
            break;
        default:
            break;
        }

        if (!target) {
            continue;
        }
        if (*target < 0 || *target >= static_cast<std::int64_t>(prototype.raw_code.size())) {
            context.warn(
                "luau.jump_target",
                "Control-flow target " + std::to_string(*target) + " is outside the function",
                0,
                prototype.id,
                instruction.pc
            );
        } else {
            const auto* destination = instruction_at(static_cast<std::uint32_t>(*target));
            if (!destination) {
                context.warn(
                    "luau.jump_into_aux",
                    "Control flow targets an AUX word instead of an instruction header",
                    0,
                    prototype.id,
                    instruction.pc
                );
            } else if (destination->data_word) {
                context.warn(
                    "luau.jump_into_capture",
                    "Control flow targets a CAPTURE descriptor",
                    0,
                    prototype.id,
                    instruction.pc
                );
            }
        }
    }
}

} // namespace

Module parse_luau(std::span<const std::uint8_t> bytes, ParseContext& context) {
    ByteReader reader(bytes, Endian::Little);
    Module module;
    module.vm = VmKind::Luau;
    module.opcode_key = context.options.luau_opcode_key;

    if (module.opcode_key == 0) {
        throw ParseError("luau.opcode_key", "Luau opcode key 0 maps every instruction to NOP", 0);
    }
    if ((module.opcode_key & 1U) == 0) {
        context.warn(
            "luau.noninvertible_key",
            "The Luau opcode key is even and is not invertible modulo 256; decoding may be ambiguous",
            0
        );
    }

    const auto version_offset = reader.offset();
    const auto version = reader.u8();
    module.bytecode_version = version;
    if (version == 0) {
        module.compiler_error = reader.string_bytes(reader.remaining());
        return module;
    }
    if (version < 3 || version > 9) {
        throw ParseError(
            "luau.version",
            "Unsupported Luau bytecode version " + std::to_string(version) +
                "; this rewrite supports stable serialized versions 3 through 9",
            version_offset
        );
    }

    if (version >= 4) {
        module.types_version = reader.u8();
        if (module.types_version > 3) {
            throw ParseError(
                "luau.types_version",
                "Unsupported Luau type-info version " + std::to_string(module.types_version),
                reader.offset() - 1
            );
        }
        if (module.types_version == 0) {
            context.warn(
                "luau.types_version_zero",
                "Type-info version 0 is nonstandard for bytecode version 4+, but is accepted for compatibility",
                reader.offset() - 1
            );
        }
    }

    const auto string_count = read_count(
        reader,
        context,
        context.options.limits.max_strings,
        "string-table entry"
    );
    module.string_table.reserve(string_count);
    for (std::size_t i = 0; i < string_count; ++i) {
        context.check_cancelled();
        const auto length_offset = reader.offset();
        const auto length = reader.usize_uleb(context.options.limits.max_string_bytes, "string length");
        context.count(length, length_offset, "string bytes");
        module.string_table.push_back(reader.string_bytes(length));
    }

    if (module.types_version == 3) {
        while (true) {
            context.check_cancelled();
            const auto index_offset = reader.offset();
            const auto userdata_index = reader.u8();
            if (userdata_index == 0) {
                break;
            }
            const auto name_id_offset = reader.offset();
            const auto name_id = reader.uleb128();
            (void)string_by_id(module, name_id, context, name_id_offset, "Userdata type name");
            if (userdata_index > 32) {
                context.warn(
                    "luau.userdata_type_index",
                    "Userdata type remapping index " + std::to_string(userdata_index) + " exceeds the stable tagged-userdata range",
                    index_offset
                );
            }
        }
    }

    const auto function_count = read_count(
        reader,
        context,
        context.options.limits.max_functions,
        "function"
    );
    if (function_count == 0) {
        throw ParseError("luau.no_functions", "Luau chunk contains no function prototypes", reader.offset());
    }
    module.functions.resize(function_count);

    for (std::size_t function_id = 0; function_id < function_count; ++function_id) {
        context.check_cancelled();
        auto& function = module.functions[function_id];
        function.id = function_id;
        function.max_stack_size = reader.u8();
        function.num_parameters = reader.u8();
        function.num_upvalues = reader.u8();
        function.vararg_flags = reader.u8();

        if (function.max_stack_size == 0) {
            context.warn(
                "luau.stack_size",
                "Function declares a zero-sized stack frame",
                reader.offset(),
                function_id
            );
        }
        if (function.num_parameters > function.max_stack_size) {
            context.warn(
                "luau.parameter_count",
                "Function parameter count exceeds its declared stack size",
                reader.offset(),
                function_id
            );
        }

        if (version >= 4) {
            function.flags = reader.u8();
            const auto type_info_size = read_count(
                reader,
                context,
                context.options.limits.max_string_bytes,
                "type-info byte"
            );
            const auto type_bytes = reader.bytes(type_info_size);
            function.type_info.assign(type_bytes.begin(), type_bytes.end());
        }

        const auto code_limit = std::min<std::size_t>(
            context.options.limits.max_instructions_per_function,
            std::numeric_limits<std::uint32_t>::max()
        );
        const auto code_count = read_count(
            reader,
            context,
            code_limit,
            "instruction word"
        );
        function.raw_code.reserve(code_count);
        constexpr std::size_t progress_interval = 1'000'000;
        if (code_count >= progress_interval)
            context.progress("reading Luau instruction words", 0, code_count);
        for (std::size_t i = 0; i < code_count; ++i) {
            context.check_cancelled();
            function.raw_code.push_back(reader.u32());
            if (code_count >= progress_interval &&
                ((i + 1) % progress_interval == 0 || i + 1 == code_count)) {
                context.progress("reading Luau instruction words", i + 1, code_count);
            }
        }

        const auto constant_count = read_count(
            reader,
            context,
            context.options.limits.max_constants_per_function,
            "constant"
        );
        function.constants.reserve(constant_count);
        for (std::size_t i = 0; i < constant_count; ++i) {
            context.check_cancelled();
            function.constants.push_back(parse_constant(reader, context, module, version, function_id));
        }

        const auto child_count = read_count(
            reader,
            context,
            context.options.limits.max_functions,
            "child function reference"
        );
        function.children.reserve(child_count);
        for (std::size_t i = 0; i < child_count; ++i) {
            context.check_cancelled();
            function.children.push_back(read_index_uleb(
                reader,
                context.options.limits.max_functions,
                "Child function index"
            ));
        }

        function.line_defined = read_u32_uleb(reader, "Function line number");
        const auto name_id_offset = reader.offset();
        const auto name_id = reader.uleb128();
        function.debug_name = string_by_id(module, name_id, context, name_id_offset, "Function debug name", function_id).value_or(std::string{});

        const auto has_line_info = reader.u8();
        if (has_line_info > 1) {
            context.warn(
                "luau.line_info_flag",
                "Line-info presence flag is not 0 or 1; treating it as present",
                reader.offset() - 1,
                function_id
            );
        }
        if (has_line_info != 0) {
            const auto line_gap_log2 = reader.u8();
            if (line_gap_log2 > 31) {
                throw ParseError("luau.line_gap", "Line-gap exponent is too large", reader.offset() - 1);
            }

            std::vector<std::uint8_t> relative(function.raw_code.size());
            std::uint8_t last_offset = 0;
            for (std::size_t i = 0; i < function.raw_code.size(); ++i) {
                context.check_cancelled();
                last_offset = static_cast<std::uint8_t>(last_offset + reader.u8());
                relative[i] = last_offset;
            }

            const auto interval_count = function.raw_code.empty()
                ? std::size_t{0}
                : ((function.raw_code.size() - 1) >> line_gap_log2) + 1;
            std::vector<std::int64_t> absolute(interval_count);
            std::int64_t last_line = 0;
            for (std::size_t i = 0; i < interval_count; ++i) {
                context.check_cancelled();
                const auto delta = static_cast<std::int64_t>(reader.i32());
                if ((delta > 0 && last_line > std::numeric_limits<std::int64_t>::max() - delta) ||
                    (delta < 0 && last_line < std::numeric_limits<std::int64_t>::min() - delta)) {
                    throw ParseError("luau.line_overflow", "Absolute line information overflows int64", reader.offset() - 4);
                }
                last_line += delta;
                absolute[i] = last_line;
            }

            function.line_info.resize(function.raw_code.size());
            bool warned_line_range = false;
            for (std::size_t i = 0; i < function.raw_code.size(); ++i) {
                context.check_cancelled();
                const auto interval = i >> line_gap_log2;
                const auto line = absolute[interval] + static_cast<std::int64_t>(relative[i]);
                if (line < 0 || line > static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max())) {
                    if (!warned_line_range) {
                        context.warn(
                            "luau.line_range",
                            "Decoded line information is outside the uint32 range; outlying values were clamped",
                            reader.offset(),
                            function_id
                        );
                        warned_line_range = true;
                    }
                    function.line_info[i] = line < 0 ? 0U : std::numeric_limits<std::uint32_t>::max();
                } else {
                    function.line_info[i] = static_cast<std::uint32_t>(line);
                }
            }
        }

        const auto has_debug_info = reader.u8();
        if (has_debug_info > 1) {
            context.warn(
                "luau.debug_info_flag",
                "Debug-info presence flag is not 0 or 1; treating it as present",
                reader.offset() - 1,
                function_id
            );
        }
        if (has_debug_info != 0) {
            const auto local_count = read_count(
                reader,
                context,
                context.options.limits.max_total_items,
                "debug local"
            );
            function.locals.reserve(local_count);
            for (std::size_t i = 0; i < local_count; ++i) {
                context.check_cancelled();
                DebugLocal local;
                const auto local_name_offset = reader.offset();
                const auto local_name_id = reader.uleb128();
                local.name = string_by_id(module, local_name_id, context, local_name_offset, "Debug local name", function_id).value_or(std::string{});
                local.start_pc = read_u32_uleb(reader, "Debug-local start PC");
                local.end_pc = read_u32_uleb(reader, "Debug-local end PC");
                local.reg = reader.u8();
                if (local.start_pc > local.end_pc) {
                    context.warn(
                        "luau.debug_local_range",
                        "Debug local starts after it ends",
                        reader.offset(),
                        function_id
                    );
                }
                if (local.end_pc > function.raw_code.size()) {
                    context.warn(
                        "luau.debug_local_pc",
                        "Debug-local range extends beyond the function code",
                        reader.offset(),
                        function_id
                    );
                }
                if (function.max_stack_size != 0 && local.reg >= function.max_stack_size) {
                    context.warn(
                        "luau.debug_local_register",
                        "Debug local references a register outside the declared stack frame",
                        reader.offset(),
                        function_id
                    );
                }
                function.locals.push_back(std::move(local));
            }

            const auto upvalue_name_count = read_count(
                reader,
                context,
                context.options.limits.max_total_items,
                "debug upvalue name"
            );
            function.upvalue_names.reserve(upvalue_name_count);
            for (std::size_t i = 0; i < upvalue_name_count; ++i) {
                context.check_cancelled();
                const auto upvalue_name_offset = reader.offset();
                const auto upvalue_name_id = reader.uleb128();
                function.upvalue_names.push_back(
                    string_by_id(module, upvalue_name_id, context, upvalue_name_offset, "Debug upvalue name", function_id).value_or(std::string{})
                );
            }
            if (upvalue_name_count != function.num_upvalues) {
                context.warn(
                    "luau.upvalue_name_count",
                    "Debug upvalue-name count does not match the function upvalue count",
                    reader.offset(),
                    function_id
                );
            }
        }
    }

    const auto main_offset = reader.offset();
    module.main_function = read_index_uleb(
        reader,
        context.options.limits.max_functions,
        "Main function index"
    );
    if (module.main_function >= module.functions.size()) {
        throw ParseError("luau.main_function", "Main function index is outside the prototype table", main_offset);
    }

    for (auto& function : module.functions) {
        context.check_cancelled();
        for (const auto child : function.children) {
            context.check_cancelled();
            if (child >= module.functions.size()) {
                context.warn(
                    "luau.child_index",
                    "Child function reference " + std::to_string(child) + " is outside the prototype table",
                    0,
                    function.id
                );
            }
        }
        for (const auto& constant : function.constants) {
            context.check_cancelled();
            if (constant.kind == Constant::Kind::Closure && constant.function_index >= module.functions.size()) {
                context.warn(
                    "luau.closure_constant",
                    "Closure constant references a function outside the prototype table",
                    0,
                    function.id
                );
            }
            if (constant.kind == Constant::Kind::Table) {
                for (const auto key : constant.table_keys) {
                    context.check_cancelled();
                    if (key >= function.constants.size()) {
                        context.warn(
                            "luau.table_constant_index",
                            "Table template references a constant outside the function constant table",
                            0,
                            function.id
                        );
                        break;
                    }
                }
            }
            if (constant.kind == Constant::Kind::TableWithConstants) {
                for (const auto& entry : constant.table_entries) {
                    context.check_cancelled();
                    const bool invalid_key = entry.key_constant >= function.constants.size();
                    const bool invalid_value = entry.value_constant >= 0 &&
                        static_cast<std::uint64_t>(entry.value_constant) >= function.constants.size();
                    if (invalid_key || invalid_value) {
                        context.warn(
                            "luau.prefilled_table_index",
                            "Pre-filled table entry references a constant outside the function constant table",
                            0,
                            function.id
                        );
                        break;
                    }
                }
            }
        }
    }

    // Decode only after every prototype is available, because closure capture counts depend on child metadata.
    for (auto& function : module.functions) {
        context.check_cancelled();
        decode_instructions(function, module, context);
    }

    if (!reader.empty()) {
        context.warn(
            "luau.trailing_bytes",
            "The Luau chunk has " + std::to_string(reader.remaining()) + " trailing byte(s)",
            reader.offset()
        );
    }

    return module;
}

} // namespace medal::detail
