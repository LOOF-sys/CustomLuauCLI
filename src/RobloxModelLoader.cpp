#include "RobloxModelLoader.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <utility>

#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#elif defined(__unix__) || defined(__APPLE__)
#include <dlfcn.h>
#endif

namespace roblox
{
namespace
{
class ParseFailure final : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

class Reader
{
public:
    Reader(std::span<const std::uint8_t> bytes, std::string_view context)
        : bytes_(bytes)
        , context_(context)
    {
    }

    [[nodiscard]] std::size_t offset() const noexcept { return offset_; }
    [[nodiscard]] std::size_t remaining() const noexcept { return bytes_.size() - offset_; }
    [[nodiscard]] bool empty() const noexcept { return offset_ == bytes_.size(); }

    [[nodiscard]] std::uint8_t u8()
    {
        require(1);
        return bytes_[offset_++];
    }

    [[nodiscard]] std::uint16_t u16()
    {
        require(2);
        const std::uint16_t value = static_cast<std::uint16_t>(bytes_[offset_]) |
            (static_cast<std::uint16_t>(bytes_[offset_ + 1]) << 8u);
        offset_ += 2;
        return value;
    }

    [[nodiscard]] std::uint32_t u32()
    {
        require(4);
        std::uint32_t value = 0;
        for (unsigned i = 0; i < 4; ++i)
            value |= static_cast<std::uint32_t>(bytes_[offset_ + i]) << (i * 8u);
        offset_ += 4;
        return value;
    }

    [[nodiscard]] std::uint64_t u64()
    {
        require(8);
        std::uint64_t value = 0;
        for (unsigned i = 0; i < 8; ++i)
            value |= static_cast<std::uint64_t>(bytes_[offset_ + i]) << (i * 8u);
        offset_ += 8;
        return value;
    }

    [[nodiscard]] float f32()
    {
        return std::bit_cast<float>(u32());
    }

    [[nodiscard]] double f64()
    {
        return std::bit_cast<double>(u64());
    }

    [[nodiscard]] std::span<const std::uint8_t> bytes(std::size_t count)
    {
        require(count);
        const std::span<const std::uint8_t> result = bytes_.subspan(offset_, count);
        offset_ += count;
        return result;
    }

    [[nodiscard]] std::string string32(std::size_t maxBytes)
    {
        const std::uint32_t size = u32();
        if (size > maxBytes)
            fail("string exceeds configured size limit");
        const auto data = bytes(size);
        return std::string(reinterpret_cast<const char*>(data.data()), data.size());
    }

    void skip(std::size_t count)
    {
        (void)bytes(count);
    }

    void seek(std::size_t offset)
    {
        if (offset > bytes_.size())
            fail("seek is outside the input");
        offset_ = offset;
    }

    [[noreturn]] void fail(std::string_view message) const
    {
        throw ParseFailure(std::string(context_) + " at byte " + std::to_string(offset_) + ": " + std::string(message));
    }

private:
    void require(std::size_t count) const
    {
        if (count > bytes_.size() - offset_)
            fail("unexpected end of input");
    }

    std::span<const std::uint8_t> bytes_;
    std::string context_;
    std::size_t offset_ = 0;
};

[[nodiscard]] std::vector<std::uint8_t> readFile(const std::filesystem::path& path, const ModelLoadOptions& options)
{
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream)
        throw ParseFailure("unable to open model file: " + path.string());

