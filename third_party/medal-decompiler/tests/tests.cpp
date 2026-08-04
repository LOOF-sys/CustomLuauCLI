#include <medal/decompiler.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

class ByteBuilder {
public:
    void u8(std::uint8_t value) { bytes_.push_back(value); }

    void fixed(std::uint64_t value, std::size_t width, bool little_endian = true) {
        for (std::size_t i = 0; i < width; ++i) {
            const auto byte_index = little_endian ? i : width - 1 - i;
            bytes_.push_back(static_cast<std::uint8_t>((value >> (byte_index * 8U)) & 0xffU));
        }
    }

    void u32(std::uint32_t value, bool little_endian = true) { fixed(value, 4, little_endian); }
    void i32(std::int32_t value, bool little_endian = true) {
        u32(std::bit_cast<std::uint32_t>(value), little_endian);
    }
    void f32(float value, bool little_endian = true) {
        u32(std::bit_cast<std::uint32_t>(value), little_endian);
    }
    void f64(double value, bool little_endian = true) {
        fixed(std::bit_cast<std::uint64_t>(value), 8, little_endian);
    }

    void uleb(std::uint64_t value) {
        do {
            auto byte = static_cast<std::uint8_t>(value & 0x7fU);
            value >>= 7U;
            if (value != 0) byte = static_cast<std::uint8_t>(byte | 0x80U);
            u8(byte);
        } while (value != 0);
    }

    void text(std::string_view value) {
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }

    void append(const std::vector<std::uint8_t>& value) {
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }

    [[nodiscard]] std::vector<std::uint8_t> take() && { return std::move(bytes_); }

private:
    std::vector<std::uint8_t> bytes_;
};

struct Lua51Config {
    bool little_endian{true};
    std::uint8_t int_width{4};
    std::uint8_t size_t_width{4};
    std::uint8_t number_width{8};
    bool integral_numbers{};
};

struct Lua51Constant {
    enum class Kind { Nil, Boolean, Number, Integer, String };
    Kind kind{Kind::Nil};
    bool boolean{};
    double number{};
    std::int64_t integer{};
    std::string string;

    static Lua51Constant number_value(double value) {
        Lua51Constant result;
        result.kind = Kind::Number;
        result.number = value;
        return result;
    }
    static Lua51Constant integer_value(std::int64_t value) {
        Lua51Constant result;
        result.kind = Kind::Integer;
        result.integer = value;
        return result;
    }
    static Lua51Constant string_value(std::string value) {
        Lua51Constant result;
        result.kind = Kind::String;
        result.string = std::move(value);
        return result;
    }
};

struct Lua51Local {
    std::string name;
    std::uint32_t start_pc{};
    std::uint32_t end_pc{};
};

struct Lua51Prototype {
    std::string source;
    std::uint8_t upvalues{};
    std::uint8_t parameters{};
    std::uint8_t vararg{};
    std::uint8_t stack{2};
    std::vector<std::uint32_t> code;
    std::vector<Lua51Constant> constants;
    std::vector<Lua51Prototype> children;
    std::vector<std::uint32_t> lines;
    std::vector<Lua51Local> locals;
    std::vector<std::string> upvalue_names;
};

void lua_fixed(ByteBuilder& builder, std::uint64_t value, std::uint8_t width, const Lua51Config& config) {
    builder.fixed(value, width, config.little_endian);
}

void lua_count(ByteBuilder& builder, std::size_t value, const Lua51Config& config) {
    lua_fixed(builder, static_cast<std::uint64_t>(value), config.int_width, config);
}

void lua_string(ByteBuilder& builder, const std::string* value, const Lua51Config& config) {
    if (!value) {
        lua_fixed(builder, 0, config.size_t_width, config);
        return;
    }
    lua_fixed(builder, static_cast<std::uint64_t>(value->size() + 1), config.size_t_width, config);
    builder.text(*value);
    builder.u8(0);
}

void append_lua51_prototype(ByteBuilder& builder, const Lua51Prototype& prototype, const Lua51Config& config) {
    lua_string(builder, prototype.source.empty() ? nullptr : &prototype.source, config);
    lua_fixed(builder, 0, config.int_width, config);
    lua_fixed(builder, 0, config.int_width, config);
    builder.u8(prototype.upvalues);
    builder.u8(prototype.parameters);
    builder.u8(prototype.vararg);
    builder.u8(prototype.stack);

    lua_count(builder, prototype.code.size(), config);
    for (const auto word : prototype.code) builder.u32(word, config.little_endian);

    lua_count(builder, prototype.constants.size(), config);
    for (const auto& constant : prototype.constants) {
        switch (constant.kind) {
        case Lua51Constant::Kind::Nil:
            builder.u8(0);
            break;
        case Lua51Constant::Kind::Boolean:
            builder.u8(1);
            builder.u8(constant.boolean ? 1 : 0);
            break;
        case Lua51Constant::Kind::Number:
            builder.u8(3);
            if (config.integral_numbers) {
                const auto integer = static_cast<std::int64_t>(constant.number);
                lua_fixed(builder, std::bit_cast<std::uint64_t>(integer), config.number_width, config);
            } else if (config.number_width == 4) {
                builder.f32(static_cast<float>(constant.number), config.little_endian);
            } else {
                builder.f64(constant.number, config.little_endian);
            }
            break;
        case Lua51Constant::Kind::Integer:
            builder.u8(3);
            if (config.integral_numbers) {
                lua_fixed(
                    builder,
                    std::bit_cast<std::uint64_t>(constant.integer),
                    config.number_width,
                    config
                );
            } else if (config.number_width == 4) {
                builder.f32(static_cast<float>(constant.integer), config.little_endian);
            } else {
                builder.f64(static_cast<double>(constant.integer), config.little_endian);
            }
            break;
        case Lua51Constant::Kind::String:
            builder.u8(4);
            lua_string(builder, &constant.string, config);
            break;
        }
    }

    lua_count(builder, prototype.children.size(), config);
    for (const auto& child : prototype.children) append_lua51_prototype(builder, child, config);

    lua_count(builder, prototype.lines.size(), config);
    for (const auto line : prototype.lines) lua_fixed(builder, line, config.int_width, config);

    lua_count(builder, prototype.locals.size(), config);
    for (const auto& local : prototype.locals) {
        lua_string(builder, &local.name, config);
        lua_fixed(builder, local.start_pc, config.int_width, config);
        lua_fixed(builder, local.end_pc, config.int_width, config);
    }

    lua_count(builder, prototype.upvalue_names.size(), config);
    for (const auto& name : prototype.upvalue_names) lua_string(builder, &name, config);
}

[[nodiscard]] std::vector<std::uint8_t> make_lua51_chunk(
    const Lua51Prototype& prototype,
    const Lua51Config& config = {}
) {
    ByteBuilder builder;
    builder.u8(0x1b);
    builder.text("Lua");
    builder.u8(0x51);
    builder.u8(0);
    builder.u8(config.little_endian ? 1 : 0);
    builder.u8(config.int_width);
    builder.u8(config.size_t_width);
    builder.u8(4);
    builder.u8(config.number_width);
    builder.u8(config.integral_numbers ? 1 : 0);
    append_lua51_prototype(builder, prototype, config);
    return std::move(builder).take();
}

[[nodiscard]] std::uint32_t lua51_abc(std::uint32_t opcode, std::uint32_t a, std::uint32_t b, std::uint32_t c) {
    return opcode | (a << 6U) | (c << 14U) | (b << 23U);
}

[[nodiscard]] std::uint32_t lua51_abx(std::uint32_t opcode, std::uint32_t a, std::uint32_t bx) {
    return opcode | (a << 6U) | (bx << 14U);
}

[[nodiscard]] std::uint32_t lua51_asbx(std::uint32_t opcode, std::uint32_t a, std::int32_t sbx) {
    return lua51_abx(opcode, a, static_cast<std::uint32_t>(sbx + 131071));
}

struct LuauLocal {
    std::uint64_t name_id{};
    std::uint64_t start_pc{};
    std::uint64_t end_pc{};
    std::uint8_t reg{};
};

struct LuauConstant {
    enum class Kind { Nil, Boolean, Number, String, Import, Table, Closure, Vector, TableWithConstants, Integer, VectorDouble };
    Kind kind{Kind::Nil};
    bool boolean{};
    double number{};
    std::uint64_t string_id{};
    std::uint32_t import_id{};
    std::vector<std::uint64_t> table_keys;
    std::uint64_t closure_id{};
    std::array<float, 4> vector{};
    std::array<double, 4> vector_double{};
    std::vector<std::pair<std::uint64_t, std::int32_t>> table_entries;
    std::int64_t integer{};

