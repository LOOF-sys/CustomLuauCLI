#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace digest
{
// Real implementations, not stand-ins: EncodingService:ComputeStringHash is
// routinely compared against a digest produced elsewhere, so a placeholder
// would be worse than an error.
[[nodiscard]] std::string sha256(std::string_view input);
[[nodiscard]] std::string sha1(std::string_view input);
[[nodiscard]] std::string md5(std::string_view input);

// Lowercase hex of the raw digest.
[[nodiscard]] std::string toHex(std::string_view raw);

[[nodiscard]] std::string base64Encode(std::string_view input);
[[nodiscard]] std::optional<std::string> base64Decode(std::string_view input);
} // namespace digest