    const std::streamoff length = stream.tellg();
    if (length < 0)
        throw ParseFailure("unable to determine model file size: " + path.string());
    if (static_cast<std::uint64_t>(length) > options.maxFileBytes)
        throw ParseFailure("model file exceeds the configured file-size limit");

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    stream.seekg(0, std::ios::beg);
    if (!bytes.empty() && !stream.read(reinterpret_cast<char*>(bytes.data()), length))
        throw ParseFailure("unable to read model file: " + path.string());
    return bytes;
}

[[nodiscard]] std::vector<std::uint8_t> decompressLz4(
    std::span<const std::uint8_t> input,
    std::size_t expectedSize
)
{
    std::vector<std::uint8_t> output(expectedSize);
    std::size_t source = 0;
    std::size_t destination = 0;

    auto readLength = [&](std::size_t initial) {
        std::size_t length = initial;
        if (initial == 15)
        {
            for (;;)
            {
                if (source >= input.size())
                    throw ParseFailure("truncated LZ4 length");
                const std::uint8_t extension = input[source++];
                if (length > std::numeric_limits<std::size_t>::max() - extension)
                    throw ParseFailure("LZ4 length overflow");
                length += extension;
                if (extension != 255)
                    break;
            }
        }
        return length;
    };

    while (source < input.size())
    {
        const std::uint8_t token = input[source++];
        const std::size_t literalLength = readLength(token >> 4u);
        if (literalLength > input.size() - source || literalLength > output.size() - destination)
            throw ParseFailure("invalid LZ4 literal length");

        std::copy_n(input.begin() + static_cast<std::ptrdiff_t>(source), literalLength,
            output.begin() + static_cast<std::ptrdiff_t>(destination));
        source += literalLength;
        destination += literalLength;

        if (source == input.size())
            break;
        if (source + 2 > input.size())
            throw ParseFailure("truncated LZ4 match offset");

        const std::size_t offset = static_cast<std::size_t>(input[source]) |
            (static_cast<std::size_t>(input[source + 1]) << 8u);
        source += 2;
        if (offset == 0 || offset > destination)
            throw ParseFailure("invalid LZ4 match offset");

        const std::size_t matchLength = readLength(token & 0x0fu) + 4;
        if (matchLength > output.size() - destination)
            throw ParseFailure("invalid LZ4 match length");

        for (std::size_t i = 0; i < matchLength; ++i)
            output[destination + i] = output[destination - offset + i];
        destination += matchLength;
    }

    if (destination != output.size())
        throw ParseFailure("LZ4 output size does not match the chunk header");
    return output;
}

[[nodiscard]] bool isZstd(std::span<const std::uint8_t> input)
{
    return input.size() >= 4 && input[0] == 0x28 && input[1] == 0xb5 && input[2] == 0x2f && input[3] == 0xfd;
}

[[nodiscard]] std::vector<std::uint8_t> decompressZstd(
    std::span<const std::uint8_t> input,
    std::size_t expectedSize
)
{
    using DecompressFn = std::size_t (*)(void*, std::size_t, const void*, std::size_t);
    using IsErrorFn = unsigned (*)(std::size_t);
    using ErrorNameFn = const char* (*)(std::size_t);

    DecompressFn decompress = nullptr;
    IsErrorFn isError = nullptr;
    ErrorNameFn errorName = nullptr;

#if defined(_WIN32)
    HMODULE library = LoadLibraryW(L"libzstd.dll");
    if (!library)
        library = LoadLibraryW(L"zstd.dll");
    const auto closeLibrary = [&]() {
        if (library)
            FreeLibrary(library);
    };
    if (library)
    {
        decompress = reinterpret_cast<DecompressFn>(GetProcAddress(library, "ZSTD_decompress"));
        isError = reinterpret_cast<IsErrorFn>(GetProcAddress(library, "ZSTD_isError"));
        errorName = reinterpret_cast<ErrorNameFn>(GetProcAddress(library, "ZSTD_getErrorName"));
    }
#elif defined(__unix__) || defined(__APPLE__)
    void* library = dlopen("libzstd.so.1", RTLD_NOW | RTLD_LOCAL);
#if defined(__APPLE__)
    if (!library)
        library = dlopen("libzstd.dylib", RTLD_NOW | RTLD_LOCAL);
#endif
    const auto closeLibrary = [&]() {
        if (library)
            dlclose(library);
    };
    if (library)
    {
        decompress = reinterpret_cast<DecompressFn>(dlsym(library, "ZSTD_decompress"));
        isError = reinterpret_cast<IsErrorFn>(dlsym(library, "ZSTD_isError"));
        errorName = reinterpret_cast<ErrorNameFn>(dlsym(library, "ZSTD_getErrorName"));
    }
#else
    const auto closeLibrary = []() {};
#endif

    if (!decompress || !isError)
    {
        closeLibrary();
        throw ParseFailure("this RBXM uses Zstandard compression, but a zstd runtime library was not found");
    }

    std::vector<std::uint8_t> output(expectedSize);
    const std::size_t result = decompress(output.data(), output.size(), input.data(), input.size());
    if (isError(result) != 0 || result != expectedSize)
    {
        const std::string detail = errorName && isError(result) != 0 ? errorName(result) : "unexpected decompressed size";
        closeLibrary();
        throw ParseFailure("Zstandard decompression failed: " + detail);
    }
    closeLibrary();
    return output;
}

[[nodiscard]] std::vector<std::uint32_t> readInterleavedU32(Reader& reader, std::size_t count)
{
    if (count > std::numeric_limits<std::size_t>::max() / 4)
        reader.fail("interleaved integer count overflows address space");
    const auto raw = reader.bytes(count * 4);
    std::vector<std::uint32_t> values(count, 0);
    for (std::size_t byte = 0; byte < 4; ++byte)
    {
        for (std::size_t index = 0; index < count; ++index)
            values[index] = (values[index] << 8u) | raw[byte * count + index];
    }
    return values;
}

[[nodiscard]] std::vector<std::uint64_t> readInterleavedU64(Reader& reader, std::size_t count)
{
    if (count > std::numeric_limits<std::size_t>::max() / 8)
        reader.fail("interleaved 64-bit integer count overflows address space");
    const auto raw = reader.bytes(count * 8);
    std::vector<std::uint64_t> values(count, 0);
    for (std::size_t byte = 0; byte < 8; ++byte)
    {
        for (std::size_t index = 0; index < count; ++index)
            values[index] = (values[index] << 8u) | raw[byte * count + index];
    }
    return values;
}

[[nodiscard]] std::int32_t decodeZigZag32(std::uint32_t value)
{
    return static_cast<std::int32_t>((value >> 1u) ^ (0u - (value & 1u)));
}

[[nodiscard]] std::int64_t decodeZigZag64(std::uint64_t value)
{
    return static_cast<std::int64_t>((value >> 1u) ^ (0ull - (value & 1ull)));
}

[[nodiscard]] double decodeRobloxFloat(std::uint32_t encoded)
{
    const std::uint32_t bits = std::rotr(encoded, 1);
    return static_cast<double>(std::bit_cast<float>(bits));
}

[[nodiscard]] std::vector<double> readFloatArray(Reader& reader, std::size_t count)
{
    std::vector<std::uint32_t> encoded = readInterleavedU32(reader, count);
    std::vector<double> result;
    result.reserve(count);
    for (std::uint32_t value : encoded)
        result.push_back(decodeRobloxFloat(value));
    return result;
}

[[nodiscard]] std::vector<std::int32_t> readInt32Array(Reader& reader, std::size_t count)
{
    std::vector<std::uint32_t> encoded = readInterleavedU32(reader, count);
    std::vector<std::int32_t> result;
    result.reserve(count);
    for (std::uint32_t value : encoded)
        result.push_back(decodeZigZag32(value));
    return result;
}

[[nodiscard]] std::vector<std::int64_t> readInt64Array(Reader& reader, std::size_t count)
{
    std::vector<std::uint64_t> encoded = readInterleavedU64(reader, count);
    std::vector<std::int64_t> result;
    result.reserve(count);
    for (std::uint64_t value : encoded)
        result.push_back(decodeZigZag64(value));
    return result;
}

[[nodiscard]] std::vector<std::int32_t> readReferents(Reader& reader, std::size_t count)
{
    std::vector<std::int32_t> deltas = readInt32Array(reader, count);
    std::int64_t current = 0;
    for (std::int32_t& delta : deltas)
    {
        current += delta;
        if (current < std::numeric_limits<std::int32_t>::min() || current > std::numeric_limits<std::int32_t>::max())
            reader.fail("referent delta overflow");
        delta = static_cast<std::int32_t>(current);
    }
    return deltas;
}

[[nodiscard]] CFrame orientationFromId(std::uint8_t id)
{
    // Roblox encodes one of 24 orthonormal axis-aligned rotations as (xNormal * 6 + yNormal + 1).
    static constexpr std::array<Vector3, 6> normals = {
        Vector3{1, 0, 0}, Vector3{0, 1, 0}, Vector3{0, 0, 1},
        Vector3{-1, 0, 0}, Vector3{0, -1, 0}, Vector3{0, 0, -1},
    };
    if (id == 0)
        return {};

    const unsigned packed = id - 1u;
    const unsigned xIndex = packed / 6u;
    const unsigned yIndex = packed % 6u;
    if (xIndex >= normals.size() || yIndex >= normals.size())
        return {};

    const Vector3 x = normals[xIndex];
    const Vector3 y = normals[yIndex];
    const double dot = x.x * y.x + x.y * y.y + x.z * y.z;
    if (std::abs(dot) > 0.5)
        return {};
    const Vector3 z{
        x.y * y.z - x.z * y.y,
        x.z * y.x - x.x * y.z,
        x.x * y.y - x.y * y.x,
    };

    CFrame frame;
    frame.rotation = {
        x.x, y.x, z.x,
        x.y, y.y, z.y,
        x.z, y.z, z.z,
    };
    return frame;
}

struct BinaryClass
{
    std::uint32_t id = 0;
    std::string name;
    std::vector<std::int32_t> referents;
    std::vector<std::shared_ptr<Instance>> instances;
};

struct BinaryState
{
    DataModel& dataModel;
    const ModelLoadOptions& options;
    std::unordered_map<std::uint32_t, BinaryClass> classes;
    std::unordered_map<std::int32_t, std::shared_ptr<Instance>> byReferent;
    std::unordered_map<std::uint32_t, std::string> sharedStrings;
    std::unordered_map<std::int32_t, std::int32_t> parentByChild;
    std::vector<std::string> warnings;
    std::size_t instanceCount = 0;
};

void parseInst(BinaryState& state, std::span<const std::uint8_t> bytes)
{
    Reader reader(bytes, "INST chunk");
    const std::uint32_t classId = reader.u32();
    BinaryClass value;
    value.id = classId;
    value.name = reader.string32(state.options.maxStringBytes);
    const std::uint8_t format = reader.u8();
    const std::uint32_t count32 = reader.u32();
    const std::size_t count = count32;
    if (count > state.options.maxInstances - state.instanceCount)
        reader.fail("instance count exceeds the configured limit");

    value.referents = readReferents(reader, count);
    if (format == 1)
    {
        // Service markers are one byte per object. Service identity is already represented by class/name.
        reader.skip(count);
    }
    else if (format != 0)
    {
        state.warnings.push_back("INST class " + value.name + " uses unknown object format " + std::to_string(format));
    }

    value.instances.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        std::shared_ptr<Instance> instance = state.dataModel.createInstance(value.name);
        value.instances.push_back(instance);
        if (!state.byReferent.emplace(value.referents[i], instance).second)
            reader.fail("duplicate instance referent " + std::to_string(value.referents[i]));
    }
    state.instanceCount += count;
    if (!state.classes.emplace(classId, std::move(value)).second)
        reader.fail("duplicate class identifier " + std::to_string(classId));
}