    static LuauConstant number_value(double value) {
        LuauConstant result;
        result.kind = Kind::Number;
        result.number = value;
        return result;
    }
    static LuauConstant integer_value(std::int64_t value) {
        LuauConstant result;
        result.kind = Kind::Integer;
        result.integer = value;
        return result;
    }
    static LuauConstant string_value(std::uint64_t id) {
        LuauConstant result;
        result.kind = Kind::String;
        result.string_id = id;
        return result;
    }
};

struct LuauPrototype {
    std::uint8_t stack{1};
    std::uint8_t parameters{};
    std::uint8_t upvalues{};
    std::uint8_t vararg{};
    std::uint8_t flags{};
    std::vector<std::uint8_t> type_info;
    std::vector<std::uint32_t> code;
    std::vector<LuauConstant> constants;
    std::vector<std::uint64_t> children;
    std::uint64_t line_defined{};
    std::uint64_t debug_name_id{};
    std::vector<LuauLocal> locals;
    std::vector<std::uint64_t> upvalue_name_ids;
};

struct LuauChunk {
    std::uint8_t version{6};
    std::uint8_t types_version{1};
    std::vector<std::string> strings;
    std::vector<LuauPrototype> functions;
    std::uint64_t main{};
};

void append_luau_constant(ByteBuilder& builder, const LuauConstant& constant) {
    switch (constant.kind) {
    case LuauConstant::Kind::Nil:
        builder.u8(0);
        break;
    case LuauConstant::Kind::Boolean:
        builder.u8(1);
        builder.u8(constant.boolean ? 1 : 0);
        break;
    case LuauConstant::Kind::Number:
        builder.u8(2);
        builder.f64(constant.number);
        break;
    case LuauConstant::Kind::String:
        builder.u8(3);
        builder.uleb(constant.string_id);
        break;
    case LuauConstant::Kind::Import:
        builder.u8(4);
        builder.u32(constant.import_id);
        break;
    case LuauConstant::Kind::Table:
        builder.u8(5);
        builder.uleb(constant.table_keys.size());
        for (const auto key : constant.table_keys) builder.uleb(key);
        break;
    case LuauConstant::Kind::Closure:
        builder.u8(6);
        builder.uleb(constant.closure_id);
        break;
    case LuauConstant::Kind::Vector:
        builder.u8(7);
        for (const auto value : constant.vector) builder.f32(value);
        break;
    case LuauConstant::Kind::TableWithConstants:
        builder.u8(8);
        builder.uleb(constant.table_entries.size());
        for (const auto& [key, value] : constant.table_entries) {
            builder.uleb(key);
            builder.i32(value);
        }
        break;
    case LuauConstant::Kind::Integer: {
        builder.u8(9);
        const bool negative = constant.integer < 0;
        builder.u8(negative ? 1 : 0);
        std::uint64_t magnitude{};
        if (constant.integer == std::numeric_limits<std::int64_t>::min()) {
            magnitude = std::uint64_t{1} << 63U;
        } else if (negative) {
            magnitude = static_cast<std::uint64_t>(-constant.integer);
        } else {
            magnitude = static_cast<std::uint64_t>(constant.integer);
        }
        builder.uleb(magnitude);
        break;
    }
    case LuauConstant::Kind::VectorDouble:
        builder.u8(11);
        for (const auto value : constant.vector_double) builder.f64(value);
        break;
    }
}

[[nodiscard]] std::vector<std::uint8_t> make_luau_chunk(const LuauChunk& chunk) {
    ByteBuilder builder;
    builder.u8(chunk.version);
    if (chunk.version >= 4) builder.u8(chunk.types_version);

    builder.uleb(chunk.strings.size());
    for (const auto& value : chunk.strings) {
        builder.uleb(value.size());
        builder.text(value);
    }
    if (chunk.version >= 4 && chunk.types_version == 3) {
        builder.u8(0); // userdata type remapping terminator
    }

    builder.uleb(chunk.functions.size());
    for (const auto& function : chunk.functions) {
        builder.u8(function.stack);
        builder.u8(function.parameters);
        builder.u8(function.upvalues);
        builder.u8(function.vararg);
        if (chunk.version >= 4) {
            builder.u8(function.flags);
            builder.uleb(function.type_info.size());
            for (const auto byte : function.type_info) builder.u8(byte);
        }

        builder.uleb(function.code.size());
        for (const auto word : function.code) builder.u32(word);

        builder.uleb(function.constants.size());
        for (const auto& constant : function.constants) append_luau_constant(builder, constant);

        builder.uleb(function.children.size());
        for (const auto child : function.children) builder.uleb(child);
        builder.uleb(function.line_defined);
        builder.uleb(function.debug_name_id);
        builder.u8(0); // line info absent

        const bool has_debug = !function.locals.empty() || !function.upvalue_name_ids.empty();
        builder.u8(has_debug ? 1 : 0);
        if (has_debug) {
            builder.uleb(function.locals.size());
            for (const auto& local : function.locals) {
                builder.uleb(local.name_id);
                builder.uleb(local.start_pc);
                builder.uleb(local.end_pc);
                builder.u8(local.reg);
            }
            builder.uleb(function.upvalue_name_ids.size());
            for (const auto id : function.upvalue_name_ids) builder.uleb(id);
        }
    }
    builder.uleb(chunk.main);
    return std::move(builder).take();
}

[[nodiscard]] std::uint8_t modular_inverse(std::uint8_t value) {
    for (unsigned candidate = 1; candidate < 256; candidate += 2) {
        if (((candidate * static_cast<unsigned>(value)) & 0xffU) == 1U) {
            return static_cast<std::uint8_t>(candidate);
        }
    }
    return 0;
}

[[nodiscard]] std::uint8_t encoded_opcode(std::uint8_t opcode, std::uint8_t key) {
    const auto inverse = modular_inverse(key);
    return static_cast<std::uint8_t>(static_cast<unsigned>(opcode) * inverse);
}

[[nodiscard]] std::uint32_t luau_abc(
    std::uint8_t opcode,
    std::uint8_t a,
    std::uint8_t b,
    std::uint8_t c,
    std::uint8_t key = 1
) {
    return static_cast<std::uint32_t>(encoded_opcode(opcode, key)) |
        (static_cast<std::uint32_t>(a) << 8U) |
        (static_cast<std::uint32_t>(b) << 16U) |
        (static_cast<std::uint32_t>(c) << 24U);
}

[[nodiscard]] std::uint32_t luau_ad(
    std::uint8_t opcode,
    std::uint8_t a,
    std::int16_t d,
    std::uint8_t key = 1
) {
    return static_cast<std::uint32_t>(encoded_opcode(opcode, key)) |
        (static_cast<std::uint32_t>(a) << 8U) |
        (static_cast<std::uint32_t>(std::bit_cast<std::uint16_t>(d)) << 16U);
}

class TestSuite {
public:
    void expect(bool condition, std::string_view message) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << message << '\n';
        }
    }

    void contains(std::string_view value, std::string_view needle, std::string_view message) {
        expect(value.find(needle) != std::string_view::npos, message);
    }

    void excludes(std::string_view value, std::string_view needle, std::string_view message) {
        expect(value.find(needle) == std::string_view::npos, message);
    }

    [[nodiscard]] int finish() const {
        if (failures_ == 0) {
            std::cout << "PASS: " << checks_ << " checks\n";
            return 0;
        }
        std::cerr << "FAILED: " << failures_ << " of " << checks_ << " checks\n";
        return 1;
    }

private:
    std::size_t checks_{};
    std::size_t failures_{};
};

[[nodiscard]] bool has_diagnostic(const medal::DecompileResult& result, std::string_view code) {
    return std::any_of(result.diagnostics.begin(), result.diagnostics.end(), [&](const auto& diagnostic) {
        return diagnostic.code == code;
    });
}

[[nodiscard]] std::size_t occurrences(std::string_view value, std::string_view needle) {
    if (needle.empty()) return 0;
    std::size_t count = 0;
    std::size_t offset = 0;
    while ((offset = value.find(needle, offset)) != std::string_view::npos) {
        ++count;
        offset += needle.size();
    }
    return count;
}

[[nodiscard]] Lua51Prototype lua51_return_number(double value) {
    Lua51Prototype prototype;
    prototype.stack = 1;
    prototype.code = {
        lua51_abx(1, 0, 0),
        lua51_abc(30, 0, 2, 0),
    };
    prototype.constants.push_back(Lua51Constant::number_value(value));
    return prototype;
}

[[nodiscard]] LuauChunk luau_return_number(std::uint8_t version, std::int16_t value, std::uint8_t key = 1) {
    LuauPrototype prototype;
    prototype.stack = 1;
    prototype.code = {
        luau_ad(4, 0, value, key),
        luau_abc(22, 0, 2, 0, key),
    };
    LuauChunk chunk;
    chunk.version = version;
    chunk.types_version = version >= 4 ? 1 : 0;
    chunk.functions.push_back(std::move(prototype));
    return chunk;
}

