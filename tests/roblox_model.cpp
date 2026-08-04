#include "RobloxModel.hpp"
#include "RobloxModelLoader.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
void appendU8(std::vector<std::uint8_t>& bytes, std::uint8_t value)
{
    bytes.push_back(value);
}

void appendU16(std::vector<std::uint8_t>& bytes, std::uint16_t value)
{
    for (unsigned shift = 0; shift < 16; shift += 8)
        bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}

void appendU32(std::vector<std::uint8_t>& bytes, std::uint32_t value)
{
    for (unsigned shift = 0; shift < 32; shift += 8)
        bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}

void appendU64(std::vector<std::uint8_t>& bytes, std::uint64_t value)
{
    for (unsigned shift = 0; shift < 64; shift += 8)
        bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}

void appendString32(std::vector<std::uint8_t>& bytes, std::string_view value)
{
    appendU32(bytes, static_cast<std::uint32_t>(value.size()));
    bytes.insert(bytes.end(), value.begin(), value.end());
}

void appendInterleavedU32(std::vector<std::uint8_t>& bytes, std::span<const std::uint32_t> values)
{
    for (unsigned plane = 0; plane < 4; ++plane)
    {
        const unsigned shift = (3u - plane) * 8u;
        for (std::uint32_t value : values)
            bytes.push_back(static_cast<std::uint8_t>(value >> shift));
    }
}

std::uint32_t encodeZigZag(std::int32_t value)
{
    return (static_cast<std::uint32_t>(value) << 1u) ^ static_cast<std::uint32_t>(-(value < 0));
}

void appendReferents(std::vector<std::uint8_t>& bytes, std::span<const std::int32_t> referents)
{
    std::vector<std::uint32_t> encoded;
    encoded.reserve(referents.size());
    std::int32_t previous = 0;
    for (std::int32_t referent : referents)
    {
        encoded.push_back(encodeZigZag(referent - previous));
        previous = referent;
    }
    appendInterleavedU32(bytes, encoded);
}

void appendFloatArray(std::vector<std::uint8_t>& bytes, std::span<const float> values)
{
    std::vector<std::uint32_t> encoded;
    encoded.reserve(values.size());
    for (float value : values)
        encoded.push_back(std::rotl(std::bit_cast<std::uint32_t>(value), 1));
    appendInterleavedU32(bytes, encoded);
}

void appendChunk(std::vector<std::uint8_t>& file, std::string_view name, const std::vector<std::uint8_t>& body)
{
    for (std::size_t index = 0; index < 4; ++index)
        file.push_back(index < name.size() ? static_cast<std::uint8_t>(name[index]) : 0);
    appendU32(file, 0); // uncompressed
    appendU32(file, static_cast<std::uint32_t>(body.size()));
    appendU32(file, 0);
    file.insert(file.end(), body.begin(), body.end());
}

void appendLz4Chunk(std::vector<std::uint8_t>& file, std::string_view name, const std::vector<std::uint8_t>& body)
{
    std::vector<std::uint8_t> compressed;
    const std::size_t literalLength = body.size();
    compressed.push_back(static_cast<std::uint8_t>(std::min<std::size_t>(literalLength, 15) << 4u));
    if (literalLength >= 15)
    {
        std::size_t remaining = literalLength - 15;
        while (remaining >= 255)
        {
            compressed.push_back(255);
            remaining -= 255;
        }
        compressed.push_back(static_cast<std::uint8_t>(remaining));
    }
    compressed.insert(compressed.end(), body.begin(), body.end());

    for (std::size_t index = 0; index < 4; ++index)
        file.push_back(index < name.size() ? static_cast<std::uint8_t>(name[index]) : 0);
    appendU32(file, static_cast<std::uint32_t>(compressed.size()));
    appendU32(file, static_cast<std::uint32_t>(body.size()));
    appendU32(file, 0);
    file.insert(file.end(), compressed.begin(), compressed.end());
}

std::vector<std::uint8_t> makeBinaryFixture()
{
    std::vector<std::uint8_t> file;
    constexpr std::string_view magic = "<roblox!";
    file.insert(file.end(), magic.begin(), magic.end());
    file.insert(file.end(), {0x89, 0xff, 0x0d, 0x0a, 0x1a, 0x0a});
    appendU16(file, 0);
    appendU32(file, 2); // classes
    appendU32(file, 2); // instances
    appendU64(file, 0);

    std::vector<std::uint8_t> modelClass;
    appendU32(modelClass, 1);
    appendString32(modelClass, "Model");
    appendU8(modelClass, 0);
    appendU32(modelClass, 1);
    const std::int32_t modelReferent[] = {1};
    appendReferents(modelClass, modelReferent);
    appendChunk(file, "INST", modelClass);

    std::vector<std::uint8_t> partClass;
    appendU32(partClass, 2);
    appendString32(partClass, "Part");
    appendU8(partClass, 0);
    appendU32(partClass, 1);
    const std::int32_t partReferent[] = {2};
    appendReferents(partClass, partReferent);
    appendLz4Chunk(file, "INST", partClass);

    auto appendStringProperty = [&](std::uint32_t classId, std::string_view name, std::string_view value) {
        std::vector<std::uint8_t> property;
        appendU32(property, classId);
        appendString32(property, name);
        appendU8(property, 0x01);
        appendString32(property, value);
        appendChunk(file, "PROP", property);
    };
    appendStringProperty(1, "Name", "BinaryModel");
    appendStringProperty(2, "Name", "BinaryPart");

    std::vector<std::uint8_t> sizeProperty;
    appendU32(sizeProperty, 2);
    appendString32(sizeProperty, "Size");
    appendU8(sizeProperty, 0x0e);
    const float x[] = {7.0f};
    const float y[] = {8.0f};
    const float z[] = {9.0f};
    appendFloatArray(sizeProperty, x);
    appendFloatArray(sizeProperty, y);
    appendFloatArray(sizeProperty, z);
    appendChunk(file, "PROP", sizeProperty);

    std::vector<std::uint8_t> referenceProperty;
    appendU32(referenceProperty, 2);
    appendString32(referenceProperty, "LinkedModel");
    appendU8(referenceProperty, 0x13);
    appendReferents(referenceProperty, modelReferent);
    appendChunk(file, "PROP", referenceProperty);

    std::vector<std::uint8_t> parenting;
    appendU8(parenting, 0);
    appendU32(parenting, 2);
    const std::int32_t children[] = {1, 2};
    const std::int32_t parents[] = {-1, 1};
    appendReferents(parenting, children);
    appendReferents(parenting, parents);
    appendChunk(file, "PRNT", parenting);

    appendChunk(file, "END", {});
    return file;
}
} // namespace