void assignValues(BinaryClass& klass, std::string_view name, std::vector<Value> values)
{
    if (values.size() != klass.instances.size())
        throw ParseFailure("PROP chunk produced the wrong number of values");

    for (std::size_t i = 0; i < values.size(); ++i)
    {
        if (name == "Name")
            klass.instances[i]->setName(valueToString(values[i]));
        else if (name == "Archivable")
            klass.instances[i]->setArchivable(valueToBoolean(values[i], true));
        else
            klass.instances[i]->setProperty(std::string(name), std::move(values[i]));
    }
}

std::vector<Value> readPropertyValues(
    BinaryState& state,
    Reader& reader,
    std::uint8_t type,
    std::size_t count,
    std::string_view propertyName
)
{
    std::vector<Value> values(count);
    switch (type)
    {
    case 0x01: // String / BinaryString / ProtectedString / Content
        for (Value& value : values)
            value = reader.string32(state.options.maxStringBytes);
        break;
    case 0x02: // Bool
        for (Value& value : values)
            value = reader.u8() != 0;
        break;
    case 0x03: // Int32
    {
        const auto source = readInt32Array(reader, count);
        for (std::size_t i = 0; i < count; ++i) values[i] = static_cast<std::int64_t>(source[i]);
        break;
    }
    case 0x04: // Float32
    {
        const auto source = readFloatArray(reader, count);
        for (std::size_t i = 0; i < count; ++i) values[i] = source[i];
        break;
    }
    case 0x05: // Float64, sequential little endian
        for (Value& value : values) value = reader.f64();
        break;
    case 0x06: // UDim
    {
        const auto scales = readFloatArray(reader, count);
        const auto offsets = readInt32Array(reader, count);
        for (std::size_t i = 0; i < count; ++i) values[i] = UDim{scales[i], offsets[i]};
        break;
    }
    case 0x07: // UDim2
    {
        const auto xs = readFloatArray(reader, count);
        const auto xo = readInt32Array(reader, count);
        const auto ys = readFloatArray(reader, count);
        const auto yo = readInt32Array(reader, count);
        for (std::size_t i = 0; i < count; ++i) values[i] = UDim2{{xs[i], xo[i]}, {ys[i], yo[i]}};
        break;
    }
    case 0x08: // Ray: origin + direction Vector3
    {
        const auto ox = readFloatArray(reader, count), oy = readFloatArray(reader, count), oz = readFloatArray(reader, count);
        const auto dx = readFloatArray(reader, count), dy = readFloatArray(reader, count), dz = readFloatArray(reader, count);
        for (std::size_t i = 0; i < count; ++i)
            values[i] = std::string("Ray(") + std::to_string(ox[i]) + "," + std::to_string(oy[i]) + "," + std::to_string(oz[i]) + ";" +
                std::to_string(dx[i]) + "," + std::to_string(dy[i]) + "," + std::to_string(dz[i]) + ")";
        break;
    }
    case 0x09: // Faces bit mask
    case 0x0a: // Axes bit mask
        for (Value& value : values) value = static_cast<std::int64_t>(reader.u8());
        break;
    case 0x0b: // BrickColor
    {
        const auto source = readInterleavedU32(reader, count);
        for (std::size_t i = 0; i < count; ++i) values[i] = static_cast<std::int64_t>(source[i]);
        break;
    }
    case 0x0c: // Color3
    {
        const auto r = readFloatArray(reader, count), g = readFloatArray(reader, count), b = readFloatArray(reader, count);
        for (std::size_t i = 0; i < count; ++i) values[i] = Color3{r[i], g[i], b[i]};
        break;
    }
    case 0x0d: // Vector2
    {
        const auto x = readFloatArray(reader, count), y = readFloatArray(reader, count);
        for (std::size_t i = 0; i < count; ++i) values[i] = Vector2{x[i], y[i]};
        break;
    }
    case 0x0e: // Vector3
    {
        const auto x = readFloatArray(reader, count), y = readFloatArray(reader, count), z = readFloatArray(reader, count);
        for (std::size_t i = 0; i < count; ++i) values[i] = Vector3{x[i], y[i], z[i]};
        break;
    }
    case 0x10: // CFrame
    {
        std::vector<CFrame> frames(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            const std::uint8_t orientation = reader.u8();
            if (orientation == 0)
            {
                for (double& component : frames[i].rotation)
                    component = reader.f32();
            }
            else
            {
                frames[i] = orientationFromId(orientation);
            }
        }
        const auto x = readFloatArray(reader, count), y = readFloatArray(reader, count), z = readFloatArray(reader, count);
        for (std::size_t i = 0; i < count; ++i)
        {
            frames[i].position = {x[i], y[i], z[i]};
            values[i] = frames[i];
        }
        break;
    }
    case 0x12: // Enum token
    {
        const auto source = readInterleavedU32(reader, count);
        for (std::size_t i = 0; i < count; ++i)
            values[i] = EnumValue{std::string(propertyName), std::to_string(source[i]), static_cast<std::int64_t>(source[i])};
        break;
    }
    case 0x13: // Instance referent
    {
        const auto source = readReferents(reader, count);
        for (std::size_t i = 0; i < count; ++i)
        {
            const auto iterator = state.byReferent.find(source[i]);
            values[i] = iterator == state.byReferent.end() ? Value{} : Value{InstanceRef{iterator->second}};
        }
        break;
    }
    case 0x14: // Vector3int16
        for (Value& value : values)
        {
            const std::int16_t x = static_cast<std::int16_t>(reader.u16());
            const std::int16_t y = static_cast<std::int16_t>(reader.u16());
            const std::int16_t z = static_cast<std::int16_t>(reader.u16());
            value = Vector3{static_cast<double>(x), static_cast<double>(y), static_cast<double>(z)};
        }
        break;
    case 0x15: // NumberSequence
    case 0x16: // ColorSequence
        for (Value& value : values)
        {
            const std::uint32_t points = reader.u32();
            const std::size_t components = type == 0x15 ? 3u : 5u;
            if (points > state.options.maxChunkBytes / (components * 4u))
                reader.fail("sequence point count is unreasonable");
            std::ostringstream text;
            text << (type == 0x15 ? "NumberSequence(" : "ColorSequence(") << points << " points)";
            reader.skip(static_cast<std::size_t>(points) * components * 4u);
            value = text.str();
        }
        break;
    case 0x17: // NumberRange
        for (Value& value : values) value = NumberRange{reader.f32(), reader.f32()};
        break;
    case 0x18: // Rect
    {
        const auto minX = readFloatArray(reader, count), minY = readFloatArray(reader, count);
        const auto maxX = readFloatArray(reader, count), maxY = readFloatArray(reader, count);
        for (std::size_t i = 0; i < count; ++i) values[i] = Rect{{minX[i], minY[i]}, {maxX[i], maxY[i]}};
        break;
    }
    case 0x19: // PhysicalProperties
        for (Value& value : values)
        {
            const bool custom = reader.u8() != 0;
            if (custom)
            {
                std::ostringstream text;
                text << "PhysicalProperties(" << reader.f32() << ',' << reader.f32() << ',' << reader.f32()
                     << ',' << reader.f32() << ',' << reader.f32() << ')';
                value = text.str();
            }
            else
            {
                value = std::string("PhysicalProperties.default");
            }
        }
        break;
    case 0x1a: // Color3uint8, channel arrays
    {
        std::vector<std::uint8_t> r(count), g(count), b(count);
        for (std::uint8_t& item : r) item = reader.u8();
        for (std::uint8_t& item : g) item = reader.u8();
        for (std::uint8_t& item : b) item = reader.u8();
        for (std::size_t i = 0; i < count; ++i) values[i] = Color3{r[i] / 255.0, g[i] / 255.0, b[i] / 255.0};
        break;
    }
    case 0x1b: // Int64
    {
        const auto source = readInt64Array(reader, count);
        for (std::size_t i = 0; i < count; ++i) values[i] = source[i];
        break;
    }
    case 0x1c: // SharedString index
    {
        const auto source = readInterleavedU32(reader, count);
        for (std::size_t i = 0; i < count; ++i)
        {
            const auto iterator = state.sharedStrings.find(source[i]);
            values[i] = iterator == state.sharedStrings.end() ? std::string{} : iterator->second;
        }
        break;
    }
    case 0x1e: // Optional CFrame. Presence bytes then a regular CFrame array for present entries in current files.
    {
        std::vector<std::uint8_t> present(count);
        std::size_t presentCount = 0;
        for (std::uint8_t& item : present)
        {
            item = reader.u8();
            presentCount += item != 0;
        }
        std::vector<Value> frames = readPropertyValues(state, reader, 0x10, presentCount, propertyName);
        std::size_t frameIndex = 0;
        for (std::size_t i = 0; i < count; ++i)
            if (present[i]) values[i] = std::move(frames[frameIndex++]);
        break;
    }
    case 0x1f: // UniqueId: random (u64), time (u32), index (u32), arrays are interleaved in modern files.
    {
        const auto random = readInterleavedU64(reader, count);
        const auto time = readInterleavedU32(reader, count);
        const auto index = readInterleavedU32(reader, count);
        for (std::size_t i = 0; i < count; ++i)
        {
            std::ostringstream text;
            text << std::hex << random[i] << '-' << time[i] << '-' << index[i];
            values[i] = text.str();
        }
        break;
    }
    case 0x20: // Font: family string, weight enum, style enum, cached face id string
        for (Value& value : values)
        {
            const std::string family = reader.string32(state.options.maxStringBytes);
            const std::uint16_t weight = reader.u16();
            const std::uint8_t style = reader.u8();
            const std::string cached = reader.string32(state.options.maxStringBytes);
            value = "Font(" + family + "," + std::to_string(weight) + "," + std::to_string(style) + "," + cached + ")";
        }
        break;
    default:
        reader.fail("unsupported Roblox property type 0x" + [&] {
            std::ostringstream text; text << std::hex << static_cast<unsigned>(type); return text.str();
        }());
    }
    return values;
}