void test_lua51_basic(TestSuite& tests) {
    const auto bytes = make_lua51_chunk(lua51_return_number(42.0));
    medal::DecompileOptions options;
    options.output_mode = medal::OutputMode::Both;
    const auto result = medal::decompile(bytes, options);
    tests.expect(result.success, "Lua 5.1 little-endian chunk succeeds");
    tests.expect(result.detected_format == medal::BytecodeFormat::Lua51, "Lua 5.1 is auto-detected");
    tests.contains(result.source, "v0 = 42", "Lua 5.1 constant value is emitted");
    tests.contains(result.disassembly, "LOADK", "Lua 5.1 disassembly includes LOADK");
    tests.contains(result.disassembly, "RETURN", "Lua 5.1 disassembly includes RETURN");
}

void test_lua51_portable_header(TestSuite& tests) {
    Lua51Config config;
    config.little_endian = false;
    config.int_width = 8;
    config.size_t_width = 8;
    config.number_width = 4;
    const auto result = medal::decompile(make_lua51_chunk(lua51_return_number(7.5), config));
    tests.expect(result.success, "big-endian Lua 5.1 chunk with 64-bit counts and float numbers succeeds");
    tests.contains(result.source, "v0 = 7.5", "non-default Lua number layout is decoded");
    tests.expect(has_diagnostic(result, "lua51.portable_header"), "portable Lua header path is reported");
}

void test_lua51_integral_number_precision(TestSuite& tests) {
    constexpr std::int64_t exact_value = 9'007'199'254'740'993LL; // 2^53 + 1

    Lua51Config config;
    config.number_width = 8;
    config.integral_numbers = true;

    auto prototype = lua51_return_number(0.0);
    prototype.constants.clear();
    prototype.constants.push_back(Lua51Constant::integer_value(exact_value));

    const auto result = medal::decompile(make_lua51_chunk(prototype, config));
    tests.expect(result.success, "integral Lua 5.1 lua_Number chunks parse");
    tests.contains(
        result.source,
        "9007199254740993",
        "64-bit integral Lua constants are not rounded through double"
    );
}

void test_lua51_maximum_capture_width(TestSuite& tests) {
    Lua51Prototype child;
    child.upvalues = 255;
    child.stack = 1;
    child.code = {lua51_abc(30, 0, 1, 0)};

    Lua51Prototype parent;
    parent.stack = 1;
    parent.children.push_back(std::move(child));
    parent.code.push_back(lua51_abx(36, 0, 0));
    for (std::size_t capture = 0; capture < 255; ++capture) {
        parent.code.push_back(lua51_abc(0, 0, 0, 0));
    }
    parent.code.push_back(lua51_abc(30, 0, 2, 0));

    const auto result = medal::decompile(make_lua51_chunk(parent));
    tests.expect(result.success, "Lua 5.1 closure with 255 capture descriptors parses");
    tests.excludes(
        result.source,
        "unsupported Lua 5.1 opcode",
        "capture descriptors are not emitted as ordinary instructions"
    );
}

void test_lua51_debug_and_strings(TestSuite& tests) {
    auto prototype = lua51_return_number(0.0);
    prototype.constants.clear();
    prototype.constants.push_back(Lua51Constant::string_value(std::string("A\x01" "2", 3)));
    prototype.locals.push_back(Lua51Local{"answer", 0, 2});
    const auto result = medal::decompile(make_lua51_chunk(prototype));
    tests.expect(result.success, "Lua 5.1 debug locals and arbitrary string bytes parse");
    tests.contains(result.source, "local answer", "Lua 5.1 debug local name is preserved");
    tests.contains(result.source, "return answer", "debug-named register is used by RETURN");
    tests.contains(result.source, "\"A\\0012\"", "Lua 5.1-compatible three-digit string escape is emitted");
    tests.excludes(result.source, "\\x01", "Lua 5.1-incompatible hexadecimal escapes are not emitted");
}

void test_lua51_setlist_extra(TestSuite& tests) {
    Lua51Prototype prototype;
    prototype.stack = 2;
    prototype.code = {
        lua51_abc(10, 0, 0, 0),
        lua51_abx(1, 1, 0),
        lua51_abc(34, 0, 1, 0),
        2,
        lua51_abc(30, 0, 2, 0),
    };
    prototype.constants.push_back(Lua51Constant::number_value(99));

    medal::DecompileOptions options;
    options.output_mode = medal::OutputMode::Both;
    const auto result = medal::decompile(make_lua51_chunk(prototype), options);
    tests.expect(result.success, "Lua 5.1 SETLIST C=0 extended word succeeds");
    tests.contains(result.source, "v0[51] = v1", "SETLIST extended block index is applied");
    tests.contains(result.disassembly, "extra=0x2", "SETLIST extra word appears in disassembly");
}

void test_skip_instruction_side_effects(TestSuite& tests) {
    Lua51Prototype lua;
    lua.stack = 1;
    lua.code = {
        lua51_abc(2, 0, 1, 1), // LOADBOOL R0 true; skip next
        lua51_abc(2, 0, 0, 0), // unreachable false assignment
        lua51_abc(30, 0, 2, 0),
    };

    const auto lua_result = medal::decompile(make_lua51_chunk(lua));
    tests.expect(lua_result.success, "Lua 5.1 skip-form LOADBOOL decompiles");
    tests.contains(lua_result.source, "v0 = true", "structured LOADBOOL preserves its assignment before skipping");
    tests.excludes(lua_result.source, "v0 = false", "structured LOADBOOL omits the skipped instruction");

    medal::DecompileOptions lua_fallback_options;
    lua_fallback_options.prefer_structured_control_flow = false;
    const auto lua_fallback = medal::decompile(make_lua51_chunk(lua), lua_fallback_options);
    tests.expect(lua_fallback.success, "Lua 5.1 LOADBOOL state-machine fallback decompiles");
    tests.expect(
        occurrences(lua_fallback.source, "v0 = true") == 1,
        "state-machine LOADBOOL applies its side effect exactly once"
    );

    LuauPrototype luau_function;
    luau_function.stack = 1;
    luau_function.code = {
        luau_abc(3, 0, 1, 1), // LOADB R0 true; skip one word
        luau_abc(3, 0, 0, 0), // unreachable false assignment
        luau_abc(22, 0, 2, 0),
    };
    LuauChunk luau_chunk;
    luau_chunk.version = 9;
    luau_chunk.types_version = 1;
    luau_chunk.functions.push_back(std::move(luau_function));

    const auto luau_result = medal::decompile(make_luau_chunk(luau_chunk));
    tests.expect(luau_result.success, "Luau skip-form LOADB decompiles");
    tests.contains(luau_result.source, "v0 = true", "structured LOADB preserves its assignment before skipping");
    tests.excludes(luau_result.source, "v0 = false", "structured LOADB omits the skipped instruction");
}

void test_generic_iterator_fallback_results(TestSuite& tests) {
    Lua51Prototype lua;
    lua.stack = 5;
    lua.code = {
        lua51_abc(33, 0, 0, 2), // TFORLOOP with two iterator results
        lua51_asbx(22, 0, -2),
        lua51_abc(30, 0, 1, 0),
    };
    medal::DecompileOptions fallback;
    fallback.prefer_structured_control_flow = false;
    const auto lua_result = medal::decompile(make_lua51_chunk(lua), fallback);
    tests.expect(lua_result.success, "Lua 5.1 generic iterator state machine decompiles");
    tests.contains(
        lua_result.source,
        "v3, v4 = v0(v1, v2)",
        "Lua 5.1 fallback preserves all TFORLOOP iterator results"
    );

    LuauPrototype luau_function;
    luau_function.stack = 5;
    luau_function.code = {
        luau_ad(58, 0, 2), // FORGLOOP; AUX low byte is result count
        2,
        luau_abc(22, 0, 1, 0),
    };
    LuauChunk luau_chunk;
    luau_chunk.version = 9;
    luau_chunk.types_version = 1;
    luau_chunk.functions.push_back(std::move(luau_function));
    const auto luau_result = medal::decompile(make_luau_chunk(luau_chunk), fallback);
    tests.expect(luau_result.success, "Luau generic iterator state machine decompiles");
    tests.contains(
        luau_result.source,
        "v3, v4 = v0(v1, v2)",
        "Luau fallback preserves all FORGLOOP iterator results"
    );

    LuauPrototype malformed_function;
    malformed_function.stack = 4;
    malformed_function.code = {
        luau_ad(58, 0, 2),
        0, // malformed zero-result AUX
        luau_abc(22, 0, 1, 0),
    };
    LuauChunk malformed_chunk;
    malformed_chunk.version = 9;
    malformed_chunk.types_version = 1;
    malformed_chunk.functions.push_back(std::move(malformed_function));
    const auto malformed_result = medal::decompile(make_luau_chunk(malformed_chunk), fallback);
    tests.expect(malformed_result.success, "zero-result FORGLOOP is recovered in non-strict mode");
    tests.expect(
        has_diagnostic(malformed_result, "luau.forgloop_result_count"),
        "zero-result FORGLOOP reports a stable diagnostic"
    );
    tests.contains(
        malformed_result.source,
        "v3 = v0(v1, v2)",
        "zero-result FORGLOOP recovery still emits syntactically valid assignment"
    );
}

