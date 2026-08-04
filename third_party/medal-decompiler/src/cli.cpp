#include <medal/decompiler.hpp>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

namespace {

constexpr int kExitUsage = 2;
constexpr int kExitIo = 3;
constexpr int kExitDecompile = 4;

struct CliOptions {
    medal::DecompileOptions decompile;
    std::filesystem::path input;
    std::optional<std::filesystem::path> output;
    bool show_help{};
    bool show_version{};
};

[[nodiscard]] std::string_view program_name() noexcept {
    return "medal";
}

void print_usage(std::ostream& out) {
    out <<
        "Medal C++ Lua 5.1 / Luau decompiler\n\n"
        "Usage:\n"
        "  medal [decompile|disassemble|both] [options] <input-file|->\n\n"
        "Core options:\n"
        "  -o, --output <path|->       Write output to a file (default: stdout)\n"
        "  -f, --format <auto|lua51|luau>\n"
        "                              Select the input format (default: auto)\n"
        "  -k, --key <1..255>          Luau opcode decode key (default: 1)\n"
        "  -e, --roblox-key            Compatibility shortcut for --key 203\n"
        "      --strict                Promote parser warnings to errors\n"
        "      --max-input-mib <n>     Input-size limit in MiB (default: 64)\n\n"
        "Emitter options:\n"
        "      --instruction-comments Include raw-PC comments in source output\n"
        "      --no-banner            Omit the generated-file banner\n"
        "      --no-diagnostic-comments\n"
        "                              Keep diagnostics on stderr only\n"
        "      --no-debug-names        Ignore debug local/upvalue names\n"
        "      --no-structure          Use the register/state-machine emitter\n"
        "      --no-fallback           Fail instead of using state-machine fallback\n\n"
        "Other options:\n"
        "  -h, --help                  Show this help\n"
        "  -V, --version               Show the version\n\n"
        "Examples:\n"
        "  medal script.luac\n"
        "  medal decompile --format luau --key 203 script.bin -o script.luau\n"
        "  medal disassemble --format lua51 chunk.luac\n"
        "  type script.bin | medal both --format luau -\n";
}

[[nodiscard]] bool parse_unsigned(std::string_view text, std::uint64_t& value) {
    if (text.empty()) {
        return false;
    }
    const auto* begin = text.data();
    const auto* end = text.data() + text.size();
    const auto result = std::from_chars(begin, end, value, 10);
    return result.ec == std::errc{} && result.ptr == end;
}

[[nodiscard]] bool parse_format(std::string_view text, medal::BytecodeFormat& format) {
    if (text == "auto") {
        format = medal::BytecodeFormat::Auto;
        return true;
    }
    if (text == "lua51" || text == "lua5.1" || text == "lua") {
        format = medal::BytecodeFormat::Lua51;
        return true;
    }
    if (text == "luau") {
        format = medal::BytecodeFormat::Luau;
        return true;
    }
    return false;
}

[[nodiscard]] std::optional<std::string> require_value(
    int argc,
    int& index,
    std::string_view option
) {
    if (index + 1 >= argc) {
        return std::string("option '") + std::string(option) + "' requires a value";
    }
    ++index;
    return std::nullopt;
}

[[nodiscard]] std::optional<std::string> parse_arguments(int argc, char** argv, CliOptions& options) {
    bool output_mode_selected = false;
    bool positional_seen = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view argument(argv[i]);

        if (argument == "decompile" || argument == "disassemble" || argument == "both") {
            if (output_mode_selected || positional_seen) {
                return "the output mode must appear at most once and before the input file";
            }
            output_mode_selected = true;
            if (argument == "decompile") {
                options.decompile.output_mode = medal::OutputMode::Decompiled;
            } else if (argument == "disassemble") {
                options.decompile.output_mode = medal::OutputMode::Disassembly;
            } else {
                options.decompile.output_mode = medal::OutputMode::Both;
            }
            continue;
        }

        if (argument == "-h" || argument == "--help") {
            options.show_help = true;
            continue;
        }
        if (argument == "-V" || argument == "--version") {
            options.show_version = true;
            continue;
        }
        if (argument == "-e" || argument == "--roblox-key") {
            options.decompile.luau_opcode_key = 203;
            continue;
        }
        if (argument == "--strict") {
            options.decompile.strict = true;
            continue;
        }
        if (argument == "--instruction-comments") {
            options.decompile.include_instruction_comments = true;
            continue;
        }
        if (argument == "--no-banner") {
            options.decompile.include_banner = false;
            continue;
        }
        if (argument == "--no-diagnostic-comments") {
            options.decompile.include_diagnostics_as_comments = false;
            continue;
        }
        if (argument == "--no-debug-names") {
            options.decompile.preserve_debug_names = false;
            continue;
        }
        if (argument == "--no-structure") {
            options.decompile.prefer_structured_control_flow = false;
            continue;
        }
        if (argument == "--no-fallback") {
            options.decompile.allow_state_machine_fallback = false;
            continue;
        }

        if (argument == "-o" || argument == "--output") {
            if (const auto error = require_value(argc, i, argument)) {
                return error;
            }
            options.output = std::filesystem::path(argv[i]);
            continue;
        }
        if (argument == "-f" || argument == "--format") {
            if (const auto error = require_value(argc, i, argument)) {
                return error;
            }
            if (!parse_format(argv[i], options.decompile.format)) {
                return std::string("unknown input format '") + argv[i] + "'";
            }
            continue;
        }
        if (argument == "-k" || argument == "--key") {
            if (const auto error = require_value(argc, i, argument)) {
                return error;
            }
            std::uint64_t key{};
            if (!parse_unsigned(argv[i], key) || key == 0 || key > 255) {
                return "the Luau opcode key must be an integer from 1 through 255";
            }
            options.decompile.luau_opcode_key = static_cast<std::uint8_t>(key);
            continue;
        }
        if (argument == "--max-input-mib") {
            if (const auto error = require_value(argc, i, argument)) {
                return error;
            }
            std::uint64_t mib{};
            if (!parse_unsigned(argv[i], mib) || mib == 0) {
                return "--max-input-mib must be a positive integer";
            }
            constexpr std::uint64_t bytes_per_mib = 1024ULL * 1024ULL;
            if (mib > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()) / bytes_per_mib) {
                return "--max-input-mib is too large for this platform";
            }
            options.decompile.limits.max_input_bytes = static_cast<std::size_t>(mib * bytes_per_mib);
            continue;
        }

