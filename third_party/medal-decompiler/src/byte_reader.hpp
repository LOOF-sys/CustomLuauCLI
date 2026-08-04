#pragma once

#include "internal.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <type_traits>

namespace medal::detail {

class ByteReader {
public:
    explicit ByteReader(std::span<const std::uint8_t> bytes, Endian endian = Endian::Little)
        : bytes_(bytes), endian_(endian) {}

    [[nodiscard]] std::size_t offset() const noexcept { return offset_; }
    [[nodiscard]] std::size_t remaining() const noexcept { return bytes_.size() - offset_; }
    [[nodiscard]] bool empty() const noexcept { return offset_ == bytes_.size(); }
    [[nodiscard]] std::span<const std::uint8_t> remaining_span() const noexcept {
        return bytes_.subspan(offset_);
    }

    void set_endian(Endian endian) noexcept { endian_ = endian; }
    [[nodiscard]] Endian endian() const noexcept { return endian_; }

    void seek(std::size_t position) {
        if (position > bytes_.size()) {
            fail("reader.seek", "Attempted to seek beyond the end of the input");
        }
        offset_ = position;
    }

    void skip(std::size_t count) {
        require(count, "skipping bytes");
        offset_ += count;
    }

    [[nodiscard]] std::uint8_t u8() {
        require(1, "reading an 8-bit value");
        return bytes_[offset_++];
    }

    [[nodiscard]] std::int8_t i8() { return static_cast<std::int8_t>(u8()); }

    [[nodiscard]] std::uint16_t u16() { return read_integer<std::uint16_t>(); }
    [[nodiscard]] std::int16_t i16() { return std::bit_cast<std::int16_t>(u16()); }
    [[nodiscard]] std::uint32_t u32() { return read_integer<std::uint32_t>(); }
    [[nodiscard]] std::int32_t i32() { return std::bit_cast<std::int32_t>(u32()); }
    [[nodiscard]] std::uint64_t u64() { return read_integer<std::uint64_t>(); }
    [[nodiscard]] std::int64_t i64() { return std::bit_cast<std::int64_t>(u64()); }

    [[nodiscard]] std::uint64_t unsigned_width(std::uint8_t width) {
        switch (width) {
        case 1: return u8();
        case 2: return u16();
        case 4: return u32();
        case 8: return u64();
        default:
            fail("reader.width", "Unsupported integer width " + std::to_string(width));
        }
    }

    [[nodiscard]] std::int64_t signed_width(std::uint8_t width) {
        switch (width) {
        case 1: return i8();
        case 2: return i16();
        case 4: return i32();
        case 8: return i64();
        default:
            fail("reader.width", "Unsupported signed integer width " + std::to_string(width));
        }
    }

    [[nodiscard]] float f32() {
        return std::bit_cast<float>(u32());
    }

    [[nodiscard]] double f64() {
        return std::bit_cast<double>(u64());
    }

    [[nodiscard]] std::uint64_t uleb128(std::size_t max_bytes = 10) {
        const auto start = offset_;
        std::uint64_t value = 0;
        unsigned shift = 0;
        for (std::size_t i = 0; i < max_bytes; ++i) {
            const auto byte = u8();
            const auto payload = static_cast<std::uint64_t>(byte & 0x7fU);
            if (shift >= 64 || payload > (std::numeric_limits<std::uint64_t>::max() >> shift)) {
                throw ParseError("reader.varint_overflow", "ULEB128 value overflows 64 bits", start);
            }
            value |= payload << shift;
            if ((byte & 0x80U) == 0) {
                return value;
            }
            shift += 7;
        }
        throw ParseError("reader.varint_too_long", "ULEB128 value is too long", start);
    }

    [[nodiscard]] std::size_t usize_uleb(std::size_t max_value, std::string_view what) {
        const auto start = offset_;
        const auto value = uleb128();
        if (value > max_value || value > std::numeric_limits<std::size_t>::max()) {
            throw ParseError(
                "limit.count",
                std::string(what) + " count exceeds the configured limit",
                start
            );
        }
        return static_cast<std::size_t>(value);
    }

    [[nodiscard]] std::span<const std::uint8_t> bytes(std::size_t count) {
        require(count, "reading a byte sequence");
        const auto result = bytes_.subspan(offset_, count);
        offset_ += count;
        return result;
    }

    [[nodiscard]] std::string string_bytes(std::size_t count) {
        const auto data = bytes(count);
        return std::string(reinterpret_cast<const char*>(data.data()), data.size());
    }

    void expect(std::span<const std::uint8_t> expected, std::string_view description) {
        const auto start = offset_;
        const auto actual = bytes(expected.size());
        if (!std::equal(actual.begin(), actual.end(), expected.begin(), expected.end())) {
            throw ParseError(
                "reader.signature",
                "Invalid " + std::string(description),
                start
            );
        }
    }

private:
    template <typename T>
    [[nodiscard]] T read_integer() {
        static_assert(std::is_unsigned_v<T>);
        require(sizeof(T), "reading an integer");
        std::uint64_t raw{};
        if (endian_ == Endian::Little) {
            for (std::size_t i = 0; i < sizeof(T); ++i) {
                raw |= static_cast<std::uint64_t>(bytes_[offset_ + i]) << (i * 8U);
            }
        } else {
            for (std::size_t i = 0; i < sizeof(T); ++i) {
                raw = (raw << 8U) | static_cast<std::uint64_t>(bytes_[offset_ + i]);
            }
        }
        offset_ += sizeof(T);
        return static_cast<T>(raw);
    }

    void require(std::size_t count, std::string_view operation) const {
        if (count > bytes_.size() - offset_) {
            throw ParseError(
                "reader.truncated",
                "Unexpected end of input while " + std::string(operation),
                offset_
            );
        }
    }

    [[noreturn]] void fail(std::string code, std::string message) const {
        throw ParseError(std::move(code), std::move(message), offset_);
    }

    std::span<const std::uint8_t> bytes_;
    std::size_t offset_{};
    Endian endian_{Endian::Little};
};

} // namespace medal::detail