void test_luau_table_templates_do_not_invent_values(TestSuite& tests) {
    LuauConstant key = LuauConstant::string_value(1);
    LuauConstant shape;
    shape.kind = LuauConstant::Kind::Table;
    shape.table_keys = {0};

    LuauPrototype shape_function;
    shape_function.stack = 1;
    shape_function.constants = {key, shape};
    shape_function.code = {
        luau_ad(54, 0, 1),
        luau_abc(22, 0, 2, 0),
    };
    LuauChunk shape_chunk;
    shape_chunk.version = 9;
    shape_chunk.types_version = 1;
    shape_chunk.strings = {"field"};
    shape_chunk.functions.push_back(std::move(shape_function));

    const auto shaped = medal::decompile(make_luau_chunk(shape_chunk));
    tests.expect(shaped.success, "Luau shape-only table template decompiles");
    tests.contains(
        shaped.source,
        "v0 = {}",
        "shape-only table template does not invent a field value"
    );
    tests.excludes(shaped.source, "[\"field\"] = false", "table allocation shape is not exposed as a false value");
    tests.excludes(shaped.source, "[\"field\"] = 0", "table allocation shape does not invent a numeric value");

    LuauConstant value = LuauConstant::number_value(7);
    LuauConstant prefilled;
    prefilled.kind = LuauConstant::Kind::TableWithConstants;
    prefilled.table_entries = {{0, -1}, {2, 1}};
    LuauConstant second_key = LuauConstant::string_value(2);

    LuauPrototype prefilled_function;
    prefilled_function.stack = 1;
    prefilled_function.constants = {key, value, second_key, prefilled};
    prefilled_function.code = {
        luau_ad(54, 0, 3),
        luau_abc(22, 0, 2, 0),
    };
    LuauChunk prefilled_chunk;
    prefilled_chunk.version = 9;
    prefilled_chunk.types_version = 1;
    prefilled_chunk.strings = {"shapeOnly", "answer"};
    prefilled_chunk.functions.push_back(std::move(prefilled_function));

    const auto filled = medal::decompile(make_luau_chunk(prefilled_chunk));
    tests.expect(filled.success, "Luau prefilled table template decompiles");
    tests.contains(filled.source, "[\"answer\"] = 7", "genuinely prefilled table value is preserved");
    tests.excludes(filled.source, "[\"shapeOnly\"]", "prefilled template omits its shape-only key");
}

void test_luau_complete_execution_stream(TestSuite& tests) {
    LuauPrototype function;
    function.stack = 1;
    function.code = {
        luau_ad(4, 0, 42),
        luau_abc(22, 0, 2, 0),
    };
    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.functions.push_back(std::move(function));
    const auto bytecode = make_luau_chunk(chunk);

    const std::vector<medal::ExecutionStreamInstruction> records{
        {7, 0, 0},
        {7, 0, 0},
        {7, 0, 1},
    };
    medal::DecompileOptions options;
    options.runtime_symbolization_annotations.push_back({
        1,
        "STRING_CONCAT_SYMBOLIZATION CONCAT I2 arg1=R0 value=\"string:\\\"left\\\"\"",
    });
    const auto result = medal::decompile_luau_execution_stream(bytecode, records, options);
    tests.expect(result.success, "complete Luau execution stream decompiles");
    tests.expect(
        occurrences(result.source, "__frames[7].v0 = 42") == 2,
        "complete stream retains repeated executions of the same PC"
    );
    tests.contains(
        result.source,
        "--[[return]] -- values: __frames[7].v0",
        "complete stream neutralizes a value return without dropping its expression"
    );
    tests.contains(
        result.source,
        "-- symbolize: STRING_CONCAT_SYMBOLIZATION CONCAT I2 arg1=R0 value=\"string:\\\"left\\\"\"",
        "complete stream interleaves direct symbolization comments"
    );
    tests.excludes(result.source, "__decompiled_slice_", "complete stream has no segmented slice helpers");
    tests.excludes(result.source, "-- sequence", "complete stream omits per-instruction observation comments");
}

void test_luau_readable_literals(TestSuite& tests) {
    LuauPrototype function;
    function.stack = 3;
    function.constants = {
        LuauConstant::number_value(0.05),
        LuauConstant::number_value(0.95),
        LuauConstant::string_value(1),
    };
    function.code = {
        luau_ad(5, 0, 0),
        luau_ad(5, 1, 1),
        luau_ad(5, 2, 2),
        luau_abc(22, 2, 2, 0),
    };
    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.strings = {std::string("CPU ") + "\xe2\x80\x94" + " nominal; PI " + "\xe2\x89\x88"};
    chunk.functions.push_back(std::move(function));

    const auto result = medal::decompile(make_luau_chunk(chunk));
    tests.expect(result.success, "Luau readable literal chunk decompiles");
    tests.contains(result.source, "v0 = 0.05", "shortest round-trip decimal is used for 0.05");
    tests.contains(result.source, "v1 = 0.95", "shortest round-trip decimal is used for 0.95");
    tests.excludes(result.source, "0.050000000000000003", "source literals avoid max_digits10 noise");
    tests.excludes(result.source, "0.94999999999999996", "source literals avoid max_digits10 noise");
    tests.contains(result.source, std::string("CPU ") + "\xe2\x80\x94" + " nominal; PI " + "\xe2\x89\x88",
        "valid UTF-8 remains readable instead of decimal byte escapes");
    tests.excludes(result.source, "\\226\\128\\148", "UTF-8 em dash is not byte-escaped");
}

void test_luau_while_condition_prelude(TestSuite& tests) {
    LuauPrototype function;
    function.stack = 2;
    function.code = {
        luau_abc(3, 0, 1, 0), // condition prelude: R0 = true
        luau_ad(26, 0, 2),    // JUMPIFNOT R0 -> pc4
        luau_ad(4, 1, 7),     // body
        luau_ad(24, 0, -4),   // JUMPBACK -> pc0, before the condition prelude
        luau_abc(22, 0, 1, 0),
    };
    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.functions.push_back(std::move(function));

    const auto bytecode = make_luau_chunk(chunk);
    const auto result = medal::decompile(bytecode);
    tests.expect(result.success, "Luau while loop with condition prelude decompiles");
    tests.contains(result.source, "while true do", "condition prelude is retained inside a structured loop");
    tests.contains(result.source, "v0 = true", "condition setup executes on every iteration");
    tests.contains(result.source, "if not (v0) then", "structured loop exits on the computed condition");
    tests.contains(result.source, "v1 = 7", "structured loop body is preserved");
    tests.excludes(result.source, "local __pc", "condition-prelude while loop does not force state-machine fallback");
}