void parseProp(BinaryState& state, std::span<const std::uint8_t> bytes)
{
    Reader reader(bytes, "PROP chunk");
    const std::uint32_t classId = reader.u32();
    auto iterator = state.classes.find(classId);
    if (iterator == state.classes.end())
        reader.fail("property references an unknown class identifier");
    const std::string name = reader.string32(state.options.maxStringBytes);
    const std::uint8_t type = reader.u8();
    std::vector<Value> values = readPropertyValues(state, reader, type, iterator->second.instances.size(), name);
    assignValues(iterator->second, name, std::move(values));
    if (!reader.empty())
        state.warnings.push_back("PROP " + iterator->second.name + "." + name + " has " + std::to_string(reader.remaining()) + " trailing bytes");
}

void parsePrnt(BinaryState& state, std::span<const std::uint8_t> bytes)
{
    Reader reader(bytes, "PRNT chunk");
    const std::uint8_t version = reader.u8();
    if (version != 0)
        state.warnings.push_back("PRNT chunk version " + std::to_string(version) + " is not documented");
    const std::uint32_t count32 = reader.u32();
    const std::size_t count = count32;
    if (count > state.options.maxInstances)
        reader.fail("parent relationship count exceeds the configured limit");
    const auto children = readReferents(reader, count);
    const auto parents = readReferents(reader, count);
    for (std::size_t i = 0; i < count; ++i)
        state.parentByChild[children[i]] = parents[i];
}

