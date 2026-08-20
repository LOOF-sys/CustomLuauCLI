#include "Digest.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace digest
{
namespace
{
constexpr std::uint32_t rotr32(std::uint32_t value, int bits)
{
    return (value >> bits) | (value << (32 - bits));
}

constexpr std::uint32_t rotl32(std::uint32_t value, int bits)
{
    return (value << bits) | (value >> (32 - bits));
}

// Length padding shared by MD5 (little-endian length) and SHA-1/SHA-256
// (big-endian length).
std::vector<unsigned char> padMessage(std::string_view input, bool bigEndianLength)
{
    std::vector<unsigned char> data(input.begin(), input.end());
    const std::uint64_t bitLength = static_cast<std::uint64_t>(input.size()) * 8;
    data.push_back(0x80);
    while (data.size() % 64 != 56)
        data.push_back(0);
    for (int index = 0; index < 8; ++index)
    {
        const int shift = bigEndianLength ? (56 - index * 8) : (index * 8);
        data.push_back(static_cast<unsigned char>((bitLength >> shift) & 0xff));
    }
    return data;
}
} // namespace

std::string sha256(std::string_view input)
{
    static constexpr std::uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    };

    std::uint32_t h[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };

    const std::vector<unsigned char> data = padMessage(input, true);
    for (std::size_t offset = 0; offset < data.size(); offset += 64)
    {
        std::uint32_t w[64] = {};
        for (int index = 0; index < 16; ++index)
        {
            w[index] = (static_cast<std::uint32_t>(data[offset + index * 4]) << 24)
                | (static_cast<std::uint32_t>(data[offset + index * 4 + 1]) << 16)
                | (static_cast<std::uint32_t>(data[offset + index * 4 + 2]) << 8)
                | static_cast<std::uint32_t>(data[offset + index * 4 + 3]);
        }
        for (int index = 16; index < 64; ++index)
        {
            const std::uint32_t s0 = rotr32(w[index - 15], 7) ^ rotr32(w[index - 15], 18) ^ (w[index - 15] >> 3);
            const std::uint32_t s1 = rotr32(w[index - 2], 17) ^ rotr32(w[index - 2], 19) ^ (w[index - 2] >> 10);
            w[index] = w[index - 16] + s0 + w[index - 7] + s1;
        }

        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        std::uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int index = 0; index < 64; ++index)
        {
            const std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            const std::uint32_t ch = (e & f) ^ (~e & g);
            const std::uint32_t temp1 = hh + s1 + ch + k[index] + w[index];
            const std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + maj;
            hh = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    std::string out(32, '\0');
    for (int index = 0; index < 8; ++index)
    {
        out[index * 4] = static_cast<char>((h[index] >> 24) & 0xff);
        out[index * 4 + 1] = static_cast<char>((h[index] >> 16) & 0xff);
        out[index * 4 + 2] = static_cast<char>((h[index] >> 8) & 0xff);
        out[index * 4 + 3] = static_cast<char>(h[index] & 0xff);
    }
    return out;
}

std::string sha1(std::string_view input)
{
    std::uint32_t h[5] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};

    const std::vector<unsigned char> data = padMessage(input, true);
    for (std::size_t offset = 0; offset < data.size(); offset += 64)
    {
        std::uint32_t w[80] = {};
        for (int index = 0; index < 16; ++index)
        {
            w[index] = (static_cast<std::uint32_t>(data[offset + index * 4]) << 24)
                | (static_cast<std::uint32_t>(data[offset + index * 4 + 1]) << 16)
                | (static_cast<std::uint32_t>(data[offset + index * 4 + 2]) << 8)
                | static_cast<std::uint32_t>(data[offset + index * 4 + 3]);
        }
        for (int index = 16; index < 80; ++index)
            w[index] = rotl32(w[index - 3] ^ w[index - 8] ^ w[index - 14] ^ w[index - 16], 1);

        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int index = 0; index < 80; ++index)
        {
            std::uint32_t f = 0;
            std::uint32_t k = 0;
            if (index < 20) { f = (b & c) | (~b & d); k = 0x5a827999; }
            else if (index < 40) { f = b ^ c ^ d; k = 0x6ed9eba1; }
            else if (index < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc; }
            else { f = b ^ c ^ d; k = 0xca62c1d6; }

            const std::uint32_t temp = rotl32(a, 5) + f + e + k + w[index];
            e = d; d = c; c = rotl32(b, 30); b = a; a = temp;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }

    std::string out(20, '\0');
    for (int index = 0; index < 5; ++index)
    {
        out[index * 4] = static_cast<char>((h[index] >> 24) & 0xff);
        out[index * 4 + 1] = static_cast<char>((h[index] >> 16) & 0xff);
        out[index * 4 + 2] = static_cast<char>((h[index] >> 8) & 0xff);
        out[index * 4 + 3] = static_cast<char>(h[index] & 0xff);
    }
    return out;
}