        if (!argument.empty() && argument.front() == '-' && argument != "-") {
            return std::string("unknown option '") + std::string(argument) + "'";
        }
        if (positional_seen) {
            return "exactly one input file is supported";
        }
        positional_seen = true;
        options.input = std::filesystem::path(argument);
    }

    if (!options.show_help && !options.show_version && !positional_seen) {
        return "an input file is required";
    }
    return std::nullopt;
}

[[nodiscard]] bool read_stream(
    std::istream& input,
    std::size_t limit,
    std::vector<std::uint8_t>& bytes,
    std::string& error
) {
    constexpr std::size_t block_size = 64U * 1024U;
    std::vector<char> block(block_size);

    while (input) {
        input.read(block.data(), static_cast<std::streamsize>(block.size()));
        const auto count = input.gcount();
        if (count < 0) {
            error = "input stream returned a negative byte count";
            return false;
        }
        const auto amount = static_cast<std::size_t>(count);
        if (amount > limit - std::min(limit, bytes.size())) {
            error = "input exceeds the configured maximum bytecode size";
            return false;
        }
        bytes.insert(
            bytes.end(),
            reinterpret_cast<const std::uint8_t*>(block.data()),
            reinterpret_cast<const std::uint8_t*>(block.data()) + amount
        );
    }

    if (!input.eof()) {
        error = "failed while reading the input stream";
        return false;
    }
    return true;
}