void parseSstr(BinaryState& state, std::span<const std::uint8_t> bytes)
{
    Reader reader(bytes, "SSTR chunk");
    const std::uint32_t version = reader.u32();
    if (version != 0)
        state.warnings.push_back("SSTR chunk version " + std::to_string(version) + " is not documented");
    const std::uint32_t count = reader.u32();
    if (count > state.options.maxInstances)
        reader.fail("shared-string count exceeds the configured limit");
    for (std::uint32_t i = 0; i < count; ++i)
    {
        reader.skip(16); // MD5 digest
        state.sharedStrings[i] = reader.string32(state.options.maxStringBytes);
    }
}

[[nodiscard]] ModelLoadResult parseBinary(
    DataModel& dataModel,
    std::span<const std::uint8_t> file,
    const ModelLoadOptions& options
)
{
    Reader reader(file, "RBXM header");
    static constexpr std::array<std::uint8_t, 8> magic = {'<','r','o','b','l','o','x','!'};
    static constexpr std::array<std::uint8_t, 6> signature = {0x89, 0xff, 0x0d, 0x0a, 0x1a, 0x0a};
    if (!std::equal(magic.begin(), magic.end(), reader.bytes(magic.size()).begin()))
        reader.fail("invalid <roblox! signature");
    if (!std::equal(signature.begin(), signature.end(), reader.bytes(signature.size()).begin()))
        reader.fail("invalid binary-model signature");
    const std::uint16_t version = reader.u16();
    const std::uint32_t declaredClasses = reader.u32();
    const std::uint32_t declaredInstances = reader.u32();
    (void)reader.u64();
    if (version != 0)
        throw ParseFailure("unsupported RBXM binary version " + std::to_string(version));
    if (declaredInstances > options.maxInstances)
        throw ParseFailure("declared instance count exceeds the configured limit");

    BinaryState state{dataModel, options, {}, {}, {}, {}, {}, 0};
    while (!reader.empty())
    {
        if (reader.remaining() < 16)
            reader.fail("truncated chunk header");
        const auto nameBytes = reader.bytes(4);
        const std::string name(reinterpret_cast<const char*>(nameBytes.data()), nameBytes.size());
        const std::uint32_t compressedSize = reader.u32();
        const std::uint32_t uncompressedSize = reader.u32();
        (void)reader.u32();
        const std::size_t payloadSize = compressedSize == 0 ? uncompressedSize : compressedSize;
        if (uncompressedSize > options.maxChunkBytes || payloadSize > options.maxChunkBytes)
            reader.fail("chunk exceeds the configured size limit");
        const auto payload = reader.bytes(payloadSize);

        std::vector<std::uint8_t> decompressed;
        std::span<const std::uint8_t> body = payload;
        if (compressedSize != 0)
        {
            decompressed = isZstd(payload)
                ? decompressZstd(payload, uncompressedSize)
                : decompressLz4(payload, uncompressedSize);
            body = decompressed;
        }

        if (name == "INST") parseInst(state, body);
        else if (name == "PROP") parseProp(state, body);
        else if (name == "PRNT") parsePrnt(state, body);
        else if (name == "SSTR") parseSstr(state, body);
        else if (name == "META") { /* metadata is not needed for execution */ }
        else if (name.rfind("END", 0) == 0) break;
        else state.warnings.push_back("ignored unknown RBXM chunk '" + name + "'");
    }

    if (declaredClasses != 0 && state.classes.size() != declaredClasses)
        state.warnings.push_back("RBXM declared " + std::to_string(declaredClasses) + " classes but contained " + std::to_string(state.classes.size()));
    if (declaredInstances != 0 && state.instanceCount != declaredInstances)
        state.warnings.push_back("RBXM declared " + std::to_string(declaredInstances) + " instances but contained " + std::to_string(state.instanceCount));

    std::vector<std::shared_ptr<Instance>> roots;
    roots.reserve(state.instanceCount);
    for (const auto& [referent, instance] : state.byReferent)
    {
        const auto parentIterator = state.parentByChild.find(referent);
        if (parentIterator == state.parentByChild.end() || parentIterator->second < 0)
        {
            roots.push_back(instance);
            continue;
        }
        const auto target = state.byReferent.find(parentIterator->second);
        if (target == state.byReferent.end())
        {
            state.warnings.push_back("instance " + instance->name() + " references missing parent " + std::to_string(parentIterator->second));
            roots.push_back(instance);
            continue;
        }
        std::string error;
        if (!instance->setParent(target->second, error))
        {
            state.warnings.push_back("could not parent " + instance->name() + ": " + error);
            roots.push_back(instance);
        }
    }

    ModelLoadResult result;
    result.ok = true;
    result.roots = std::move(roots);
    result.warnings = std::move(state.warnings);
    result.instanceCount = state.instanceCount;
    return result;
}