void test_luau_numeric_loop_register_mapping(TestSuite& tests) {
    LuauPrototype function;
    function.stack = 4;
    function.code = {
        luau_ad(4, 0, 3),      // limit
        luau_ad(4, 1, 1),      // step
        luau_ad(4, 2, 1),      // initial/internal index
        luau_ad(56, 0, 2),     // FORNPREP, exit at pc 6
        luau_abc(0, 0, 0, 0), // body
        luau_ad(57, 0, -2),    // FORNLOOP, back to pc 4
        luau_abc(22, 0, 1, 0),
    };
    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.functions.push_back(std::move(function));

    const auto result = medal::decompile(make_luau_chunk(chunk));
    tests.expect(result.success, "Luau numeric loop decompiles");
    tests.contains(
        result.source,
        "for v2 = v2, v0, v1 do",
        "Luau numeric loops expose A+2 as the visible loop index"
    );
    tests.excludes(
        result.source,
        "for v3 =",
        "Luau numeric loops do not invent the non-existent A+3 index"
    );

    // Match the register layout that exposed computeStats: a table parameter
    // is indexed by the visible loop variable.  The body must use A+2, not the
    // old off-by-one A+3 register.
    LuauPrototype indexed_function;
    indexed_function.stack = 5;
    indexed_function.parameters = 1;
    indexed_function.code = {
        luau_ad(4, 1, 3),
        luau_ad(4, 2, 1),
        luau_ad(4, 3, 1),
        luau_ad(56, 1, 2),
        luau_abc(13, 4, 0, 3), // R4 = arg1[R3]
        luau_ad(57, 1, -2),
        luau_abc(22, 0, 1, 0),
    };
    LuauChunk indexed_chunk;
    indexed_chunk.version = 9;
    indexed_chunk.types_version = 1;
    indexed_chunk.functions.push_back(std::move(indexed_function));
    const auto indexed = medal::decompile(make_luau_chunk(indexed_chunk));
    tests.expect(indexed.success, "Luau numeric loop table indexing decompiles");
    tests.contains(indexed.source, "for v3 = v3, v1, v2 do", "numeric loop exposes R3 as its index");
    tests.contains(indexed.source, "v4 = arg1[v3]", "numeric loop body indexes with the changing loop variable");
    tests.excludes(indexed.source, "arg1[v4]", "numeric loop body does not index with its destination register");

    // In a state-machine fallback, the debug-local name starts at the loop
    // body while FORNPREP still refers to the physical register name.  The
    // handoff must be explicit or the first iteration observes nil.
    LuauPrototype fallback_function;
    fallback_function.stack = 4;
    fallback_function.code = {
        luau_ad(4, 0, 3),
        luau_ad(4, 1, 1),
        luau_ad(4, 2, 1),
        luau_ad(56, 0, 2),
        luau_abc(6, 3, 2, 0), // body reads the visible loop index
        luau_ad(57, 0, -2),
        luau_abc(22, 0, 1, 0),
    };
    fallback_function.locals.push_back(LuauLocal{1, 4, 5, 2});
    LuauChunk fallback_chunk;
    fallback_chunk.version = 9;
    fallback_chunk.types_version = 1;
    fallback_chunk.strings = {"i"};
    fallback_chunk.functions.push_back(std::move(fallback_function));
    medal::DecompileOptions fallback_options;
    fallback_options.prefer_structured_control_flow = false;
    const auto fallback = medal::decompile(make_luau_chunk(fallback_chunk), fallback_options);
    tests.expect(fallback.success, "Luau numeric loop state-machine fallback decompiles");
    tests.contains(
        fallback.source,
        "v3 = v2",
        "state-machine numeric loop reads the stable physical index register"
    );
    tests.excludes(
        fallback.source,
        "i =",
        "state-machine numeric loop does not split one VM register across lexical aliases"
    );
}

void test_luau_boolean_materialization(TestSuite& tests) {
    LuauPrototype function;
    function.stack = 2;
    function.parameters = 1;
    function.code = {
        luau_ad(25, 0, 1),       // if R0 then pc2 else pc1
        luau_abc(3, 1, 0, 1),   // R1=false and skip pc2
        luau_abc(3, 1, 1, 0),   // R1=true
        luau_abc(22, 1, 2, 0),  // return R1
    };
    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.functions.push_back(std::move(function));

    const auto result = medal::decompile(make_luau_chunk(chunk));
    tests.expect(result.success, "Luau comparison-to-boolean pattern decompiles");
    tests.contains(result.source, "v1 = false", "LOADB skip keeps its false assignment in the low branch");
    tests.contains(result.source, "v1 = true", "LOADB materialization keeps its true assignment");
}

void test_luau_table_constructor_folding(TestSuite& tests) {
    LuauPrototype function;
    function.stack = 5;
    function.constants = {
        LuauConstant::string_value(1),
        LuauConstant::string_value(2),
        LuauConstant::string_value(3),
    };
    function.code = {
        luau_abc(53, 0, 0, 0), 0, // root table
        luau_ad(5, 1, 0),          // "name"
        luau_ad(5, 2, 1),          // "demo"
        luau_abc(14, 2, 0, 1),     // root[name] = demo
        luau_abc(53, 2, 0, 0), 0, // nested array
        luau_ad(4, 3, 10),
        luau_ad(4, 4, 20),
        luau_abc(55, 2, 3, 3), 1, // nested = {10, 20}
        luau_ad(5, 1, 2),          // "values"
        luau_abc(14, 2, 0, 1),     // root[values] = nested
        luau_abc(22, 0, 2, 0),
    };

    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.strings = {"name", "demo", "values"};
    chunk.functions.push_back(std::move(function));

    medal::DecompileOptions options;
    options.include_banner = false;
    options.include_diagnostics_as_comments = false;
    const auto result = medal::decompile(make_luau_chunk(chunk), options);
    tests.expect(result.success, "nested Luau table constructor decompiles");
    tests.contains(
        result.source,
        "v0 = {name = \"demo\", values = {10, 20}}",
        "fresh-table stores are consolidated into a nested literal"
    );
    tests.excludes(
        result.source,
        "v0[v1]",
        "table-constructor temporaries are absent from structured output"
    );
}

void test_luau_multret_width_recovery(TestSuite& tests) {
    LuauPrototype function;
    function.stack = 3;
    function.constants = {
        LuauConstant::string_value(1),
        LuauConstant::string_value(2),
    };
    function.code = {
        luau_abc(7, 0, 0, 0), 0, // GETGLOBAL R0, "print"
        luau_abc(7, 1, 0, 0), 1, // GETGLOBAL R1, "tostring"
        luau_ad(4, 2, 42),
        luau_abc(21, 1, 2, 0),   // R1... = tostring(R2)
        luau_abc(21, 0, 0, 1),   // print(R1...)
        luau_abc(22, 0, 1, 0),
    };
    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.strings = {"print", "tostring"};
    chunk.functions.push_back(std::move(function));

    const auto result = medal::decompile(make_luau_chunk(chunk));
    tests.expect(result.success, "Luau native MULTRET chain decompiles");
    tests.contains(result.source, "print(tostring(42))", "a native MULTRET chain becomes one nested source expression");
    tests.excludes(result.source, "v1 = tostring", "the nested call does not require an intermediate result variable");
    tests.excludes(result.source, "v0(v1, v2)", "dynamic argument recovery avoids trailing nil arguments");
    tests.excludes(result.source, "MULTRET call width", "resolved MULTRET calls do not claim frame-wide expansion");

    LuauPrototype hinted_function;
    hinted_function.stack = 3;
    hinted_function.constants = {
        LuauConstant::string_value(1),
        LuauConstant::string_value(2),
    };
    hinted_function.code = {
        luau_abc(7, 0, 0, 0), 0, // sink
        luau_abc(7, 1, 0, 0), 1, // mystery
        luau_ad(4, 2, 7),
        luau_abc(21, 1, 2, 0),
        luau_abc(21, 0, 0, 1),
        luau_abc(22, 0, 1, 0),
    };
    LuauChunk hinted_chunk;
    hinted_chunk.version = 9;
    hinted_chunk.types_version = 1;
    hinted_chunk.strings = {"sink", "mystery"};
    hinted_chunk.functions.push_back(std::move(hinted_function));

    medal::DecompileOptions options;
    options.runtime_call_hints = {
        medal::RuntimeCallHint{0, 5, 1, 2, 3},
        medal::RuntimeCallHint{0, 6, 2, 0, 3},
    };
    const auto hinted = medal::decompile(make_luau_chunk(hinted_chunk), options);
    tests.expect(hinted.success, "sparse runtime call widths refine unknown functions");
    tests.contains(hinted.source, "sink(mystery(7))", "a hinted dynamic call tail remains a direct nested expression");
    tests.excludes(hinted.source, "v1, v2 = mystery", "dynamic call tails avoid temporary result assignments");

    LuauPrototype vararg_function;
    vararg_function.stack = 3;
    vararg_function.vararg = 1;
    vararg_function.constants = {
        LuauConstant::string_value(1),
        LuauConstant::string_value(2),
    };
    vararg_function.code = {
        luau_abc(7, 0, 0, 0), 0, // select
        luau_ad(5, 1, 1),         // "#"
        luau_abc(63, 2, 0, 0),    // GETVARARGS R2 MULTRET
        luau_abc(21, 0, 0, 2),    // select("#", ...)
        luau_abc(22, 0, 2, 0),
    };
    LuauChunk vararg_chunk;
    vararg_chunk.version = 9;
    vararg_chunk.types_version = 1;
    vararg_chunk.strings = {"select", "#"};
    vararg_chunk.functions.push_back(std::move(vararg_function));

    medal::DecompileOptions narrowed_vararg_options;
    narrowed_vararg_options.runtime_call_hints = {
        // A trap-time stack top can undercount a dynamic vararg call. The
        // immediate GETVARARGS producer remains authoritative.
        medal::RuntimeCallHint{0, 4, 2, 1, 1},
    };
    const auto vararg = medal::decompile(make_luau_chunk(vararg_chunk), narrowed_vararg_options);
    tests.expect(vararg.success, "Luau GETVARARGS-to-CALL chain decompiles");
    tests.contains(vararg.source, "v0 = select(v1, ...)", "static MULTRET varargs override a narrowed runtime hint");
    tests.excludes(vararg.source, "v0 = select(v1, v2)", "runtime evidence cannot erase the vararg tail");

    // The static fallback must remain conservative for variable-result native
    // functions because a trap-based trace may never observe this call site.
    LuauPrototype variable_function;
    variable_function.stack = 4;
    variable_function.constants = {LuauConstant::string_value(1)};
    variable_function.code = {
        luau_abc(7, 0, 0, 0), 0, // string.find
        luau_abc(21, 0, 1, 0),   // dynamic result width
        luau_abc(22, 0, 0, 0),   // dynamic return width
    };
    LuauChunk variable_chunk;
    variable_chunk.version = 9;
    variable_chunk.types_version = 1;
    variable_chunk.strings = {"string.find"};
    variable_chunk.functions.push_back(std::move(variable_function));
    const auto variable = medal::decompile(make_luau_chunk(variable_chunk));
    tests.expect(variable.success, "unobserved variable-result native call still decompiles");
    tests.contains(
        variable.source,
        "return _G[\"string.find\"]()",
        "an unobserved variable-result call flows directly into its dynamic return"
    );
    tests.excludes(
        variable.source,
        "MULTRET call width",
        "a direct dynamic return does not need a fabricated or frame-limited width"
    );

    LuauPrototype fastcall_function;
    fastcall_function.stack = 3;
    fastcall_function.constants = {
        LuauConstant::string_value(1),
        LuauConstant::string_value(2),
    };
    fastcall_function.code = {
        luau_abc(7, 1, 0, 0), 0, // producer
        luau_abc(21, 1, 1, 0),   // producer() -> MULTRET
        luau_abc(68, 1, 0, 3),   // FASTCALL fallback spans GETGLOBAL/CALL
        luau_abc(7, 0, 0, 0), 1, // assert
        luau_abc(21, 0, 0, 1),   // assert(producer(...))
        luau_abc(22, 0, 1, 0),
    };
    LuauChunk fastcall_chunk;
    fastcall_chunk.version = 9;
    fastcall_chunk.types_version = 1;
    fastcall_chunk.strings = {"producer", "assert"};
    fastcall_chunk.functions.push_back(std::move(fastcall_function));

    medal::DecompileOptions clean_options;
    clean_options.include_banner = false;
    clean_options.include_diagnostics_as_comments = false;
    const auto fastcall = medal::decompile(make_luau_chunk(fastcall_chunk), clean_options);
    tests.expect(fastcall.success, "Luau FASTCALL MULTRET chain decompiles");
    tests.contains(
        fastcall.source,
        "assert(producer())",
        "FASTCALL fallback scaffolding is reconstructed as a nested source call"
    );
    tests.excludes(
        fastcall.source,
        "MULTRET call width",
        "clean structured output omits internal width-recovery comments"
    );
}