std::string md5(std::string_view input)
{
    static constexpr std::uint32_t s[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
    };
    static constexpr std::uint32_t k[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
    };

    std::uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};

    const std::vector<unsigned char> data = padMessage(input, false);
    for (std::size_t offset = 0; offset < data.size(); offset += 64)
    {
        std::uint32_t m[16] = {};
        for (int index = 0; index < 16; ++index)
        {
            m[index] = static_cast<std::uint32_t>(data[offset + index * 4])
                | (static_cast<std::uint32_t>(data[offset + index * 4 + 1]) << 8)
                | (static_cast<std::uint32_t>(data[offset + index * 4 + 2]) << 16)
                | (static_cast<std::uint32_t>(data[offset + index * 4 + 3]) << 24);
        }

        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (int index = 0; index < 64; ++index)
        {
            std::uint32_t f = 0;
            int g = 0;
            if (index < 16) { f = (b & c) | (~b & d); g = index; }
            else if (index < 32) { f = (d & b) | (~d & c); g = (5 * index + 1) % 16; }
            else if (index < 48) { f = b ^ c ^ d; g = (3 * index + 5) % 16; }
            else { f = c ^ (b | ~d); g = (7 * index) % 16; }

            f = f + a + k[index] + m[g];
            a = d; d = c; c = b;
            b = b + rotl32(f, static_cast<int>(s[index]));
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    }

    std::string out(16, '\0');
    for (int index = 0; index < 4; ++index)
    {
        out[index * 4] = static_cast<char>(h[index] & 0xff);
        out[index * 4 + 1] = static_cast<char>((h[index] >> 8) & 0xff);
        out[index * 4 + 2] = static_cast<char>((h[index] >> 16) & 0xff);
        out[index * 4 + 3] = static_cast<char>((h[index] >> 24) & 0xff);
    }
    return out;
}

std::string toHex(std::string_view raw)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char value : raw)
    {
        out.push_back(digits[value >> 4]);
        out.push_back(digits[value & 15]);
    }
    return out;
}

std::string base64Encode(std::string_view input)
{
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((input.size() + 2) / 3) * 4);

    std::size_t index = 0;
    while (index + 2 < input.size())
    {
        const std::uint32_t triple = (static_cast<unsigned char>(input[index]) << 16)
            | (static_cast<unsigned char>(input[index + 1]) << 8)
            | static_cast<unsigned char>(input[index + 2]);
        out.push_back(alphabet[(triple >> 18) & 63]);
        out.push_back(alphabet[(triple >> 12) & 63]);
        out.push_back(alphabet[(triple >> 6) & 63]);
        out.push_back(alphabet[triple & 63]);
        index += 3;
    }

    if (index + 1 == input.size())
    {
        const std::uint32_t triple = static_cast<unsigned char>(input[index]) << 16;
        out.push_back(alphabet[(triple >> 18) & 63]);
        out.push_back(alphabet[(triple >> 12) & 63]);
        out.push_back('=');
        out.push_back('=');
    }
    else if (index + 2 == input.size())
    {
        const std::uint32_t triple = (static_cast<unsigned char>(input[index]) << 16)
            | (static_cast<unsigned char>(input[index + 1]) << 8);
        out.push_back(alphabet[(triple >> 18) & 63]);
        out.push_back(alphabet[(triple >> 12) & 63]);
        out.push_back(alphabet[(triple >> 6) & 63]);
        out.push_back('=');
    }

    return out;
}

std::optional<std::string> base64Decode(std::string_view input)
{
    const auto value = [](char symbol) -> int {
        if (symbol >= 'A' && symbol <= 'Z') return symbol - 'A';
        if (symbol >= 'a' && symbol <= 'z') return symbol - 'a' + 26;
        if (symbol >= '0' && symbol <= '9') return symbol - '0' + 52;
        if (symbol == '+') return 62;
        if (symbol == '/') return 63;
        return -1;
    };

    std::string out;
    std::uint32_t accumulator = 0;
    int bits = 0;
    for (char symbol : input)
    {
        if (symbol == '=' || symbol == '\n' || symbol == '\r' || symbol == ' ' || symbol == '\t')
            continue;
        const int decoded = value(symbol);
        if (decoded < 0)
            return std::nullopt;
        accumulator = (accumulator << 6) | static_cast<std::uint32_t>(decoded);
        bits += 6;
        if (bits >= 8)
        {
            bits -= 8;
            out.push_back(static_cast<char>((accumulator >> bits) & 0xff));
        }
    }
    return out;
}
} // namespace digest