[[nodiscard]] std::string decodeEntities(std::string_view text)
{
    std::string output;
    output.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] != '&')
        {
            output.push_back(text[i]);
            continue;
        }
        const std::size_t end = text.find(';', i + 1);
        if (end == std::string_view::npos)
        {
            output.push_back('&');
            continue;
        }
        const std::string_view entity = text.substr(i + 1, end - i - 1);
        if (entity == "amp") output.push_back('&');
        else if (entity == "lt") output.push_back('<');
        else if (entity == "gt") output.push_back('>');
        else if (entity == "quot") output.push_back('"');
        else if (entity == "apos") output.push_back('\'');
        else if (!entity.empty() && entity.front() == '#')
        {
            unsigned value = 0;
            const bool hex = entity.size() > 2 && (entity[1] == 'x' || entity[1] == 'X');
            const std::string_view digits = entity.substr(hex ? 2 : 1);
            const int base = hex ? 16 : 10;
            const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), value, base);
            if (ec == std::errc{} && ptr == digits.data() + digits.size() && value <= 0x10ffff)
            {
                if (value <= 0x7f) output.push_back(static_cast<char>(value));
                else if (value <= 0x7ff)
                {
                    output.push_back(static_cast<char>(0xc0 | (value >> 6)));
                    output.push_back(static_cast<char>(0x80 | (value & 0x3f)));
                }
                else if (value <= 0xffff)
                {
                    output.push_back(static_cast<char>(0xe0 | (value >> 12)));
                    output.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
                    output.push_back(static_cast<char>(0x80 | (value & 0x3f)));
                }
                else
                {
                    output.push_back(static_cast<char>(0xf0 | (value >> 18)));
                    output.push_back(static_cast<char>(0x80 | ((value >> 12) & 0x3f)));
                    output.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
                    output.push_back(static_cast<char>(0x80 | (value & 0x3f)));
                }
            }
        }
        i = end;
    }
    return output;
}

struct XmlNode
{
    std::string name;
    std::unordered_map<std::string, std::string> attributes;
    std::string text;
    std::vector<XmlNode> children;
};

class XmlParser
{
public:
    explicit XmlParser(std::string_view source)
        : source_(source)
    {
    }

    XmlNode parse()
    {
        skipMisc();
        XmlNode root = parseNode();
        skipMisc();
        return root;
    }

private:
    [[nodiscard]] bool starts(std::string_view token) const
    {
        return source_.substr(position_, token.size()) == token;
    }

    void skipSpace()
    {
        while (position_ < source_.size() && std::isspace(static_cast<unsigned char>(source_[position_])))
            ++position_;
    }

