#include <medal/decompiler.hpp>

#include "internal.hpp"

#include <algorithm>
#include <exception>

namespace medal {

namespace {
void append_cancelled_diagnostic(DecompileResult& result) {
    result.source.clear();
    result.disassembly.clear();
    result.diagnostics.push_back(Diagnostic{
        DiagnosticSeverity::Note,
        "cancelled",
        "Decompilation was cancelled",
        0,
        static_cast<std::size_t>(-1),
        -1,
    });
}
}

std::string_view version() noexcept {
    return "2.0.0-cpp";
}

std::string_view format_name(BytecodeFormat format) noexcept {
    switch (format) {
    case BytecodeFormat::Auto: return "auto";
    case BytecodeFormat::Lua51: return "lua51";
    case BytecodeFormat::Luau: return "luau";
    }
    return "unknown";
}

std::string_view severity_name(DiagnosticSeverity severity) noexcept {
    switch (severity) {
    case DiagnosticSeverity::Note: return "note";
    case DiagnosticSeverity::Warning: return "warning";
    case DiagnosticSeverity::Error: return "error";
    }
    return "unknown";
}

DecompileResult decompile(std::span<const std::byte> bytecode, const DecompileOptions& options) {
    return decompile(
        std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(bytecode.data()),
            bytecode.size()
        ),
        options
    );
}

DecompileResult decompile(std::span<const std::uint8_t> bytecode, const DecompileOptions& options) {
    DecompileResult result;
    detail::ParseContext context{options, result.diagnostics};

    if (bytecode.size() > options.limits.max_input_bytes) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "limit.input",
            "Input exceeds the configured maximum bytecode size",
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
        return result;
    }
    if (bytecode.empty()) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "input.empty",
            "Input bytecode is empty",
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
        return result;
    }

    try {
        context.check_cancelled();
        BytecodeFormat selected = options.format;
        if (selected == BytecodeFormat::Auto) {
            if (bytecode.size() >= 4 && bytecode[0] == 0x1b && bytecode[1] == 'L' && bytecode[2] == 'u' && bytecode[3] == 'a') {
                selected = BytecodeFormat::Lua51;
            } else {
                selected = BytecodeFormat::Luau;
            }
        }

        detail::Module module;
        if (selected == BytecodeFormat::Lua51) {
            module = detail::parse_lua51(bytecode, context);
            result.detected_format = BytecodeFormat::Lua51;
        } else {
            module = detail::parse_luau(bytecode, context);
            result.detected_format = BytecodeFormat::Luau;
        }

        context.check_cancelled();

        if (options.output_mode == OutputMode::Decompiled || options.output_mode == OutputMode::Both) {
            result.source = detail::emit_source(module, context);
        }
        context.check_cancelled();
        if (options.output_mode == OutputMode::Disassembly || options.output_mode == OutputMode::Both) {
            result.disassembly = detail::emit_disassembly(module, context);
        }

        result.success = std::none_of(
            result.diagnostics.begin(),
            result.diagnostics.end(),
            [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; }
        );
    } catch (const detail::DecompileCancelled&) {
        result.source.clear();
        result.disassembly.clear();
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Note,
            "cancelled",
            "Decompilation was cancelled",
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
    } catch (const detail::ParseError& error) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            error.code(),
            error.what(),
            error.offset(),
            static_cast<std::size_t>(-1),
            -1,
        });
    } catch (const std::bad_alloc&) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "memory.exhausted",
            "Memory allocation failed while processing the bytecode",
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
    } catch (const std::exception& error) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "internal.exception",
            std::string("Unexpected internal error: ") + error.what(),
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
    }

    return result;
}

