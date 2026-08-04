#include <medal/decompiler.hpp>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: medal-library-example <bytecode-file>\n";
        return 2;
    }

    std::ifstream input(argv[1], std::ios::binary);
    if (!input) {
        std::cerr << "unable to open '" << argv[1] << "'\n";
        return 2;
    }

    const std::vector<std::uint8_t> bytes{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()
    };

    medal::DecompileOptions options;
    options.format = medal::BytecodeFormat::Auto;
    options.output_mode = medal::OutputMode::Both;

    const medal::DecompileResult result = medal::decompile(bytes, options);
    for (const auto& diagnostic : result.diagnostics) {
        std::cerr << medal::severity_name(diagnostic.severity) << " ["
                  << diagnostic.code << "]: " << diagnostic.message << '\n';
    }

    if (!result.success) {
        return 1;
    }

    std::cout << result.source;
    if (!result.disassembly.empty()) {
        std::cout << "\n-- Disassembly ----------------------------------------\n"
                  << result.disassembly;
    }
    return 0;
}