    void skipMisc()
    {
        for (;;)
        {
            skipSpace();
            if (starts("<?"))
            {
                const std::size_t end = source_.find("?>", position_ + 2);
                if (end == std::string_view::npos) fail("unterminated processing instruction");
                position_ = end + 2;
            }
            else if (starts("<!--"))
            {
                const std::size_t end = source_.find("-->", position_ + 4);
                if (end == std::string_view::npos) fail("unterminated comment");
                position_ = end + 3;
            }
            else break;
        }
    }

    std::string parseName()
    {
        const std::size_t begin = position_;
        while (position_ < source_.size())
        {
            const char c = source_[position_];
            if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == ':' || c == '-' || c == '.'))
                break;
            ++position_;
        }
        if (position_ == begin) fail("expected XML name");
        return std::string(source_.substr(begin, position_ - begin));
    }

    std::string parseQuoted()
    {
        if (position_ >= source_.size() || (source_[position_] != '"' && source_[position_] != '\''))
            fail("expected quoted attribute value");
        const char quote = source_[position_++];
        const std::size_t begin = position_;
        const std::size_t end = source_.find(quote, position_);
        if (end == std::string_view::npos) fail("unterminated attribute value");
        position_ = end + 1;
        return decodeEntities(source_.substr(begin, end - begin));
    }

    XmlNode parseNode()
    {
        skipMisc();
        if (position_ >= source_.size() || source_[position_] != '<') fail("expected '<'");
        ++position_;
        if (position_ < source_.size() && source_[position_] == '/') fail("unexpected closing tag");

        XmlNode node;
        node.name = parseName();
        for (;;)
        {
            skipSpace();
            if (starts("/>"))
            {
                position_ += 2;
                return node;
            }
            if (position_ < source_.size() && source_[position_] == '>')
            {
                ++position_;
                break;
            }
            std::string key = parseName();
            skipSpace();
            if (position_ >= source_.size() || source_[position_++] != '=') fail("expected '=' after attribute");
            skipSpace();
            node.attributes.emplace(std::move(key), parseQuoted());
        }

        for (;;)
        {
            if (position_ >= source_.size()) fail("unterminated element " + node.name);
            if (starts("</"))
            {
                position_ += 2;
                const std::string closing = parseName();
                skipSpace();
                if (position_ >= source_.size() || source_[position_++] != '>') fail("invalid closing tag");
                if (closing != node.name) fail("mismatched closing tag for " + node.name);
                break;
            }
            if (starts("<!--"))
            {
                const std::size_t end = source_.find("-->", position_ + 4);
                if (end == std::string_view::npos) fail("unterminated comment");
                position_ = end + 3;
                continue;
            }
            if (starts("<![CDATA["))
            {
                const std::size_t end = source_.find("]]>", position_ + 9);
                if (end == std::string_view::npos) fail("unterminated CDATA section");
                node.text.append(source_.substr(position_ + 9, end - position_ - 9));
                position_ = end + 3;
                continue;
            }
            if (source_[position_] == '<')
            {
                node.children.push_back(parseNode());
                continue;
            }
            const std::size_t end = source_.find('<', position_);
            const std::size_t actualEnd = end == std::string_view::npos ? source_.size() : end;
            node.text += decodeEntities(source_.substr(position_, actualEnd - position_));
            position_ = actualEnd;
        }
        return node;
    }

    [[noreturn]] void fail(std::string message) const
    {
        throw ParseFailure("RBXMX XML at byte " + std::to_string(position_) + ": " + std::move(message));
    }

    std::string_view source_;
    std::size_t position_ = 0;
};

[[nodiscard]] const XmlNode* childNamed(const XmlNode& node, std::string_view name)
{
    for (const XmlNode& child : node.children)
        if (child.name == name) return &child;
    return nullptr;
}

[[nodiscard]] double parseDouble(std::string_view text, double fallback = 0.0)
{
    std::string storage(text);
    char* end = nullptr;
    const double value = std::strtod(storage.c_str(), &end);
    return end == storage.c_str() + storage.size() ? value : fallback;
}