void test_lua51_loop_structuring(TestSuite& tests) {
    Lua51Prototype prototype;
    prototype.stack = 4;
    prototype.constants = {
        Lua51Constant::number_value(1),
        Lua51Constant::number_value(3),
        Lua51Constant::number_value(1),
    };
    prototype.code = {
        lua51_abx(1, 0, 0),
        lua51_abx(1, 1, 1),
        lua51_abx(1, 2, 2),
        lua51_asbx(32, 0, 1),
        lua51_abc(0, 3, 3, 0),
        lua51_asbx(31, 0, -2),
        lua51_abc(30, 0, 1, 0),
    };
    const auto result = medal::decompile(make_lua51_chunk(prototype));
    tests.expect(result.success, "Lua 5.1 numeric loop chunk succeeds");
    tests.contains(result.source, "for v3 = v0, v1, v2 do", "Lua 5.1 numeric loop is restructured");
}

void test_luau_stable_versions(TestSuite& tests) {
    for (std::uint8_t version = 3; version <= 9; ++version) {
        const auto result = medal::decompile(make_luau_chunk(luau_return_number(version, 42)));
        tests.expect(result.success, "Luau stable bytecode version parses");
        tests.expect(result.detected_format == medal::BytecodeFormat::Luau, "Luau format is auto-detected");
        tests.contains(result.source, "v0 = 42", "Luau LOADN/RETURN is emitted");
    }
}

void test_luau_debug_info(TestSuite& tests) {
    auto chunk = luau_return_number(6, 42);
    chunk.strings = {"answer", "main"};
    chunk.functions[0].debug_name_id = 2;
    chunk.functions[0].locals.push_back(LuauLocal{1, 0, 2, 0});
    const auto result = medal::decompile(make_luau_chunk(chunk));
    tests.expect(result.success, "Luau debug metadata no longer panics");
    tests.contains(result.source, "local answer", "Luau debug local is preserved");
    tests.contains(result.source, "return answer", "Luau debug name is used in emitted source");
}

void test_luau_direct_call_preserves_lower_register_write(TestSuite& tests) {
    // R1 is prepared while the lookahead is collecting the R2 call setup, and
    // is called immediately afterward.  Folding the R2 call must not consume
    // the independent lower-register write.
    LuauPrototype function;
    function.stack = 5;
    function.parameters = 1;
    function.code = {
        luau_abc(6, 2, 0, 0),
        luau_ad(4, 3, 16),
        luau_abc(13, 1, 2, 3), // R1 = arg1[16]
        luau_abc(6, 3, 0, 0),
        luau_ad(4, 4, 17),
        luau_abc(13, 2, 3, 4), // R2 = arg1[17]
        luau_ad(4, 3, 5),
        luau_abc(21, 2, 2, 2), // R2 = R2(5)
        luau_ad(4, 3, 7),
        luau_abc(21, 1, 3, 2), // R1 = R1(R2, 7)
        luau_abc(22, 1, 2, 0),
    };
    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.functions.push_back(std::move(function));

    const auto result = medal::decompile(make_luau_chunk(chunk));
    tests.expect(result.success, "Luau direct-call lookahead with a lower-register producer decompiles");
    tests.contains(
        result.source,
        "v1 = v2[v3]",
        "direct-call folding preserves an independent lower-register producer"
    );
    tests.contains(
        result.source,
        "v1(v2, v3)",
        "the preserved lower-register value remains the later call target"
    );
}

void test_luau_maximum_capture_width(TestSuite& tests) {
    LuauPrototype child;
    child.stack = 1;
    child.upvalues = 255;
    child.code = {luau_abc(22, 0, 1, 0)};

    LuauPrototype parent;
    parent.stack = 1;
    parent.children.push_back(0);
    parent.code.push_back(luau_ad(19, 0, 0));
    for (std::size_t capture = 0; capture < 255; ++capture) {
        parent.code.push_back(luau_abc(70, 0, 0, 0));
    }
    parent.code.push_back(luau_abc(22, 0, 2, 0));

    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.functions.push_back(std::move(child));
    chunk.functions.push_back(std::move(parent));
    chunk.main = 1;

    const auto result = medal::decompile(make_luau_chunk(chunk));
    tests.expect(result.success, "Luau closure with 255 CAPTURE descriptors parses");
    tests.excludes(
        result.source,
        "CAPTURE descriptor",
        "Luau capture descriptors remain closure metadata in normal output"
    );
}

void test_luau_value_capture_snapshot(TestSuite& tests) {
    LuauPrototype child;
    child.stack = 1;
    child.upvalues = 1;
    child.code = {
        luau_abc(9, 0, 0, 0),   // GETUPVAL R0, U0
        luau_abc(22, 0, 2, 0),  // return R0
    };

    LuauPrototype parent;
    parent.stack = 2;
    parent.children.push_back(0);
    parent.code = {
        luau_ad(4, 0, 42),       // R0 = 42
        luau_ad(19, 1, 0),       // R1 = child closure
        luau_abc(70, 0, 0, 0),   // capture R0 by value
        luau_abc(2, 0, 0, 0),    // reuse R0 after closure creation
        luau_abc(22, 1, 2, 0),   // return R1
    };

    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.functions.push_back(std::move(child));
    chunk.functions.push_back(std::move(parent));
    chunk.main = 1;

    const auto result = medal::decompile(make_luau_chunk(chunk));
    tests.expect(result.success, "Luau closure value capture decompiles");
    tests.contains(
        result.source,
        "local __capture_value_p1_pc1_u0 = v0",
        "Luau CAPTURE VAL snapshots its source register"
    );
    tests.contains(
        result.source,
        "v0 = __capture_value_p1_pc1_u0",
        "the child closure reads the snapshot instead of the reused parent register"
    );
}