[[nodiscard]] bool read_input(
    const std::filesystem::path& path,
    std::size_t limit,
    std::vector<std::uint8_t>& bytes,
    std::string& error
) {
    if (path == std::filesystem::path("-")) {
#if defined(_WIN32)
        if (_setmode(_fileno(stdin), _O_BINARY) == -1) {
            error = "failed to switch stdin to binary mode";
            return false;
        }
#endif
        return read_stream(std::cin, limit, bytes, error);
    }

    std::error_code size_error;
    const auto file_size = std::filesystem::file_size(path, size_error);
    if (!size_error) {
        if (file_size > limit) {
            error = "input exceeds the configured maximum bytecode size";
            return false;
        }
        if (file_size <= static_cast<std::uintmax_t>(std::numeric_limits<std::size_t>::max())) {
            bytes.reserve(static_cast<std::size_t>(file_size));
        }
    }

    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "could not open input file '" + path.string() + "'";
        return false;
    }
    return read_stream(file, limit, bytes, error);
}

[[nodiscard]] std::string combine_output(const medal::DecompileResult& result, medal::OutputMode mode) {
    switch (mode) {
    case medal::OutputMode::Decompiled:
        return result.source;
    case medal::OutputMode::Disassembly:
        return result.disassembly;
    case medal::OutputMode::Both: {
        std::string combined;
        combined.reserve(result.source.size() + result.disassembly.size() + 96);
        combined += "-- ===== Decompiled source =====\n";
        combined += result.source;
        if (!combined.empty() && combined.back() != '\n') {
            combined.push_back('\n');
        }
        combined += "\n-- ===== Disassembly =====\n";
        combined += result.disassembly;
        return combined;
    }
    }
    return {};
}

[[nodiscard]] bool write_output(
    const std::optional<std::filesystem::path>& output_path,
    std::string_view output,
    std::string& error
) {
    if (!output_path || *output_path == std::filesystem::path("-")) {
        std::cout.write(output.data(), static_cast<std::streamsize>(output.size()));
        if (!std::cout) {
            error = "failed while writing stdout";
            return false;
        }
        return true;
    }

    std::ofstream file(*output_path, std::ios::binary | std::ios::trunc);
    if (!file) {
        error = "could not open output file '" + output_path->string() + "'";
        return false;
    }
    file.write(output.data(), static_cast<std::streamsize>(output.size()));
    if (!file) {
        error = "failed while writing output file '" + output_path->string() + "'";
        return false;
    }
    return true;
}

void print_diagnostic(const medal::Diagnostic& diagnostic) {
    std::cerr << program_name() << ": " << medal::severity_name(diagnostic.severity)
              << " [" << diagnostic.code << "]: " << diagnostic.message;
    if (diagnostic.function_index != static_cast<std::size_t>(-1)) {
        std::cerr << " (function " << diagnostic.function_index;
        if (diagnostic.program_counter >= 0) {
            std::cerr << ", pc " << diagnostic.program_counter;
        }
        std::cerr << ')';
    } else if (diagnostic.offset != 0) {
        std::cerr << " (offset " << diagnostic.offset << ')';
    }
    std::cerr << '\n';
}

} // namespace

int main(int argc, char** argv) {
    CliOptions options;
    if (const auto error = parse_arguments(argc, argv, options)) {
        std::cerr << program_name() << ": error: " << *error << "\n\n";
        print_usage(std::cerr);
        return kExitUsage;
    }

    if (options.show_help) {
        print_usage(std::cout);
        return 0;
    }
    if (options.show_version) {
        std::cout << "medal " << medal::version() << '\n';
        return 0;
    }

    std::vector<std::uint8_t> bytecode;
    std::string io_error;
    if (!read_input(options.input, options.decompile.limits.max_input_bytes, bytecode, io_error)) {
        std::cerr << program_name() << ": error: " << io_error << '\n';
        return kExitIo;
    }

    const auto result = medal::decompile(std::span<const std::uint8_t>(bytecode), options.decompile);
    for (const auto& diagnostic : result.diagnostics) {
        print_diagnostic(diagnostic);
    }

    const auto output = combine_output(result, options.decompile.output_mode);
    if (!output.empty()) {
        if (!write_output(options.output, output, io_error)) {
            std::cerr << program_name() << ": error: " << io_error << '\n';
            return kExitIo;
        }
    }

    return result.success ? 0 : kExitDecompile;
}
