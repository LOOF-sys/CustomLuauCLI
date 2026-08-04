#include "internal.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <limits>
#include <sstream>
#include <unordered_set>

namespace medal::detail {

std::string escape_lua_string(std::string_view value) {
    const auto utf8_sequence_length = [&](std::size_t offset) -> std::size_t {
        const auto byte = [&](std::size_t index) {
            return static_cast<unsigned char>(value[offset + index]);
        };
        const auto continuation = [&](std::size_t index) {
            const auto current = byte(index);
            return current >= 0x80U && current <= 0xbfU;
        };

        const auto first = byte(0);
        if (first >= 0xc2U && first <= 0xdfU) {
            return offset + 2 <= value.size() && continuation(1) ? 2 : 0;
        }
        if (first >= 0xe0U && first <= 0xefU) {
            if (offset + 3 > value.size() || !continuation(2)) return 0;
            const auto second = byte(1);
            if (first == 0xe0U) return second >= 0xa0U && second <= 0xbfU ? 3 : 0;
            if (first == 0xedU) return second >= 0x80U && second <= 0x9fU ? 3 : 0;
            return continuation(1) ? 3 : 0;
        }
        if (first >= 0xf0U && first <= 0xf4U) {
            if (offset + 4 > value.size() || !continuation(2) || !continuation(3)) return 0;
            const auto second = byte(1);
            if (first == 0xf0U) return second >= 0x90U && second <= 0xbfU ? 4 : 0;
            if (first == 0xf4U) return second >= 0x80U && second <= 0x8fU ? 4 : 0;
            return continuation(1) ? 4 : 0;
        }
        return 0;
    };

    std::string output;
    output.reserve(value.size() + 2);
    output.push_back('"');

    for (std::size_t index = 0; index < value.size(); ++index) {
        const auto ch = static_cast<unsigned char>(value[index]);
        switch (ch) {
        case '\\': output += "\\\\"; break;
        case '"': output += "\\\""; break;
        case '\a': output += "\\a"; break;
        case '\b': output += "\\b"; break;
        case '\f': output += "\\f"; break;
        case '\n': output += "\\n"; break;
        case '\r': output += "\\r"; break;
        case '\t': output += "\\t"; break;
        case '\v': output += "\\v"; break;
        default:
            if (ch >= 0x20U && ch <= 0x7eU) {
                output.push_back(static_cast<char>(ch));
            } else if (ch >= 0x80U) {
                // Luau and Lua source files are byte strings and accept valid
                // UTF-8 directly. Preserve valid sequences for readable output
                // while retaining decimal escapes for malformed/arbitrary bytes.
                const std::size_t length = utf8_sequence_length(index);
                if (length != 0) {
                    output.append(value.substr(index, length));
                    index += length - 1;
                    break;
                }

                output.push_back('\\');
                output.push_back(static_cast<char>('0' + (ch / 100U)));
                output.push_back(static_cast<char>('0' + ((ch / 10U) % 10U)));
                output.push_back(static_cast<char>('0' + (ch % 10U)));
            } else {
                // Lua 5.1 does not support \\xHH escapes. A fixed-width decimal
                // escape is accepted by Lua 5.1 and Luau and cannot consume
                // following digits.
                output.push_back('\\');
                output.push_back(static_cast<char>('0' + (ch / 100U)));
                output.push_back(static_cast<char>('0' + ((ch / 10U) % 10U)));
                output.push_back(static_cast<char>('0' + (ch % 10U)));
            }
            break;
        }
    }

    output.push_back('"');
    return output;
}

std::string format_number(double value) {
    if (std::isnan(value)) {
        return "(0/0)";
    }
    if (std::isinf(value)) {
        return value < 0 ? "(-1/0)" : "(1/0)";
    }
    if (value == 0.0 && std::signbit(value)) {
        return "-0.0";
    }

    std::array<char, 128> buffer{};
    // The no-precision overload produces the shortest representation that
    // round-trips to the same double.  max_digits10 is exact but needlessly
    // turns ordinary source literals such as 0.05 into
    // 0.050000000000000003.
    const auto result = std::to_chars(
        buffer.data(),
        buffer.data() + buffer.size(),
        value,
        std::chars_format::general
    );
    if (result.ec == std::errc{}) {
        std::string text(buffer.data(), result.ptr);
        if (text.find_first_of(".eE") == std::string::npos) {
            // Keep integers concise. This is source code, not a type-preserving serializer.
            return text;
        }
        return text;
    }

    std::ostringstream stream;
    stream << std::setprecision(std::numeric_limits<double>::max_digits10) << value;
    return stream.str();
}

bool is_lua_identifier(std::string_view value) {
    if (value.empty()) {
        return false;
    }

    const auto first = static_cast<unsigned char>(value.front());
    if (!(first == '_' || (first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z'))) {
        return false;
    }
    for (const char raw_ch : value.substr(1)) {
        const auto ch = static_cast<unsigned char>(raw_ch);
        if (!(ch == '_' || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9'))) {
            return false;
        }
    }

    static const std::unordered_set<std::string_view> keywords{
        "and", "break", "do", "else", "elseif", "end", "false", "for", "function",
        "if", "in", "local", "nil", "not", "or", "repeat", "return", "then", "true",
        "until", "while", "continue", "type", "export"
    };
    return !keywords.contains(value);
}

std::string sanitize_identifier(std::string_view value, std::string_view fallback) {
    if (is_lua_identifier(value)) {
        return std::string(value);
    }

    std::string output;
    output.reserve(value.size() + 1);
    for (std::size_t i = 0; i < value.size(); ++i) {
        const auto ch = static_cast<unsigned char>(value[i]);
        const bool valid = ch == '_' || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (i != 0 && ch >= '0' && ch <= '9');
        output.push_back(valid ? static_cast<char>(ch) : '_');
    }

    if (output.empty() || !is_lua_identifier(output)) {
        output = std::string(fallback);
    }
    return output;
}

} // namespace medal::detail