void test_luau_reference_capture_closes_cell(TestSuite& tests) {
    LuauPrototype child;
    child.stack = 1;
    child.upvalues = 1;
    child.code = {
        luau_abc(9, 0, 0, 0),   // GETUPVAL R0, U0
        luau_abc(22, 0, 2, 0),  // return R0
    };

    LuauPrototype parent;
    parent.stack = 2;
    parent.children.push_back(0);
    parent.code = {
        luau_ad(4, 0, 1),        // R0 = 1
        luau_ad(19, 1, 0),       // R1 = child closure
        luau_abc(70, 1, 0, 0),   // capture R0 by reference
        luau_ad(4, 0, 2),        // shared open value becomes 2
        luau_abc(11, 0, 0, 0),   // close R0
        luau_ad(4, 0, 3),        // reuse R0 without changing child
        luau_abc(22, 1, 2, 0),   // return R1
    };

    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.functions.push_back(std::move(child));
    chunk.functions.push_back(std::move(parent));
    chunk.main = 1;

    const auto result = medal::decompile(make_luau_chunk(chunk));
    tests.expect(result.success, "Luau closure reference capture decompiles");
    tests.contains(
        result.source,
        "local v0 = { value = nil }",
        "a reference-captured VM register uses an explicit mutable cell"
    );
    tests.contains(
        result.source,
        "local __capture_reference_p1_pc1_u0 = v0",
        "the child closure receives the current open register cell"
    );
    tests.contains(
        result.source,
        "v0 = { value = v0.value }",
        "CLOSEUPVALS detaches subsequent parent register reuse from the child closure"
    );
}

void test_luau_vararg_setlist_preserves_tail(TestSuite& tests) {
    LuauPrototype function;
    function.stack = 2;
    function.vararg = 1;
    function.code = {
        luau_abc(53, 0, 0, 0), 0, // NEWTABLE R0
        luau_abc(63, 1, 0, 0),    // GETVARARGS R1 MULTRET
        luau_abc(55, 0, 1, 0), 1, // SETLIST R0 from R1 at index 1
        luau_abc(22, 0, 2, 0),    // return R0
    };

    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.functions.push_back(std::move(function));

    const auto result = medal::decompile(make_luau_chunk(chunk));
    tests.expect(result.success, "Luau vararg SETLIST decompiles");
    tests.contains(
        result.source,
        "select(\"#\", ...)",
        "Luau SETLIST preserves the complete dynamic vararg count"
    );
    tests.contains(
        result.source,
        "select(__setlist_vararg_p0_pc3, ...)",
        "Luau SETLIST preserves every vararg value, including values after nil"
    );
    tests.excludes(
        result.source,
        "MULTRET SETLIST was conservatively expanded",
        "an immediate GETVARARGS tail no longer degrades to one stack register"
    );
}

void test_luau_call_setlist_preserves_dynamic_results(TestSuite& tests) {
    LuauPrototype function;
    function.stack = 4;
    function.parameters = 1;
    function.code = {
        luau_abc(53, 1, 0, 0), 0, // NEWTABLE R1
        luau_abc(6, 2, 0, 0),     // MOVE R2, R0
        luau_abc(21, 2, 1, 0),    // CALL R2 with MULTRET results
        luau_abc(55, 1, 2, 0), 1, // SETLIST R1 from R2 at index 1
        luau_abc(22, 1, 2, 0),    // return R1
    };

    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.functions.push_back(std::move(function));

    const auto bytecode = make_luau_chunk(chunk);
    const auto result = medal::decompile(bytecode);
    tests.expect(result.success, "Luau dynamic CALL-to-SETLIST decompiles");
    tests.contains(
        result.source,
        "local __setlist_results_p0_pc3 = (function(...) return { n = select(\"#\", ...), ... } end)(v2())",
        "the CALL preserves its exact dynamic result list"
    );
    tests.contains(
        result.source,
        "v1[1 + __setlist_results_p0_pc3_index - 1] = __setlist_results_p0_pc3[__setlist_results_p0_pc3_index]",
        "SETLIST receives every result rather than only the remaining register frame"
    );
    tests.excludes(
        result.source,
        "MULTRET SETLIST was conservatively expanded",
        "a paired dynamic CALL and SETLIST no longer uses the lossy fallback"
    );

    const std::vector<medal::ExecutionStreamInstruction> stream_records{
        {9, 0, 0},
        {9, 0, 2},
        {9, 0, 3},
        {9, 0, 4},
        {9, 0, 6},
    };
    const auto stream = medal::decompile_luau_execution_stream(bytecode, stream_records);
    tests.expect(stream.success, "dynamic CALL-to-SETLIST execution stream decompiles");
    tests.contains(
        stream.source,
        "for __stream_setlist_result_index = 1, __frames[9].setlist_results_3.n do",
        "full-stream SETLIST uses a valid identifier for its generated loop variable"
    );
    tests.excludes(
        stream.source,
        "for __frames[9].setlist_results_3_index",
        "full-stream SETLIST does not use a table field as a loop variable"
    );
}

void test_luau_multret_call_chain_return(TestSuite& tests) {
    LuauPrototype function;
    function.stack = 4;
    function.parameters = 2;
    function.code = {
        luau_abc(21, 1, 1, 0), // producer() -> MULTRET
        luau_abc(21, 0, 0, 0), // consumer(producer(...)) -> MULTRET
        luau_abc(11, 0, 0, 0), // close upvalues before returning
        luau_abc(22, 0, 0, 0), // return consumer results
    };

    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 1;
    chunk.functions.push_back(std::move(function));

    const auto result = medal::decompile(make_luau_chunk(chunk));
    tests.expect(result.success, "Luau MULTRET call chain decompiles");
    tests.contains(
        result.source,
        "return arg1(arg2())",
        "an immediate CALL-to-CALL-to-RETURN chain preserves the complete dynamic result tail"
    );
    tests.excludes(
        result.source,
        "arg1(arg2, v2, v3)",
        "the dynamic producer is not truncated to named frame registers"
    );
}

[[nodiscard]] std::vector<std::uint8_t> make_luau_integer_overflow_chunk() {
    ByteBuilder builder;
    builder.u8(9); // bytecode version
    builder.u8(1); // type-info version
    builder.uleb(0); // strings
    builder.uleb(1); // functions

    builder.u8(1); // stack
    builder.u8(0); // parameters
    builder.u8(0); // upvalues
    builder.u8(0); // vararg
    builder.u8(0); // flags
    builder.uleb(0); // type info
    builder.uleb(2); // code words
    builder.u32(luau_ad(5, 0, 0)); // LOADK R0 K0
    builder.u32(luau_abc(22, 0, 2, 0)); // RETURN R0
    builder.uleb(1); // constants
    builder.u8(9); // integer constant
    builder.u8(0); // positive
    builder.uleb(std::uint64_t{1} << 63U); // one beyond int64 max
    builder.uleb(0); // children
    builder.uleb(0); // line defined
    builder.uleb(0); // debug name
    builder.u8(0); // no line info
    builder.u8(0); // no debug info
    builder.uleb(0); // main function
    return std::move(builder).take();
}

[[nodiscard]] std::vector<std::uint8_t> make_luau_integer_sign_chunk(std::uint8_t sign) {
    ByteBuilder builder;
    builder.u8(9);
    builder.u8(1);
    builder.uleb(0);
    builder.uleb(1);
    builder.u8(1);
    builder.u8(0);
    builder.u8(0);
    builder.u8(0);
    builder.u8(0);
    builder.uleb(0);
    builder.uleb(2);
    builder.u32(luau_ad(5, 0, 0));
    builder.u32(luau_abc(22, 0, 2, 0));
    builder.uleb(1);
    builder.u8(9);
    builder.u8(sign);
    builder.uleb(7);
    builder.uleb(0);
    builder.uleb(0);
    builder.uleb(0);
    builder.u8(0);
    builder.u8(0);
    builder.uleb(0);
    return std::move(builder).take();
}

void test_luau_integer_sign(TestSuite& tests) {
    const auto result = medal::decompile(make_luau_integer_sign_chunk(2));
    tests.expect(result.success, "noncanonical Luau integer sign is recovered in non-strict mode");
    tests.expect(has_diagnostic(result, "luau.integer_sign"), "noncanonical integer sign has a stable diagnostic");
    tests.contains(result.source, "v0 = -7", "nonzero Luau integer sign remains negative");
}

void test_luau_integer_overflow(TestSuite& tests) {
    const auto result = medal::decompile(make_luau_integer_overflow_chunk());
    tests.expect(!result.success, "out-of-range positive Luau integer constants fail cleanly");
    tests.expect(
        has_diagnostic(result, "luau.integer_overflow"),
        "positive Luau integer overflow has a stable diagnostic"
    );
}