[[nodiscard]] std::int64_t parseInteger(std::string_view text, std::int64_t fallback = 0)
{
    std::int64_t value = 0;
    const auto [ptr, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && ptr == text.data() + text.size() ? value : fallback;
}

[[nodiscard]] double childNumber(const XmlNode& node, std::string_view name, double fallback = 0.0)
{
    if (const XmlNode* child = childNamed(node, name)) return parseDouble(child->text, fallback);
    return fallback;
}

[[nodiscard]] Value xmlPropertyValue(const XmlNode& node, std::vector<std::string>& warnings)
{
    if (node.name == "string" || node.name == "BinaryString" || node.name == "ProtectedString" ||
        node.name == "Content" || node.name == "ContentId" || node.name == "SharedString")
        return node.text;
    if (node.name == "bool") return node.text == "true" || node.text == "1";
    if (node.name == "int" || node.name == "int64" || node.name == "token" || node.name == "BrickColor")
        return parseInteger(node.text);
    if (node.name == "float" || node.name == "double") return parseDouble(node.text);
    if (node.name == "Vector2") return Vector2{childNumber(node, "X"), childNumber(node, "Y")};
    if (node.name == "Vector3") return Vector3{childNumber(node, "X"), childNumber(node, "Y"), childNumber(node, "Z")};
    if (node.name == "Color3") return Color3{childNumber(node, "R"), childNumber(node, "G"), childNumber(node, "B")};
    if (node.name == "Color3uint8")
    {
        const std::uint32_t packed = static_cast<std::uint32_t>(parseInteger(node.text));
        return Color3{((packed >> 16u) & 0xffu) / 255.0, ((packed >> 8u) & 0xffu) / 255.0, (packed & 0xffu) / 255.0};
    }
    if (node.name == "UDim") return UDim{childNumber(node, "S"), static_cast<std::int32_t>(childNumber(node, "O"))};
    if (node.name == "UDim2")
    {
        return UDim2{{childNumber(node, "XS"), static_cast<std::int32_t>(childNumber(node, "XO"))},
                     {childNumber(node, "YS"), static_cast<std::int32_t>(childNumber(node, "YO"))}};
    }
    if (node.name == "CoordinateFrame" || node.name == "CFrame")
    {
        CFrame frame;
        frame.position = {childNumber(node, "X"), childNumber(node, "Y"), childNumber(node, "Z")};
        frame.rotation = {
            childNumber(node, "R00", 1), childNumber(node, "R01"), childNumber(node, "R02"),
            childNumber(node, "R10"), childNumber(node, "R11", 1), childNumber(node, "R12"),
            childNumber(node, "R20"), childNumber(node, "R21"), childNumber(node, "R22", 1),
        };
        return frame;
    }
    if (node.name == "NumberRange")
    {
        std::istringstream stream(node.text);
        NumberRange range;
        stream >> range.minimum >> range.maximum;
        return range;
    }
    if (node.name == "Rect2D")
    {
        const XmlNode* min = childNamed(node, "min");
        const XmlNode* max = childNamed(node, "max");
        return Rect{
            min ? Vector2{childNumber(*min, "X"), childNumber(*min, "Y")} : Vector2{},
            max ? Vector2{childNumber(*max, "X"), childNumber(*max, "Y")} : Vector2{},
        };
    }
    if (node.name == "Ref") return std::string("@ref:") + node.text;

    warnings.push_back("preserved unsupported XML property type <" + node.name + "> as text");
    return node.text;
}

struct XmlState
{
    DataModel& dataModel;
    const ModelLoadOptions& options;
    std::unordered_map<std::string, std::shared_ptr<Instance>> referents;
    struct DeferredRef { std::shared_ptr<Instance> instance; std::string property; std::string target; };
    std::vector<DeferredRef> deferredRefs;
    std::vector<std::string> warnings;
    std::size_t count = 0;
};

std::shared_ptr<Instance> parseXmlItem(XmlState& state, const XmlNode& node)
{
    if (++state.count > state.options.maxInstances)
        throw ParseFailure("RBXMX instance count exceeds the configured limit");
    const auto classIterator = node.attributes.find("class");
    const std::string className = classIterator == node.attributes.end() ? "Folder" : classIterator->second;
    std::shared_ptr<Instance> instance = state.dataModel.createInstance(className);
    if (const auto referent = node.attributes.find("referent"); referent != node.attributes.end())
        state.referents[referent->second] = instance;

    for (const XmlNode& child : node.children)
    {
        if (child.name == "Properties")
        {
            for (const XmlNode& property : child.children)
            {
                const auto nameIterator = property.attributes.find("name");
                if (nameIterator == property.attributes.end())
                    continue;
                const std::string& name = nameIterator->second;
                Value value = xmlPropertyValue(property, state.warnings);
                if (const std::string* stringValue = std::get_if<std::string>(&value);
                    property.name == "Ref" && stringValue && *stringValue != "@ref:null")
                {
                    state.deferredRefs.push_back({instance, name, stringValue->substr(5)});
                }
                else if (name == "Name") instance->setName(valueToString(value));
                else if (name == "Archivable") instance->setArchivable(valueToBoolean(value, true));
                else instance->setProperty(name, std::move(value));
            }
        }
    }

    for (const XmlNode& child : node.children)
    {
        if (child.name != "Item")
            continue;
        std::shared_ptr<Instance> nested = parseXmlItem(state, child);
        std::string error;
        if (!nested->setParent(instance, error))
            state.warnings.push_back("could not parent XML item " + nested->name() + ": " + error);
    }
    return instance;
}

[[nodiscard]] ModelLoadResult parseXml(
    DataModel& dataModel,
    std::span<const std::uint8_t> file,
    const ModelLoadOptions& options
)
{
    std::string source(reinterpret_cast<const char*>(file.data()), file.size());
    XmlNode rootNode = XmlParser(source).parse();
    if (rootNode.name != "roblox")
        throw ParseFailure("RBXMX root element must be <roblox>");

    XmlState state{dataModel, options, {}, {}, {}, 0};
    std::vector<std::shared_ptr<Instance>> roots;
    for (const XmlNode& child : rootNode.children)
        if (child.name == "Item") roots.push_back(parseXmlItem(state, child));

    for (const XmlState::DeferredRef& deferred : state.deferredRefs)
    {
        const auto iterator = state.referents.find(deferred.target);
        if (iterator == state.referents.end())
            state.warnings.push_back("XML property " + deferred.property + " references missing item " + deferred.target);
        else
            deferred.instance->setProperty(deferred.property, InstanceRef{iterator->second});
    }

    ModelLoadResult result;
    result.ok = true;
    result.roots = std::move(roots);
    result.warnings = std::move(state.warnings);
    result.instanceCount = state.count;
    return result;
}
} // namespace

ModelLoadResult loadModelFile(DataModel& dataModel, const std::filesystem::path& path, const ModelLoadOptions& options)
{
    try
    {
        const std::vector<std::uint8_t> bytes = readFile(path, options);
        if (bytes.empty())
            throw ParseFailure("model file is empty");

        const bool binary = bytes.size() >= 8 && std::equal(bytes.begin(), bytes.begin() + 8, "<roblox!");
        return binary ? parseBinary(dataModel, bytes, options) : parseXml(dataModel, bytes, options);
    }
    catch (const std::exception& exception)
    {
        ModelLoadResult result;
        result.error = exception.what();
        return result;
    }
}
} // namespace roblox