DecompileResult decompile_luau_execution_slice(
    std::span<const std::uint8_t> bytecode,
    std::span<const ExecutionSliceInstruction> instructions,
    const DecompileOptions& requested_options
) {
    DecompileOptions options = requested_options;
    options.format = BytecodeFormat::Luau;

    DecompileResult result;
    detail::ParseContext context{options, result.diagnostics};
    if (bytecode.size() > options.limits.max_input_bytes) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "limit.input",
            "Input exceeds the configured maximum bytecode size",
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
        return result;
    }
    if (bytecode.empty()) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "input.empty",
            "Input bytecode is empty",
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
        return result;
    }

    try {
        context.check_cancelled();
        detail::Module module = detail::parse_luau(bytecode, context);
        result.detected_format = BytecodeFormat::Luau;
        context.check_cancelled();
        result.source = detail::emit_execution_slice(module, instructions, context);
        result.success = std::none_of(
            result.diagnostics.begin(),
            result.diagnostics.end(),
            [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; }
        );
    } catch (const detail::DecompileCancelled&) {
        append_cancelled_diagnostic(result);
    } catch (const detail::ParseError& error) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            error.code(),
            error.what(),
            error.offset(),
            static_cast<std::size_t>(-1),
            -1,
        });
    } catch (const std::bad_alloc&) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "memory.exhausted",
            "Memory allocation failed while processing the bytecode",
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
    } catch (const std::exception& error) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "internal.exception",
            std::string("Unexpected internal error: ") + error.what(),
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
    }
    return result;
}

DecompileResult decompile_luau_execution_stream(
    std::span<const std::uint8_t> bytecode,
    std::span<const ExecutionStreamInstruction> instructions,
    const DecompileOptions& requested_options
) {
    DecompileOptions options = requested_options;
    options.format = BytecodeFormat::Luau;

    DecompileResult result;
    detail::ParseContext context{options, result.diagnostics};
    if (bytecode.size() > options.limits.max_input_bytes) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "limit.input",
            "Input exceeds the configured maximum bytecode size",
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
        return result;
    }
    if (bytecode.empty()) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "input.empty",
            "Input bytecode is empty",
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
        return result;
    }

    try {
        context.check_cancelled();
        detail::Module module = detail::parse_luau(bytecode, context);
        result.detected_format = BytecodeFormat::Luau;
        context.check_cancelled();
        result.source = detail::emit_execution_stream(module, instructions, context);
        result.success = std::none_of(
            result.diagnostics.begin(),
            result.diagnostics.end(),
            [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; }
        );
    } catch (const detail::DecompileCancelled&) {
        append_cancelled_diagnostic(result);
    } catch (const detail::ParseError& error) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            error.code(),
            error.what(),
            error.offset(),
            static_cast<std::size_t>(-1),
            -1,
        });
    } catch (const std::bad_alloc&) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "memory.exhausted",
            "Memory allocation failed while processing the bytecode",
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
    } catch (const std::exception& error) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "internal.exception",
            std::string("Unexpected internal error: ") + error.what(),
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
    }
    return result;
}

DecompileResult decompile_luau_execution_stream_to(
    std::span<const std::uint8_t> bytecode,
    std::span<const ExecutionStreamInstruction> instructions,
    std::ostream& output,
    const DecompileOptions& requested_options
) {
    DecompileOptions options = requested_options;
    options.format = BytecodeFormat::Luau;

    DecompileResult result;
    detail::ParseContext context{options, result.diagnostics};
    if (bytecode.size() > options.limits.max_input_bytes) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "limit.input",
            "Input exceeds the configured maximum bytecode size",
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
        return result;
    }
    if (bytecode.empty()) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "input.empty",
            "Input bytecode is empty",
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
        return result;
    }

    try {
        context.check_cancelled();
        detail::Module module = detail::parse_luau(bytecode, context);
        result.detected_format = BytecodeFormat::Luau;
        context.check_cancelled();
        (void)detail::emit_execution_stream(module, instructions, context, &output);
        result.success = std::none_of(
            result.diagnostics.begin(),
            result.diagnostics.end(),
            [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; }
        );
    } catch (const detail::DecompileCancelled&) {
        append_cancelled_diagnostic(result);
    } catch (const detail::ParseError& error) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            error.code(),
            error.what(),
            error.offset(),
            static_cast<std::size_t>(-1),
            -1,
        });
    } catch (const std::bad_alloc&) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "memory.exhausted",
            "Memory allocation failed while processing the bytecode",
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
    } catch (const std::exception& error) {
        result.diagnostics.push_back(Diagnostic{
            DiagnosticSeverity::Error,
            "internal.exception",
            std::string("Unexpected internal error: ") + error.what(),
            0,
            static_cast<std::size_t>(-1),
            -1,
        });
    }
    return result;
}

} // namespace medal