void test_luau_key(TestSuite& tests) {
    constexpr std::uint8_t key = 203;
    const auto bytes = make_luau_chunk(luau_return_number(6, 17, key));

    medal::DecompileOptions correct;
    correct.luau_opcode_key = key;
    const auto good = medal::decompile(bytes, correct);
    tests.expect(good.success, "Roblox-style Luau opcode key decodes");
    tests.contains(good.source, "v0 = 17", "keyed Luau instruction operands survive decoding");

    medal::DecompileOptions wrong;
    wrong.luau_opcode_key = 1;
    const auto bad = medal::decompile(bytes, wrong);
    tests.expect(!bad.success, "wrong Luau opcode key fails cleanly");
    tests.expect(has_diagnostic(bad, "luau.unknown_opcode"), "wrong opcode key has a useful diagnostic");
}

void test_luau_v9_constants_and_userdata(TestSuite& tests) {
    LuauChunk chunk;
    chunk.version = 9;
    chunk.types_version = 3;
    chunk.strings = {"field"};

    LuauConstant key = LuauConstant::string_value(1);
    LuauConstant integer = LuauConstant::integer_value(-1234567890123LL);
    LuauConstant table;
    table.kind = LuauConstant::Kind::TableWithConstants;
    table.table_entries.push_back({0, 1});
    LuauConstant vector_double;
    vector_double.kind = LuauConstant::Kind::VectorDouble;
    vector_double.vector_double = {1.25, 2.5, 3.75, 4.5};

    LuauPrototype function;
    function.stack = 2;
    function.constants = {key, integer, table, vector_double};
    function.code = {
        luau_ad(54, 0, 2),
        luau_abc(83, 1, 0, 0),
        0,
        luau_ad(5, 0, 3),
        luau_abc(22, 0, 2, 0),
    };
    chunk.functions.push_back(std::move(function));

    medal::DecompileOptions options;
    options.output_mode = medal::OutputMode::Both;
    const auto result = medal::decompile(make_luau_chunk(chunk), options);
    tests.expect(result.success, "Luau v9 table/integer/userdata additions parse");
    tests.contains(result.source, "-1234567890123", "Luau integer constant is preserved");
    tests.contains(result.source, "vector.create(1.25, 2.5, 3.75, 4.5)", "Luau double-vector constant is preserved");
    tests.contains(result.disassembly, "GETUDATAKS", "Luau v9 userdata opcode is decoded");
}

void test_compiler_error_and_versions(TestSuite& tests) {
    ByteBuilder error_chunk;
    error_chunk.u8(0);
    error_chunk.text("syntax error near 'end'");
    const auto compiler_error = medal::decompile(std::move(error_chunk).take());
    tests.expect(compiler_error.success, "serialized Luau compiler error is represented without parser failure");
    tests.contains(compiler_error.source, "syntax error near 'end'", "Luau compiler error text is emitted");

    auto experimental = make_luau_chunk(luau_return_number(9, 1));
    experimental[0] = 10;
    const auto unsupported = medal::decompile(experimental);
    tests.expect(!unsupported.success, "experimental Luau bytecode version is rejected safely");
    tests.expect(has_diagnostic(unsupported, "luau.version"), "unsupported Luau version has a diagnostic");
}

void test_errors_limits_and_strict(TestSuite& tests) {
    const std::vector<std::uint8_t> empty;
    const auto empty_result = medal::decompile(empty);
    tests.expect(!empty_result.success, "empty input fails");
    tests.expect(has_diagnostic(empty_result, "input.empty"), "empty input diagnostic is stable");

    const std::vector<std::uint8_t> truncated{0x1b, 'L', 'u', 'a', 0x51};
    const auto truncated_result = medal::decompile(truncated);
    tests.expect(!truncated_result.success, "truncated Lua chunk fails without throwing");
    tests.expect(has_diagnostic(truncated_result, "reader.truncated"), "truncation reports reader.truncated");

    auto trailing = make_lua51_chunk(lua51_return_number(1));
    trailing.push_back(0xff);
    const auto warning = medal::decompile(trailing);
    tests.expect(warning.success, "trailing bytes are a warning in non-strict mode");
    tests.expect(has_diagnostic(warning, "lua51.trailing_bytes"), "trailing-byte warning is reported");

    medal::DecompileOptions strict;
    strict.strict = true;
    const auto strict_result = medal::decompile(trailing, strict);
    tests.expect(!strict_result.success, "strict mode promotes trailing-byte warning to an error");

    medal::DecompileOptions limited;
    limited.limits.max_input_bytes = 4;
    const auto limited_result = medal::decompile(make_lua51_chunk(lua51_return_number(1)), limited);
    tests.expect(!limited_result.success, "input limit is enforced before parsing");
    tests.expect(has_diagnostic(limited_result, "limit.input"), "input limit has a stable diagnostic");

    const std::vector<std::uint8_t> overflowing_varint{
        6, 1,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x02,
    };
    const auto overflow_result = medal::decompile(overflowing_varint);
    tests.expect(!overflow_result.success, "overflowing ULEB128 is rejected");
    tests.expect(has_diagnostic(overflow_result, "reader.varint_overflow"), "overflowing ULEB128 has a stable diagnostic");
}

void test_state_machine_fallback(TestSuite& tests) {
    const auto bytes = make_lua51_chunk(lua51_return_number(5));
    medal::DecompileOptions fallback;
    fallback.prefer_structured_control_flow = false;
    const auto result = medal::decompile(bytes, fallback);
    tests.expect(result.success, "explicit state-machine output succeeds");
    tests.contains(result.source, "local __pc = 0", "state-machine fallback initializes a PC");
    tests.contains(result.source, "while true do", "state-machine fallback emits a loop");
    tests.expect(has_diagnostic(result, "emit.state_machine_fallback"), "state-machine fallback is diagnosed");

    medal::DecompileOptions disabled = fallback;
    disabled.allow_state_machine_fallback = false;
    const auto failed = medal::decompile(bytes, disabled);
    tests.expect(!failed.success, "disabling all control-flow emitters produces a checked failure");
    tests.expect(has_diagnostic(failed, "emit.unstructured"), "disabled fallback has a diagnostic");
}

void test_deterministic_malformed_fuzz(TestSuite& tests) {
    std::mt19937_64 random(0x4d4544414cULL);
    medal::DecompileOptions options;
    options.limits.max_input_bytes = 512;
    options.limits.max_functions = 128;
    options.limits.max_instructions_per_function = 1024;
    options.limits.max_constants_per_function = 1024;
    options.limits.max_strings = 1024;
    options.limits.max_string_bytes = 4096;
    options.limits.max_total_items = 4096;
    options.include_diagnostics_as_comments = false;

    bool all_returned = true;
    for (std::size_t iteration = 0; iteration < 2000; ++iteration) {
        const auto length = static_cast<std::size_t>(random() % 128U);
        std::vector<std::uint8_t> bytes(length);
        for (auto& byte : bytes) byte = static_cast<std::uint8_t>(random() & 0xffU);
        const auto result = medal::decompile(bytes, options);
        all_returned = all_returned && (result.success || !result.diagnostics.empty());
    }
    tests.expect(all_returned, "2,000 deterministic malformed inputs return a result or diagnostic without escaping exceptions");
}

} // namespace

int main() {
    TestSuite tests;
    test_lua51_basic(tests);
    test_lua51_portable_header(tests);
    test_lua51_integral_number_precision(tests);
    test_lua51_maximum_capture_width(tests);
    test_lua51_debug_and_strings(tests);
    test_lua51_setlist_extra(tests);
    test_skip_instruction_side_effects(tests);
    test_generic_iterator_fallback_results(tests);
    test_luau_table_templates_do_not_invent_values(tests);
    test_luau_complete_execution_stream(tests);
    test_luau_readable_literals(tests);
    test_luau_while_condition_prelude(tests);
    test_luau_numeric_loop_register_mapping(tests);
    test_luau_boolean_materialization(tests);
    test_luau_table_constructor_folding(tests);
    test_luau_multret_width_recovery(tests);
    test_lua51_loop_structuring(tests);
    test_luau_stable_versions(tests);
    test_luau_debug_info(tests);
    test_luau_direct_call_preserves_lower_register_write(tests);
    test_luau_maximum_capture_width(tests);
    test_luau_value_capture_snapshot(tests);
    test_luau_reference_capture_closes_cell(tests);
    test_luau_vararg_setlist_preserves_tail(tests);
    test_luau_call_setlist_preserves_dynamic_results(tests);
    test_luau_multret_call_chain_return(tests);
    test_luau_integer_sign(tests);
    test_luau_integer_overflow(tests);
    test_luau_key(tests);
    test_luau_v9_constants_and_userdata(tests);
    test_compiler_error_and_versions(tests);
    test_errors_limits_and_strict(tests);
    test_state_machine_fallback(tests);
    test_deterministic_malformed_fuzz(tests);
    return tests.finish();
}