int main()
{
    using namespace roblox;

    DataModel model;
    if (!model.findPath("game.Workspace") || !model.findPath("workspace"))
        return 1;

    const std::shared_ptr<Instance> folder = model.createInstance("Folder");
    folder->setName("Runtime");
    std::string parentError;
    if (!folder->setParent(model.workspace(), parentError))
        return 2;

    const std::shared_ptr<Instance> part = model.createInstance("Part");
    part->setName("InteractivePart");
    part->setProperty("Position", Vector3{1.0, 2.0, 3.0});
    if (!part->setParent(folder, parentError))
        return 3;
    if (!part->isA("BasePart") || part->fullName() != "Workspace.Runtime.InteractivePart")
        return 4;

    const std::filesystem::path xmlFixture = std::filesystem::temp_directory_path() / "custom-luau-model-test.rbxmx";
    {
        std::ofstream output(xmlFixture, std::ios::binary | std::ios::trunc);
        output << R"(<?xml version="1.0" encoding="utf-8"?>
<roblox version="4">
  <Item class="Model" referent="RBX0">
    <Properties>
      <string name="Name">LoadedModel</string>
      <bool name="Archivable">true</bool>
    </Properties>
    <Item class="Part" referent="RBX1">
      <Properties>
        <string name="Name">LoadedPart</string>
        <Vector3 name="Size"><X>4</X><Y>5</Y><Z>6</Z></Vector3>
        <Ref name="LinkedModel">RBX0</Ref>
      </Properties>
    </Item>
  </Item>
</roblox>)";
    }

    const ModelLoadResult loadedXml = loadModelFile(model, xmlFixture);
    std::error_code ignored;
    std::filesystem::remove(xmlFixture, ignored);
    if (!loadedXml.ok || loadedXml.instanceCount != 2 || loadedXml.roots.size() != 1)
    {
        std::cerr << loadedXml.error << '\n';
        return 5;
    }

    model.attachRoots(loadedXml.roots, model.workspace());
    const std::shared_ptr<Instance> loadedPart = model.findPath("game.Workspace.LoadedModel.LoadedPart");
    if (!loadedPart)
        return 6;
    const Value* sizeValue = loadedPart->property("Size");
    if (!sizeValue)
        return 7;
    const Vector3 size = valueToVector3(*sizeValue);
    if (size.x != 4.0 || size.y != 5.0 || size.z != 6.0)
        return 8;

    const Value* linked = loadedPart->property("LinkedModel");
    const auto* reference = linked ? std::get_if<InstanceRef>(linked) : nullptr;
    if (!reference || reference->value.lock() != loadedXml.roots.front())
        return 9;

    const std::filesystem::path binaryFixture = std::filesystem::temp_directory_path() / "custom-luau-model-test.rbxm";
    {
        const std::vector<std::uint8_t> bytes = makeBinaryFixture();
        std::ofstream output(binaryFixture, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    const ModelLoadResult loadedBinary = loadModelFile(model, binaryFixture);
    std::filesystem::remove(binaryFixture, ignored);
    if (!loadedBinary.ok || loadedBinary.instanceCount != 2 || loadedBinary.roots.size() != 1)
    {
        std::cerr << loadedBinary.error << '\n';
        return 10;
    }

    model.attachRoots(loadedBinary.roots, model.workspace());
    const std::shared_ptr<Instance> binaryPart = model.findPath("game.Workspace.BinaryModel.BinaryPart");
    if (!binaryPart)
        return 11;
    const Value* binarySizeValue = binaryPart->property("Size");
    const Vector3 binarySize = binarySizeValue ? valueToVector3(*binarySizeValue) : Vector3{};
    if (binarySize.x != 7.0 || binarySize.y != 8.0 || binarySize.z != 9.0)
        return 12;

    const Value* binaryLinked = binaryPart->property("LinkedModel");
    const auto* binaryReference = binaryLinked ? std::get_if<InstanceRef>(binaryLinked) : nullptr;
    if (!binaryReference || binaryReference->value.lock() != loadedBinary.roots.front())
        return 13;

    std::cout << "Roblox model, RBXM, and RBXMX loader regressions passed\n";
    return 0;
}
