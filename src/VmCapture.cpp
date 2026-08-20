#include "VmCapture.hpp"

#include "LuauAssemblyFormatter.hpp"

#include "Luau/Bytecode.h"
#include "Luau/BytecodeUtils.h"

#include "lua.h"
#include "lualib.h"

#include "ldebug.h"
#include "lgc.h"
#include "lmem.h"
#include "lobject.h"
#include "lstate.h"
#include "lstring.h"
#include "ltable.h"
#include "lfunc.h"


#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <ostream>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{

// ---------------------------------------------------------------------------
// SHA-256. Chunk identity has to survive being written to disk, read back by
// another process and matched again, so it cannot be a pointer or an ordinal.
// ---------------------------------------------------------------------------

struct Sha256
{
    std::uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                          0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    std::uint64_t length = 0;
    std::array<unsigned char, 64> block{};
    std::size_t blockLength = 0;

    static std::uint32_t rotr(std::uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }

    void compress(const unsigned char* p)
    {
        static const std::uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
            0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
            0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
            0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
            0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
            0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
            0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
            0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
            0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (std::uint32_t(p[i * 4]) << 24) | (std::uint32_t(p[i * 4 + 1]) << 16) |
                   (std::uint32_t(p[i * 4 + 2]) << 8) | std::uint32_t(p[i * 4 + 3]);
        for (int i = 16; i < 64; ++i)
        {
            const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        std::uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i)
        {
            const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t t1 = hh + s1 + ch + k[i] + w[i];
            const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = s0 + maj;
            hh = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    void update(const void* data, std::size_t size)
    {
        const unsigned char* p = static_cast<const unsigned char*>(data);
        length += size;
        while (size > 0)
        {
            const std::size_t take = std::min(size, std::size_t(64) - blockLength);
            std::memcpy(block.data() + blockLength, p, take);
            blockLength += take;
            p += take;
            size -= take;
            if (blockLength == 64)
            {
                compress(block.data());
                blockLength = 0;
            }
        }
    }

    std::string hex()
    {
        const std::uint64_t bits = length * 8;
        unsigned char pad = 0x80;
        update(&pad, 1);
        pad = 0;
        while (blockLength != 56)
            update(&pad, 1);
        unsigned char tail[8];
        for (int i = 0; i < 8; ++i)
            tail[i] = static_cast<unsigned char>((bits >> (56 - i * 8)) & 0xff);
        update(tail, 8);

        static const char* digits = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (std::uint32_t v : h)
            for (int i = 3; i >= 0; --i)
            {
                const unsigned char byte = static_cast<unsigned char>((v >> (i * 8)) & 0xff);
                out.push_back(digits[byte >> 4]);
                out.push_back(digits[byte & 0xf]);
            }
        return out;
    }
};

std::string sha256Hex(std::string_view data)
{
    Sha256 s;
    s.update(data.data(), data.size());
    return s.hex();
}

// ---------------------------------------------------------------------------
// JSON. Lua strings are byte strings, so every byte outside printable ASCII is
// written as \u00XX and decodes on the other side as latin-1 -- the encoding
// the rest of the pipeline already round-trips binary through.
// ---------------------------------------------------------------------------

void appendJsonString(std::string& out, const char* data, std::size_t size)
{
    static const char* digits = "0123456789abcdef";
    out.push_back('"');
    for (std::size_t i = 0; i < size; ++i)
    {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        switch (c)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        default:
            if (c < 0x20 || c > 0x7e)
            {
                out += "\\u00";
                out.push_back(digits[c >> 4]);
                out.push_back(digits[c & 0xf]);
            }
            else
            {
                out.push_back(static_cast<char>(c));
            }
        }
    }
    out.push_back('"');
}

void appendJsonString(std::string& out, std::string_view s)
{
    appendJsonString(out, s.data(), s.size());
}

void appendNumber(std::string& out, double v)
{
    if (v != v)
    {
        out += "{\"$n\":\"nan\"}";
        return;
    }
    if (v == std::numeric_limits<double>::infinity())
    {
        out += "{\"$n\":\"inf\"}";
        return;
    }
    if (v == -std::numeric_limits<double>::infinity())
    {
        out += "{\"$n\":\"-inf\"}";
        return;
    }
    char buffer[40];
    // 17 significant digits round-trips an IEEE double exactly.
    std::snprintf(buffer, sizeof(buffer), "%.17g", v);
    out += buffer;
}

} // namespace

// ---------------------------------------------------------------------------

struct VmCapture::Impl
{
    // Chunk recording ------------------------------------------------------
    std::vector<std::string> chunkIndex; // json fragments, one per chunk
    std::unordered_set<std::string> chunkSeen;
    std::string substituted; // storage backing onCompile's result
    std::unordered_map<std::string, std::string> substitutions;
    std::uint64_t chunkCount = 0;
    std::uint64_t largestChunk = 0;

    // String sweep ---------------------------------------------------------
    std::unordered_set<std::string> stringsSeen;
    std::ofstream stringsOut;
    std::uint64_t stringsWritten = 0;
    std::uint64_t sweeps = 0;
    bool stringsFull = false;

    // Value dumps ----------------------------------------------------------
    std::ofstream dumpOut;
    std::ofstream globalsOut;
    std::unordered_set<std::string> globalsSeen;
    std::uint64_t dumpSequence = 0;

    // Run guards -----------------------------------------------------------
    std::chrono::steady_clock::time_point started{};
    std::chrono::steady_clock::time_point deadline{};
    std::uint64_t interrupts = 0;
    std::uint64_t nextStringSweep = 0;
    std::chrono::steady_clock::time_point nextStackSample{};
    std::unordered_map<std::string, std::uint64_t> stackSamples;
    // (prototype, program counter) -> hits. The prototype pointer is
    // only dereferenced at the end, and only after a heap walk has
    // confirmed it is still live.
    std::unordered_map<std::uint64_t, std::uint64_t> siteSamples;
    std::unordered_map<std::uint64_t, const void*> siteProto;
    std::unordered_map<std::uint64_t, int> sitePc;
    std::unordered_set<const void*> stackProtos;
    // closure address -> fingerprint, taken while it is executing
    std::unordered_map<const void*, std::string> traceFingerprints;
    // (prototype, upvalue value) in execution order, most recent last.
    std::vector<std::pair<const void*, double>> trace;
    std::size_t traceHead = 0;
    bool traceWrapped = false;
    // slot -> value -> hits. Slots are upvalue index, or 1000 + register.
    std::unordered_map<int, std::unordered_map<double, std::uint64_t>> watched;
    std::uint64_t stackSampleCount = 0;

    // Frames ---------------------------------------------------------------
    std::uint64_t frameDumps = 0;

    // Protected errors -----------------------------------------------------
    std::unordered_map<std::string, std::uint64_t> errorSites;
    std::uint64_t errorCount = 0;

    // Heap -----------------------------------------------------------------
    std::uint64_t heapTables = 0;
};

namespace
{

VmCapture* captureFromState(lua_State* state)
{
    lua_getfield(state, LUA_REGISTRYINDEX, "__customluau_vm_capture");
    void* p = lua_touserdata(state, -1);
    lua_pop(state, 1);
    return static_cast<VmCapture*>(p);
}

} // namespace

VmCapture::VmCapture(CaptureConfig config)
    : config_(std::move(config))
    , impl_(std::make_unique<Impl>())
{
    std::error_code ec;
    std::filesystem::create_directories(config_.directory, ec);

    if (!config_.substitutionMap.empty())
    {
        // The map is a flat JSON object of hex keys to file paths. Parsing it
        // by hand keeps this module free of a JSON dependency; the format
        // deliberately has no nesting for that reason.
        std::ifstream in(config_.substitutionMap, std::ios::binary);
        if (!in)
        {
            diagnostics_.push_back("cannot read substitution map: " +
                                   config_.substitutionMap.string());
        }
        else
        {
            std::stringstream buffer;
            buffer << in.rdbuf();
            const std::string text = buffer.str();
            std::size_t i = 0;
            while (true)
            {
                const std::size_t keyStart = text.find('"', i);
                if (keyStart == std::string::npos)
                    break;
                const std::size_t keyEnd = text.find('"', keyStart + 1);
                if (keyEnd == std::string::npos)
                    break;
                const std::size_t colon = text.find(':', keyEnd);
                if (colon == std::string::npos)
                    break;
                const std::size_t valStart = text.find('"', colon);
                if (valStart == std::string::npos)
                    break;
                std::string value;
                std::size_t j = valStart + 1;
                for (; j < text.size() && text[j] != '"'; ++j)
                {
                    if (text[j] == '\\' && j + 1 < text.size())
                    {
                        ++j;
                        value.push_back(text[j] == 'n' ? '\n' : text[j]);
                    }
                    else
                    {
                        value.push_back(text[j]);
                    }
                }
                impl_->substitutions.emplace(
                    text.substr(keyStart + 1, keyEnd - keyStart - 1), value);
                i = j + 1;
            }
            diagnostics_.push_back("substitution map: " +
                                   std::to_string(impl_->substitutions.size()) + " entries");
        }
    }

    if (config_.strings)
    {
        impl_->stringsOut.open(config_.directory / "strings.txt",
                               std::ios::binary | std::ios::trunc);
        if (!impl_->stringsOut)
            diagnostics_.push_back("cannot write strings.txt");
    }
    if (config_.dumpValues)
    {
        impl_->dumpOut.open(config_.directory / "dump.jsonl",
                            std::ios::binary | std::ios::trunc);
        if (!impl_->dumpOut)
            diagnostics_.push_back("cannot write dump.jsonl");
    }
    if (config_.logGlobals)
    {
        impl_->globalsOut.open(config_.directory / "globals.txt",
                               std::ios::binary | std::ios::trunc);
    }
}

VmCapture::~VmCapture() = default;

std::string_view VmCapture::onCompile(std::string_view source)
{
    std::string_view result = source;

    std::string digest;

    const bool needDigest = config_.chunks || !impl_->substitutions.empty();
    if (needDigest)
        digest = sha256Hex(source);

    bool substituted = false;
    if (!impl_->substitutions.empty())
    {
        const auto it = impl_->substitutions.find(digest);
        if (it != impl_->substitutions.end())
        {
            std::ifstream in(it->second, std::ios::binary);
            if (in)
            {
                std::stringstream buffer;
                buffer << in.rdbuf();
                impl_->substituted = buffer.str();
                result = impl_->substituted;
                substituted = true;
                diagnostics_.push_back(
                    "substituted chunk " + digest.substr(0, 12) + " (" +
                    std::to_string(source.size()) + " -> " +
                    std::to_string(impl_->substituted.size()) + " bytes)");
            }
            else
            {
                diagnostics_.push_back("cannot read substitution " + it->second);
            }
        }
    }

    if (config_.chunks && impl_->chunkSeen.insert(digest).second)
    {
        const std::uint64_t ordinal = impl_->chunkCount++;
        char name[64];
        std::snprintf(name, sizeof(name), "chunk-%03llu.lua",
                      static_cast<unsigned long long>(ordinal));
        std::ofstream out(config_.directory / name, std::ios::binary | std::ios::trunc);
        if (out)
            out.write(source.data(), static_cast<std::streamsize>(source.size()));

        std::string entry = "{\"ordinal\":" + std::to_string(ordinal) + ",\"file\":";
        appendJsonString(entry, name);
        entry += ",\"sha256\":";
        appendJsonString(entry, digest);
        entry += ",\"bytes\":" + std::to_string(source.size());
        entry += ",\"substituted\":";
        entry += (substituted ? "true" : "false");
        entry += "}";
        impl_->chunkIndex.push_back(std::move(entry));
    }

    if (source.size() > impl_->largestChunk)
        impl_->largestChunk = source.size();
    if (config_.stopOnChunk > 0 && source.size() >= config_.stopOnChunk)
        stopRequested_ = true;

    return result;
}

// ---------------------------------------------------------------------------
// Value serialisation, driven from Lua through __cap_dump.
// ---------------------------------------------------------------------------

namespace
{

constexpr int kMaxDumpDepth = 96;

struct DumpState
{
    std::string out;
    std::unordered_map<const void*, std::uint64_t> ids;
    std::uint64_t nextId = 1;
    std::uint64_t nodes = 0;
    std::uint64_t nodeLimit = 8000000;
    bool truncated = false;
};

void encodeValue(lua_State* state, int index, DumpState& ds, int depth);

void encodeTable(lua_State* state, int index, DumpState& ds, int depth)
{
    const void* ptr = lua_topointer(state, index);
    const auto it = ds.ids.find(ptr);
    if (it != ds.ids.end())
    {
        ds.out += "{\"$ref\":" + std::to_string(it->second) + "}";
        return;
    }
    const std::uint64_t id = ds.nextId++;
    ds.ids.emplace(ptr, id);

    if (depth >= kMaxDumpDepth || ds.nodes >= ds.nodeLimit)
    {
        ds.truncated = true;
        ds.out += "{\"$t\":" + std::to_string(id) + ",\"cut\":true}";
        return;
    }

    ds.out += "{\"$t\":" + std::to_string(id) + ",\"m\":[";
    bool first = true;
    lua_pushnil(state);
    while (lua_next(state, index) != 0)
    {
        // key at -2, value at -1
        if (!first)
            ds.out.push_back(',');
        first = false;
        ds.out.push_back('[');
        encodeValue(state, lua_gettop(state) - 1, ds, depth + 1);
        ds.out.push_back(',');
        encodeValue(state, lua_gettop(state), ds, depth + 1);
        ds.out.push_back(']');
        ++ds.nodes;
        lua_pop(state, 1);
        if (ds.nodes >= ds.nodeLimit)
        {
            ds.truncated = true;
            lua_pop(state, 1);
            break;
        }
    }
    ds.out += "]}";
}

void encodeValue(lua_State* state, int index, DumpState& ds, int depth)
{
    const int absolute = index > 0 ? index : lua_gettop(state) + index + 1;
    switch (lua_type(state, absolute))
    {
    case LUA_TNIL:
        ds.out += "null";
        return;
    case LUA_TBOOLEAN:
        ds.out += lua_toboolean(state, absolute) ? "true" : "false";
        return;
    case LUA_TNUMBER:
        appendNumber(ds.out, lua_tonumber(state, absolute));
        return;
    case LUA_TVECTOR:
    {
        const float* v = lua_tovector(state, absolute);
        ds.out += "{\"$v\":[";
        appendNumber(ds.out, v[0]);
        ds.out.push_back(',');
        appendNumber(ds.out, v[1]);
        ds.out.push_back(',');
        appendNumber(ds.out, v[2]);
        ds.out += "]}";
        return;
    }
    case LUA_TSTRING:
    {
        std::size_t size = 0;
        const char* data = lua_tolstring(state, absolute, &size);
        appendJsonString(ds.out, data, size);
        return;
    }
    case LUA_TTABLE:
        encodeTable(state, absolute, ds, depth);
        return;
    case LUA_TFUNCTION:
    {
        const void* ptr = lua_topointer(state, absolute);
        auto emplaced = ds.ids.emplace(ptr, ds.nextId);
        if (emplaced.second)
            ++ds.nextId;
        ds.out += "{\"$f\":" + std::to_string(emplaced.first->second) +
                  ",\"c\":" + (lua_iscfunction(state, absolute) ? "true" : "false") + "}";
        return;
    }
    case LUA_TUSERDATA:
    case LUA_TLIGHTUSERDATA:
    {
        const void* ptr = lua_topointer(state, absolute);
        auto emplaced = ds.ids.emplace(ptr, ds.nextId);
        if (emplaced.second)
            ++ds.nextId;
        ds.out += "{\"$u\":" + std::to_string(emplaced.first->second) + "}";
        return;
    }
    case LUA_TBUFFER:
    {
        std::size_t size = 0;
        void* data = lua_tobuffer(state, absolute, &size);
        static const char* digits = "0123456789abcdef";
        std::string hex;
        hex.reserve(size * 2);
        for (std::size_t i = 0; i < size; ++i)
        {
            const unsigned char c = static_cast<const unsigned char*>(data)[i];
            hex.push_back(digits[c >> 4]);
            hex.push_back(digits[c & 0xf]);
        }
        ds.out += "{\"$b\":";
        appendJsonString(ds.out, hex);
        ds.out += "}";
        return;
    }
    case LUA_TTHREAD:
    {
        const void* ptr = lua_topointer(state, absolute);
        auto emplaced = ds.ids.emplace(ptr, ds.nextId);
        if (emplaced.second)
            ++ds.nextId;
        ds.out += "{\"$th\":" + std::to_string(emplaced.first->second) + "}";
        return;
    }
    default:
        ds.out += "{\"$x\":";
        appendJsonString(ds.out, lua_typename(state, lua_type(state, absolute)));
        ds.out += "}";
        return;
    }
}

int lCapDump(lua_State* state)
{
    VmCapture* capture = captureFromState(state);
    if (!capture)
        return 0;
    return capture->luaDump(state);
}

int lCapNote(lua_State* state)
{
    VmCapture* capture = captureFromState(state);
    if (!capture)
        return 0;
    return capture->luaNote(state);
}

int lCapGc(lua_State* state)
{
    VmCapture* capture = captureFromState(state);
    if (!capture)
        return 0;
    return capture->luaGc(state);
}

// Luau's sandbox removes `collectgarbage`, and the read-out needs a memory
// ceiling: indexing a sparse stream at a key with no entry can run a
// decryptor that allocates without bound.
int lCapMem(lua_State* state)
{
    lua_pushnumber(state, double(lua_gc(state, LUA_GCCOUNT, 0)) +
                          double(lua_gc(state, LUA_GCCOUNTB, 0)) / 1024.0);
    return 1;
}

int lCapStrings(lua_State* state)
{
    VmCapture* capture = captureFromState(state);
    if (!capture)
        return 0;
    capture->sweepStrings(state);
    return 0;
}

} // namespace

int VmCapture::luaDump(lua_State* state)
{
    const char* tag = luaL_optstring(state, 1, "value");
    if (!impl_->dumpOut)
    {
        lua_pushnil(state);
        return 1;
    }

    DumpState ds;
    ds.out.reserve(1 << 16);
    ds.out += "{\"seq\":" + std::to_string(impl_->dumpSequence);
    ds.out += ",\"tag\":";
    appendJsonString(ds.out, tag);
    ds.out += ",\"v\":";
    encodeValue(state, 2, ds, 0);
    if (ds.truncated)
        ds.out += ",\"truncated\":true";
    ds.out += "}\n";

    impl_->dumpOut.write(ds.out.data(), static_cast<std::streamsize>(ds.out.size()));
    lua_pushinteger(state, static_cast<int>(impl_->dumpSequence));
    ++impl_->dumpSequence;
    return 1;
}

int VmCapture::luaNote(lua_State* state)
{
    const char* tag = luaL_optstring(state, 1, "note");
    std::size_t size = 0;
    const char* data = luaL_optlstring(state, 2, "", &size);
    if (!impl_->dumpOut)
        return 0;
    std::string line = "{\"seq\":" + std::to_string(impl_->dumpSequence) + ",\"tag\":";
    appendJsonString(line, tag);
    line += ",\"note\":";
    appendJsonString(line, data, size);
    line += "}\n";
    impl_->dumpOut.write(line.data(), static_cast<std::streamsize>(line.size()));
    ++impl_->dumpSequence;
    return 0;
}

namespace
{

struct GcWalk
{
    global_State* global = nullptr;
    bool functions = false;
    std::vector<GCObject*> objects;
};

bool gcCollector(void* context, lua_Page*, GCObject* gco)
{
    GcWalk* walk = static_cast<GcWalk*>(context);
    // A dead object is still in its page until the sweep reaches it.
    // Handing one to Lua resurrects a value the collector has already
    // decided about.
    if (isdead(walk->global, gco))
        return false;
    const std::uint8_t tt = gco->gch.tt;
    if (tt == LUA_TTABLE || (walk->functions && tt == LUA_TFUNCTION))
        walk->objects.push_back(gco);
    return false;
}

} // namespace

int VmCapture::luaGc(lua_State* state)
{
    GcWalk walk;
    walk.global = state->global;
    walk.functions = lua_toboolean(state, 1) != 0;

    // Collected first, pushed afterwards: pushing grows the Lua stack, and
    // allocating during the walk would add pages to the structure being
    // walked.
    luaM_visitgco(state, &walk, &gcCollector);

    lua_createtable(state, static_cast<int>(walk.objects.size()), 0);
    int index = 1;
    for (GCObject* gco : walk.objects)
    {
        if (!lua_checkstack(state, 2))
            break;
        // These are brace-wrapped multi-statement macros, so each arm of the
        // choice needs a block of its own.
        if (gco->gch.tt == LUA_TTABLE)
        {
            sethvalue(state, state->top, gco2h(gco));
        }
        else
        {
            setclvalue(state, state->top, gco2cl(gco));
        }
        state->top++;
        lua_rawseti(state, -2, index++);
    }
    return 1;
}

namespace
{

// `luaG_getline` reads `abslineinfo[pc >> linegaplog2] + lineinfo[pc]`,
// so zeroing the per-instruction deltas and setting every baseline to
// `line` makes the whole prototype report that one line -- errors,
// `debug.info`, and tracebacks alike, because they all go through it.
// Everything the spoof is about to destroy, kept so the debugger can still be
// told the truth. Only populated while --spoof-lines is active.
struct OriginalLines
{
    std::vector<int> perInstruction;
    std::string source;
};
std::unordered_map<const void*, OriginalLines>& originalLineTable()
{
    static std::unordered_map<const void*, OriginalLines> table;
    return table;
}
bool gLinesSpoofed = false;

void spoofProtoLines(lua_State* L, Proto* proto, int line, bool stripSource,
                     std::unordered_set<Proto*>& seen)
{
    if (!proto || !seen.insert(proto).second)
        return;

    // Snapshot before anything is overwritten. Recording the resolved line per
    // instruction rather than the raw tables keeps the lookup a single index
    // and survives the spoof editing both arrays.
    {
        gLinesSpoofed = true;
        OriginalLines original;
        if (proto->lineinfo && proto->sizecode > 0)
        {
            original.perInstruction.reserve(static_cast<std::size_t>(proto->sizecode));
            for (int i = 0; i < proto->sizecode; ++i)
                original.perInstruction.push_back(luaG_getline(proto, i));
        }
        if (proto->source)
            original.source.assign(proto->source->data, proto->source->len);
        originalLineTable().emplace(static_cast<const void*>(proto), std::move(original));
    }

    // A formatted source string carries newlines; the original protected
    // file is one line. `debug.getinfo(f).source` / short_src expose that
    // difference, so flatten every newline (and tab) to a space. Done
    // here rather than in a Lua wrapper because a Lua getinfo is itself
    // detectable.
    if (stripSource && proto->source)
    {
        const TString* src = proto->source;
        bool dirty = false;
        for (unsigned k = 0; k < src->len; ++k)
        {
            const char ch = src->data[k];
            if (ch == 0x0a || ch == 0x0d || ch == 0x09)
            {
                dirty = true;
                break;
            }
        }
        if (dirty)
        {
            std::string flat(src->data, src->len);
            for (char& c : flat)
                if (c == 0x0a || c == 0x0d || c == 0x09)
                    c = 0x20;
            TString* ns = luaS_newlstr(L, flat.data(), flat.size());
            proto->source = ns;
            luaC_objbarrier(L, proto, ns);
        }
    }

    proto->linedefined = line;

    if (proto->lineinfo && proto->sizecode > 0)
    {
        for (int i = 0; i < proto->sizecode; ++i)
            proto->lineinfo[i] = 0;
        if (proto->abslineinfo)
        {
            const int last = (proto->sizecode - 1) >> proto->linegaplog2;
            for (int i = 0; i <= last; ++i)
                proto->abslineinfo[i] = line;
        }
    }

    for (int i = 0; i < proto->sizep; ++i)
        spoofProtoLines(L, proto->p[i], line, stripSource, seen);
}

} // namespace

int vmCaptureOriginalLine(const void* proto, int pc)
{
    const auto& table = originalLineTable();
    const auto found = table.find(proto);
    if (found == table.end() || pc < 0
        || pc >= static_cast<int>(found->second.perInstruction.size()))
        return -1;
    return found->second.perInstruction[static_cast<std::size_t>(pc)];
}

const char* vmCaptureOriginalSource(const void* proto)
{
    const auto& table = originalLineTable();
    const auto found = table.find(proto);
    return found == table.end() || found->second.source.empty()
        ? nullptr
        : found->second.source.c_str();
}

bool vmCaptureLinesAreSpoofed()
{
    return gLinesSpoofed;
}

void VmCapture::applyLineSpoof(lua_State* state, int index)
{
    if (config_.spoofLine <= 0)
        return;
    if (!lua_isfunction(state, index) || lua_iscfunction(state, index))
        return;
    const Closure* cl = static_cast<const Closure*>(lua_topointer(state, index));
    if (!cl || cl->isC || !cl->l.p)
        return;
    std::unordered_set<Proto*> seen;
    spoofProtoLines(state, cl->l.p, config_.spoofLine, config_.spoofSource, seen);
}

bool VmCapture::wantsGlobalLog() const noexcept { return config_.logGlobals; }

void VmCapture::logGlobalMiss(const char* name, std::size_t len)
{
    if (!impl_->globalsOut || !name || len == 0)
        return;
    std::string key(name, len);
    if (!impl_->globalsSeen.insert(key).second)
        return;
    impl_->globalsOut.write(key.data(), static_cast<std::streamsize>(key.size()));
    impl_->globalsOut.put(0x0a);
    impl_->globalsOut.flush();
}

namespace
{
int lGlobalLogIndex(lua_State* state)
{
    // upvalue 1: the original __index (the frozen global table).
    // args: (t, key). Forward the lookup; if it is nil and the key is
    // a string, record the miss.
    lua_pushvalue(state, lua_upvalueindex(1));
    lua_pushvalue(state, 2);
    lua_gettable(state, -2);
    if (lua_isnil(state, -1) && lua_type(state, 2) == LUA_TSTRING)
    {
        VmCapture* capture = captureFromState(state);
        if (capture && capture->wantsGlobalLog())
        {
            std::size_t len = 0;
            const char* key = lua_tolstring(state, 2, &len);
            capture->logGlobalMiss(key, len);
        }
    }
    return 1;
}
} // namespace

void vmCaptureInstallGlobalLog(lua_State* state)
{
    VmCapture* capture = captureFromState(state);
    if (!capture || !capture->wantsGlobalLog())
        return;
    // The thread's global table and its metatable's __index.
    lua_pushvalue(state, LUA_GLOBALSINDEX);
    if (!lua_getmetatable(state, -1))
    {
        lua_pop(state, 1);
        return;
    }
    lua_getfield(state, -1, "__index");
    if (!lua_istable(state, -1) && !lua_isfunction(state, -1))
    {
        lua_pop(state, 3);
        return;
    }
    // metatable is readonly after sandbox; make a fresh one that
    // forwards through our logger to the original __index.
    lua_pushcclosure(state, &lGlobalLogIndex, "__index", 1);
    lua_newtable(state);
    lua_insert(state, -2);
    lua_setfield(state, -2, "__index");
    lua_setmetatable(state, -3);
    lua_pop(state, 1);
}

void vmCaptureSpoofLines(lua_State* state, int index)
{
    lua_getfield(state, LUA_REGISTRYINDEX, "__customluau_vm_capture");
    void* p = lua_touserdata(state, -1);
    lua_pop(state, 1);
    if (p)
        static_cast<VmCapture*>(p)->applyLineSpoof(state, index);
}

void VmCapture::install(lua_State* state)
{
    lua_pushlightuserdata(state, this);
    lua_setfield(state, LUA_REGISTRYINDEX, "__customluau_vm_capture");

    if (!config_.inputs.empty())
    {
        lua_createtable(state, static_cast<int>(config_.inputs.size()), 0);
        int index = 1;
        for (const std::filesystem::path& path : config_.inputs)
        {
            std::ifstream in(path, std::ios::binary);
            if (!in)
            {
                diagnostics_.push_back("cannot read input " + path.string());
                continue;
            }
            std::stringstream buffer;
            buffer << in.rdbuf();
            const std::string text = buffer.str();
            lua_pushlstring(state, text.data(), text.size());
            lua_rawseti(state, -2, index++);
        }
        lua_setglobal(state, "__cap_input");
    }

    if (!config_.dumpValues)
        return;

    lua_pushcfunction(state, lCapDump, "__cap_dump");
    lua_setglobal(state, "__cap_dump");
    lua_pushcfunction(state, lCapNote, "__cap_note");
    lua_setglobal(state, "__cap_note");
    lua_pushcfunction(state, lCapStrings, "__cap_strings");
    lua_setglobal(state, "__cap_strings");
    lua_pushcfunction(state, lCapGc, "__cap_gc");
    lua_setglobal(state, "__cap_gc");
    lua_pushcfunction(state, lCapMem, "__cap_mem");
    lua_setglobal(state, "__cap_mem");
}

void VmCapture::startRun()
{
    if (config_.traceUpvalue >= 0 && impl_->trace.empty())
        impl_->trace.resize(static_cast<std::size_t>(config_.traceSize));
    impl_->started = std::chrono::steady_clock::now();
    if (config_.runSeconds > 0.0)
    {
        impl_->deadline = impl_->started +
            std::chrono::milliseconds(static_cast<long long>(config_.runSeconds * 1000.0));
    }
    impl_->interrupts = 0;
    impl_->nextStringSweep = config_.stringSweepInterrupts;
    if (config_.stackProfileMs > 0)
    {
        impl_->nextStackSample = impl_->started +
            std::chrono::milliseconds(static_cast<long long>(config_.stackProfileMs));
    }
}

const char* VmCapture::stop(lua_State* state, const char* reason)
{
    dumpFrames(state, reason);
    return reason;
}

const char* VmCapture::poll(lua_State* state)
{
    ++impl_->interrupts;

    if (config_.traceUpvalue >= 0 && !impl_->trace.empty())
    {
        CallInfo* ci = state->ci;
        if (ci > state->base_ci && ttisfunction(ci->func))
        {
            Closure* cl = clvalue(ci->func);
            if (!cl->isC && cl->nupvalues > config_.traceUpvalue)
            {
                const TValue* slot = &cl->l.uprefs[config_.traceUpvalue];
                if (ttisupval(slot))
                    slot = upvalue(slot)->v;
                if (ttisnumber(slot))
                {
                    if (impl_->traceFingerprints.find(cl) ==
                        impl_->traceFingerprints.end())
                    {
                        std::string print;
                        for (int u = 0; u < cl->nupvalues; ++u)
                        {
                            const TValue* uv = &cl->l.uprefs[u];
                            if (ttisupval(uv))
                                uv = upvalue(uv)->v;
                            if (!ttistable(uv))
                                continue;
                            LuaTable* h = hvalue(uv);
                            if (h->sizearray < 4 || !ttisnumber(&h->array[0]))
                                continue;
                            if (!print.empty())
                                print.push_back(' ');
                            print += std::to_string(h->sizearray);
                            print.push_back(':');
                            // 12, not 6: a 6-entry head collides across
                            // prototypes and misattributes one closure's
                            // pcs to several of them. 10+ was measured
                            // collision-free on the control.
                            for (int e = 0; e < 12 && e < h->sizearray; ++e)
                            {
                                if (e)
                                    print.push_back('.');
                                if (ttisnumber(&h->array[e]))
                                    print += std::to_string(
                                        static_cast<long long>(nvalue(&h->array[e])));
                                else
                                    print.push_back('?');
                            }
                        }
                        impl_->traceFingerprints.emplace(cl, std::move(print));
                    }
                    // Keyed by the closure, not its prototype: this
                    // interpreter is recursive, so every guest frame runs on a
                    // closure sharing one prototype. Keying by prototype
                    // interleaves the program counters of different guest
                    // functions into one apparent cycle.
                    impl_->trace[impl_->traceHead] =
                        std::make_pair(static_cast<const void*>(cl), nvalue(slot));
                    if (++impl_->traceHead == impl_->trace.size())
                    {
                        impl_->traceHead = 0;
                        impl_->traceWrapped = true;
                    }
                }
            }
        }
    }

    if (stopRequested_)
        return stop(state, "__chunk_captured__");

    if (config_.runInstructions > 0 && impl_->interrupts >= config_.runInstructions)
        return stop(state, "__budget__");

    // Reading the clock on every interrupt would dominate the run; this is
    // rare enough to be free and frequent enough to be prompt.
    if ((impl_->interrupts & 0xffff) == 0)
    {
        const auto now = std::chrono::steady_clock::now();
        if (config_.runSeconds > 0.0 && now >= impl_->deadline)
            return stop(state, "__deadline__");
        if (config_.stackProfileMs > 0 && now >= impl_->nextStackSample)
        {
            impl_->nextStackSample = now +
                std::chrono::milliseconds(static_cast<long long>(config_.stackProfileMs));
            sampleStack(state);
        }
    }

    if (config_.strings && config_.stringSweepInterrupts > 0 &&
        impl_->interrupts >= impl_->nextStringSweep)
    {
        impl_->nextStringSweep = impl_->interrupts + config_.stringSweepInterrupts;
        sweepStrings(state);
    }

    return nullptr;
}

void VmCapture::sampleStack(lua_State* state)
{
    // Walk the real CallInfo chain rather than lua_getinfo: the frames of
    // interest are all on the same source line, and what separates them is
    // the prototype and the saved program counter.
    std::string key;
    int depth = 0;
    for (CallInfo* ci = state->ci; ci > state->base_ci && depth < 10; --ci, ++depth)
    {
        if (!ttisfunction(ci->func))
            break;
        Closure* cl = clvalue(ci->func);
        char frame[64];
        if (cl->isC)
        {
            std::snprintf(frame, sizeof(frame), "C:%p", static_cast<void*>(cl));
        }
        else
        {
            Proto* proto = cl->l.p;
            const int pc = proto && ci->savedpc
                ? static_cast<int>(ci->savedpc - proto->code)
                : -1;
            std::snprintf(frame, sizeof(frame), "%p@%d", static_cast<void*>(proto), pc);
            if (proto)
                impl_->stackProtos.insert(proto);
            if (depth == 0 && proto)
            {
                const std::uint64_t id =
                    (reinterpret_cast<std::uint64_t>(proto) << 20) ^
                    static_cast<std::uint64_t>(pc & 0xfffff);
                ++impl_->siteSamples[id];
                impl_->siteProto[id] = proto;
                impl_->sitePc[id] = pc;
                if (config_.watch)
                    watchFrame(ci, cl);
            }
        }
        if (!key.empty())
            key += " < ";
        key += frame;
    }
    if (key.empty())
        key = "?";
    ++impl_->stackSamples[key];
    ++impl_->stackSampleCount;
}
void VmCapture::onProtectedError(lua_State* state)
{
    ++impl_->errorCount;
    if (impl_->errorSites.size() >= 4096)
        return;

    // The error object is on the stack top. Only read it when it is
    // already a string: `lua_tolstring` would coerce the slot in place
    // and that slot belongs to the guest.
    std::string key;
    if (lua_type(state, -1) == LUA_TSTRING)
    {
        std::size_t size = 0;
        const char* data = lua_tolstring(state, -1, &size);
        appendJsonString(key, data, size > 300 ? 300 : size);
    }
    else
    {
        key = "<";
        key += lua_typename(state, lua_type(state, -1));
        key += ">";
    }

    // Where it was raised. Same reasoning as the profile: the source
    // line is 3 for every frame of a protected file, so the frame is
    // identified by prototype and program counter.
    key += "  @";
    int depth = 0;
    for (CallInfo* ci = state->ci; ci > state->base_ci && depth < 4; --ci, ++depth)
    {
        if (!ttisfunction(ci->func))
            break;
        Closure* cl = clvalue(ci->func);
        char frame[48];
        if (cl->isC)
        {
            std::snprintf(frame, sizeof(frame), " C");
        }
        else
        {
            Proto* proto = cl->l.p;
            const int pc = proto && ci->savedpc
                ? static_cast<int>(ci->savedpc - proto->code)
                : -1;
            std::snprintf(frame, sizeof(frame), " %p@%d",
                          static_cast<void*>(proto), pc);
        }
        key += frame;
    }
    ++impl_->errorSites[key];
}

void VmCapture::watchFrame(CallInfo* ci, Closure* cl)
{
    // A slot that takes thousands of distinct values is a scratch
    // register and says nothing; the cap keeps it from crowding out
    // the ones that cycle over a small set.
    const std::size_t cap = 8192;
    for (int i = 0; i < cl->nupvalues; ++i)
    {
        const TValue* slot = &cl->l.uprefs[i];
        if (ttisupval(slot))
            slot = upvalue(slot)->v;
        if (!ttisnumber(slot))
            continue;
        auto& values = impl_->watched[i];
        if (values.size() < cap || values.count(nvalue(slot)))
            ++values[nvalue(slot)];
    }
    const int registers = static_cast<int>(ci->top - ci->base);
    for (int i = 0; i < registers && i < 64; ++i)
    {
        if (!ttisnumber(ci->base + i))
            continue;
        auto& values = impl_->watched[1000 + i];
        if (values.size() < cap || values.count(nvalue(ci->base + i)))
            ++values[nvalue(ci->base + i)];
    }
}

void VmCapture::sweepStrings(lua_State* state)
{
    if (!config_.strings || impl_->stringsFull || !impl_->stringsOut || !state)
        return;

    ++impl_->sweeps;
    global_State* g = state->global;
    std::string line;
    for (int bucket = 0; bucket < g->strt.size; ++bucket)
    {
        for (TString* ts = g->strt.hash[bucket]; ts != nullptr; ts = ts->next)
        {
            if (ts->len < config_.stringMinLength)
                continue;
            std::string text(getstr(ts), ts->len);
            if (!impl_->stringsSeen.insert(text).second)
                continue;
            line.clear();
            appendJsonString(line, text);
            line.push_back('\n');
            impl_->stringsOut.write(line.data(), static_cast<std::streamsize>(line.size()));
            ++impl_->stringsWritten;
            if (impl_->stringsWritten >= config_.stringLimit)
            {
                impl_->stringsFull = true;
                diagnostics_.push_back("string sweep hit its limit of " +
                                       std::to_string(config_.stringLimit));
                return;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Heap walk. Every live table in the interpreter, keyed by address, so the
// pipeline can find the guest's structures without the script having to
// cooperate by handing them over.
// ---------------------------------------------------------------------------

namespace
{

struct HeapWalk
{
    lua_State* state = nullptr;
    std::ofstream* out = nullptr;
    std::uint64_t tables = 0;
    std::string line;
};

void appendTValue(std::string& out, const TValue* v)
{
    char buffer[32];
    switch (ttype(v))
    {
    case LUA_TNIL:
        out += "null";
        break;
    case LUA_TBOOLEAN:
        out += (bvalue(v) ? "true" : "false");
        break;
    case LUA_TNUMBER:
        appendNumber(out, nvalue(v));
        break;
    case LUA_TSTRING:
    {
        const TString* ts = tsvalue(v);
        appendJsonString(out, getstr(ts), ts->len);
        break;
    }
    case LUA_TTABLE:
        std::snprintf(buffer, sizeof(buffer), "%p", static_cast<const void*>(hvalue(v)));
        out += "{\"$t\":";
        appendJsonString(out, buffer);
        out += "}";
        break;
    case LUA_TFUNCTION:
        std::snprintf(buffer, sizeof(buffer), "%p", static_cast<const void*>(clvalue(v)));
        out += "{\"$f\":";
        appendJsonString(out, buffer);
        out += "}";
        break;
    default:
        if (iscollectable(v))
            std::snprintf(buffer, sizeof(buffer), "%p", static_cast<const void*>(gcvalue(v)));
        else
            std::snprintf(buffer, sizeof(buffer), "%s", "-");
        out += "{\"$o\":";
        appendJsonString(out, buffer);
        out += ",\"tt\":" + std::to_string(ttype(v)) + "}";
        break;
    }
}

bool heapVisitor(void* context, lua_Page*, GCObject* gco)
{
    HeapWalk* walk = static_cast<HeapWalk*>(context);
    if (gco->gch.tt != LUA_TTABLE)
        return false;

    LuaTable* t = gco2h(gco);
    const int arraySize = t->sizearray;
    const int nodeSize = t->node == nullptr ? 0 : (1 << t->lsizenode);

    char address[32];
    std::snprintf(address, sizeof(address), "%p", static_cast<const void*>(t));

    std::string& line = walk->line;
    line.clear();
    line += "{\"id\":";
    appendJsonString(line, address);
    line += ",\"a\":[";
    for (int i = 0; i < arraySize; ++i)
    {
        if (i > 0)
            line.push_back(',');
        appendTValue(line, &t->array[i]);
    }
    line += "],\"h\":[";
    bool first = true;
    lua_State* L = walk->state;
    (void)L;
    for (int i = 0; i < nodeSize; ++i)
    {
        LuaNode* node = gnode(t, i);
        if (ttisnil(gval(node)))
            continue;
        if (!first)
            line.push_back(',');
        first = false;
        line.push_back('[');
        TValue key;
        getnodekey(L, &key, node);
        appendTValue(line, &key);
        line.push_back(',');
        appendTValue(line, gval(node));
        line.push_back(']');
    }
    line += "]}\n";

    // A table with nothing in it says nothing about the guest and there are
    // very many of them.
    if (arraySize == 0 && first)
        return false;

    walk->out->write(line.data(), static_cast<std::streamsize>(line.size()));
    ++walk->tables;
    return false;
}

} // namespace

void VmCapture::dumpHeap(lua_State* state)
{
    if (!config_.heap || !state)
        return;
    std::ofstream out(config_.directory / "heap.jsonl", std::ios::binary | std::ios::trunc);
    if (!out)
    {
        diagnostics_.push_back("cannot write heap.jsonl");
        return;
    }
    HeapWalk walk;
    walk.state = state;
    walk.out = &out;
    walk.line.reserve(1 << 16);
    luaM_visitgco(state, &walk, &heapVisitor);
    impl_->heapTables = walk.tables;
    diagnostics_.push_back("heap: " + std::to_string(walk.tables) + " tables");
}

namespace
{

bool collectProtos(void* context, lua_Page*, GCObject* gco)
{
    if (gco->gch.tt == LUA_TPROTO)
        static_cast<std::unordered_set<const void*>*>(context)->insert(gco2p(gco));
    return false;
}

void describeConstant(std::string& out, const TValue* k)
{
    switch (ttype(k))
    {
    case LUA_TSTRING:
    {
        const TString* ts = tsvalue(k);
        const std::size_t shown = ts->len > 96 ? 96 : ts->len;
        appendJsonString(out, getstr(ts), shown);
        if (shown < ts->len)
            out += "..";
        break;
    }
    case LUA_TNUMBER:
        appendNumber(out, nvalue(k));
        break;
    case LUA_TBOOLEAN:
        out += bvalue(k) ? "true" : "false";
        break;
    case LUA_TNIL:
        out += "nil";
        break;
    default:
        out += "<";
        out += std::to_string(ttype(k));
        out += ">";
        break;
    }
}

// The K operand of the instructions that carry one. Anything else has no
// constant to name and is reported by its opcode alone.
int constantOperand(std::uint32_t instruction, std::uint32_t auxiliary)
{
    switch (LUAU_INSN_OP(instruction))
    {
    case LOP_LOADK:
        return LUAU_INSN_D(instruction);
    case LOP_GETGLOBAL:
    case LOP_SETGLOBAL:
    case LOP_GETTABLEKS:
    case LOP_SETTABLEKS:
    case LOP_NAMECALL:
        return static_cast<int>(auxiliary);
    default:
        return -1;
    }
}

// Writes one prototype's instructions between two program counters,
// stepping by instruction length so auxiliary words are not decoded as
// instructions. `mark` is flagged in the margin when it is reached.
void writeDisassembly(std::ostream& out, const Proto* proto, int from, int to, int mark)
{
    if (from < 0)
        from = 0;
    if (to > proto->sizecode)
        to = proto->sizecode;

    // A window that starts mid-instruction would decode the rest of the
    // prototype at the wrong stride, so walk from the top to find the
    // first real instruction boundary at or after `from`.
    int i = 0;
    while (i < from && i < proto->sizecode)
        i += Luau::getOpLength(LuauOpcode(LUAU_INSN_OP(proto->code[i])));

    for (; i < to; )
    {
        const std::uint32_t instruction = proto->code[i];
        const int length = Luau::getOpLength(LuauOpcode(LUAU_INSN_OP(instruction)));
        const std::uint32_t auxiliary =
            (length > 1 && i + 1 < proto->sizecode) ? proto->code[i + 1] : 0;
        std::string line = formatLuauAssemblyInstruction(instruction, auxiliary);
        const int kindex = constantOperand(instruction, auxiliary);
        if (kindex >= 0 && kindex < proto->sizek)
        {
            line += "   ; ";
            describeConstant(line, &proto->k[kindex]);
        }
        out << (i == mark ? " >>" : "   ") << i << "  " << line << '\n';
        i += length > 0 ? length : 1;
    }
}

} // namespace

void VmCapture::writeProfile(lua_State* state)
{
    std::ofstream profile(config_.directory / "profile.txt",
                          std::ios::binary | std::ios::trunc);
    if (!profile)
        return;

    profile << impl_->stackSampleCount << " samples\n\n";

    std::vector<std::pair<std::string, std::uint64_t>> shapes(
        impl_->stackSamples.begin(), impl_->stackSamples.end());
    std::sort(shapes.begin(), shapes.end(),
              [](const std::pair<std::string, std::uint64_t>& a,
                 const std::pair<std::string, std::uint64_t>& b) { return a.second > b.second; });
    profile << "== stack shapes (proto@pc, innermost first) ==\n";
    std::size_t shown = 0;
    for (const auto& entry : shapes)
    {
        profile << entry.second << "  " << entry.first << '\n';
        if (++shown >= 40)
            break;
    }

    // A prototype sampled early can have been collected since. Ask the heap
    // which ones are still there rather than dereferencing a stale pointer.
    std::unordered_set<const void*> live;
    if (state)
        luaM_visitgco(state, &live, &collectProtos);

    std::vector<std::pair<std::uint64_t, std::uint64_t>> sites(
        impl_->siteSamples.begin(), impl_->siteSamples.end());
    std::sort(sites.begin(), sites.end(),
              [](const std::pair<std::uint64_t, std::uint64_t>& a,
                 const std::pair<std::uint64_t, std::uint64_t>& b) { return a.second > b.second; });

    profile << "\n== hot sites ==\n";
    shown = 0;
    for (const auto& site : sites)
    {
        const void* ptr = impl_->siteProto[site.first];
        const int pc = impl_->sitePc[site.first];
        profile << "\n-- " << site.second << " samples  proto " << ptr
                << " pc " << pc << '\n';
        if (live.find(ptr) == live.end())
        {
            profile << "   (prototype no longer live; not disassembled)\n";
        }
        else
        {
            const Proto* proto = static_cast<const Proto*>(ptr);
            profile << "   name " << (proto->debugname ? getstr(proto->debugname) : "?")
                    << "  linedefined " << proto->linedefined
                    << "  code " << proto->sizecode
                    << "  k " << proto->sizek
                    << "  upvals " << int(proto->nups) << '\n';

            writeDisassembly(profile, proto, pc - 20, pc + 20, pc);

            profile << "   constants:\n";
            const int limit = proto->sizek > 96 ? 96 : proto->sizek;
            for (int i = 0; i < limit; ++i)
            {
                std::string text;
                describeConstant(text, &proto->k[i]);
                profile << "     K" << i << " " << text << '\n';
            }
        }
        if (++shown >= 8)
            break;
    }

    if (config_.watch)
    {
        profile << "\n== numeric slots of the innermost frame ==\n";
        profile << "   (U<n> upvalue, R<n> register; range and the values seen most)\n";
        std::vector<int> slots;
        for (const auto& entry : impl_->watched)
            slots.push_back(entry.first);
        std::sort(slots.begin(), slots.end());
        for (int slot : slots)
        {
            const auto& values = impl_->watched[slot];
            std::vector<std::pair<double, std::uint64_t>> sorted(values.begin(), values.end());
            std::sort(sorted.begin(), sorted.end(),
                      [](const std::pair<double, std::uint64_t>& a,
                         const std::pair<double, std::uint64_t>& b) { return a.second > b.second; });
            double low = sorted.empty() ? 0 : sorted[0].first;
            double high = low;
            for (const auto& entry : sorted)
            {
                low = entry.first < low ? entry.first : low;
                high = entry.first > high ? entry.first : high;
            }
            profile << (slot >= 1000 ? "   R" : "   U") << (slot >= 1000 ? slot - 1000 : slot)
                    << "  distinct=" << values.size()
                    << " range=[" << low << ".." << high << "]  top:";
            for (std::size_t i = 0; i < sorted.size() && i < 8; ++i)
                profile << ' ' << sorted[i].first << "x" << sorted[i].second;
            profile << '\n';
        }
    }

    profile << "\n== small prototypes on sampled stacks, in full ==\n";
    for (const void* ptr : impl_->stackProtos)
    {
        if (live.find(ptr) == live.end())
            continue;
        const Proto* proto = static_cast<const Proto*>(ptr);
        if (proto->sizecode > 512)
            continue;
        profile << "\n-- proto " << ptr
                << " name " << (proto->debugname ? getstr(proto->debugname) : "?")
                << " code " << proto->sizecode
                << " k " << proto->sizek
                << " upvals " << int(proto->nups) << '\n';
        writeDisassembly(profile, proto, 0, proto->sizecode, -1);
        profile << "   constants:\n";
        for (int i = 0; i < proto->sizek; ++i)
        {
            std::string text;
            describeConstant(text, &proto->k[i]);
            profile << "     K" << i << " " << text << '\n';
        }
    }
}

namespace
{

// Deep serialisation of raw values. The stack-based encoder used by
// __cap_dump cannot be used here: a frame's registers and a closure's
// upvalues are TValues that never appear on the Lua stack, and pushing them
// there during an interrupt would disturb the frame being examined.
struct DeepState
{
    std::string out;
    std::unordered_map<const void*, std::uint64_t> ids;
    std::uint64_t nextId = 1;
    std::uint64_t nodes = 0;
    std::uint64_t nodeLimit = 4000000;
    bool truncated = false;
};

void encodeDeep(lua_State* L, DeepState& ds, const TValue* v, int depth);

void encodeDeepTable(lua_State* L, DeepState& ds, LuaTable* t, int depth)
{
    const auto it = ds.ids.find(t);
    if (it != ds.ids.end())
    {
        ds.out += "{\"$ref\":" + std::to_string(it->second) + "}";
        return;
    }
    const std::uint64_t id = ds.nextId++;
    ds.ids.emplace(t, id);

    if (depth > 40 || ds.nodes >= ds.nodeLimit)
    {
        ds.truncated = true;
        ds.out += "{\"$t\":" + std::to_string(id) + ",\"cut\":true}";
        return;
    }

    ds.out += "{\"$t\":" + std::to_string(id) + ",\"a\":[";
    for (int i = 0; i < t->sizearray; ++i)
    {
        if (i > 0)
            ds.out.push_back(',');
        encodeDeep(L, ds, &t->array[i], depth + 1);
        ++ds.nodes;
    }
    ds.out += "],\"h\":[";
    const int nodeSize = t->node == nullptr ? 0 : (1 << t->lsizenode);
    bool first = true;
    for (int i = 0; i < nodeSize; ++i)
    {
        LuaNode* node = gnode(t, i);
        if (ttisnil(gval(node)))
            continue;
        if (!first)
            ds.out.push_back(',');
        first = false;
        ds.out.push_back('[');
        TValue key;
        getnodekey(L, &key, node);
        encodeDeep(L, ds, &key, depth + 1);
        ds.out.push_back(',');
        encodeDeep(L, ds, gval(node), depth + 1);
        ds.out.push_back(']');
        ++ds.nodes;
        if (ds.nodes >= ds.nodeLimit)
        {
            ds.truncated = true;
            break;
        }
    }
    ds.out += "]}";
}

void encodeDeepClosure(lua_State* L, DeepState& ds, Closure* cl, int depth)
{
    const auto it = ds.ids.find(cl);
    if (it != ds.ids.end())
    {
        ds.out += "{\"$ref\":" + std::to_string(it->second) + "}";
        return;
    }
    const std::uint64_t id = ds.nextId++;
    ds.ids.emplace(cl, id);

    ds.out += "{\"$f\":" + std::to_string(id);
    // The closure's own address, not just its prototype's. `--capture-trace`
    // keys every sample by closure, and these interpreters are recursive -- many
    // closures share one prototype -- so without this the trace and a frames
    // dump have no join key and a traced guest pc cannot be attributed to a
    // guest prototype.
    {
        char address[32];
        std::snprintf(address, sizeof(address), "%p", static_cast<void*>(cl));
        ds.out += ",\"addr\":";
        appendJsonString(ds.out, address);
    }
    ds.out += ",\"c\":";
    ds.out += cl->isC ? "true" : "false";
    if (!cl->isC && cl->l.p)
    {
        ds.out += ",\"name\":";
        appendJsonString(ds.out, cl->l.p->debugname ? getstr(cl->l.p->debugname) : "");
        ds.out += ",\"code\":" + std::to_string(cl->l.p->sizecode);
        char address[32];
        std::snprintf(address, sizeof(address), "%p", static_cast<void*>(cl->l.p));
        ds.out += ",\"proto\":";
        appendJsonString(ds.out, address);
    }
    if (depth > 40 || ds.nodes >= ds.nodeLimit)
    {
        ds.truncated = true;
        ds.out += ",\"cut\":true}";
        return;
    }
    ds.out += ",\"up\":[";
    const int upvalues = cl->nupvalues;
    for (int i = 0; i < upvalues; ++i)
    {
        if (i > 0)
            ds.out.push_back(',');
        const TValue* slot = cl->isC ? &cl->c.upvals[i] : &cl->l.uprefs[i];
        if (!cl->isC && ttisupval(slot))
            slot = ttisupval(slot) ? upvalue(slot)->v : slot;
        encodeDeep(L, ds, slot, depth + 1);
        ++ds.nodes;
    }
    ds.out += "]}";
}

void encodeDeep(lua_State* L, DeepState& ds, const TValue* v, int depth)
{
    switch (ttype(v))
    {
    case LUA_TNIL:
        ds.out += "null";
        return;
    case LUA_TBOOLEAN:
        ds.out += bvalue(v) ? "true" : "false";
        return;
    case LUA_TNUMBER:
        appendNumber(ds.out, nvalue(v));
        return;
    case LUA_TSTRING:
    {
        const TString* ts = tsvalue(v);
        appendJsonString(ds.out, getstr(ts), ts->len);
        return;
    }
    case LUA_TTABLE:
        encodeDeepTable(L, ds, hvalue(v), depth);
        return;
    case LUA_TFUNCTION:
        encodeDeepClosure(L, ds, clvalue(v), depth);
        return;
    case LUA_TVECTOR:
    {
        const float* f = vvalue(v);
        ds.out += "{\"$v\":[";
        appendNumber(ds.out, f[0]);
        ds.out.push_back(',');
        appendNumber(ds.out, f[1]);
        ds.out.push_back(',');
        appendNumber(ds.out, f[2]);
        ds.out += "]}";
        return;
    }
    case LUA_TBUFFER:
    {
        Buffer* b = bufvalue(v);
        static const char* digits = "0123456789abcdef";
        std::string hex;
        hex.reserve(std::size_t(b->len) * 2);
        for (unsigned i = 0; i < b->len; ++i)
        {
            const unsigned char c = static_cast<unsigned char>(b->data[i]);
            hex.push_back(digits[c >> 4]);
            hex.push_back(digits[c & 0xf]);
        }
        ds.out += "{\"$b\":";
        appendJsonString(ds.out, hex);
        ds.out += "}";
        return;
    }
    default:
    {
        char address[32];
        if (iscollectable(v))
            std::snprintf(address, sizeof(address), "%p", static_cast<void*>(gcvalue(v)));
        else
            std::snprintf(address, sizeof(address), "%s", "-");
        ds.out += "{\"$o\":";
        appendJsonString(ds.out, address);
        ds.out += ",\"tt\":" + std::to_string(ttype(v)) + "}";
        return;
    }
    }
}

} // namespace

void VmCapture::dumpFrames(lua_State* state, std::string_view reason)
{
    if (!config_.frames || !state)
        return;

    char name[64];
    std::snprintf(name, sizeof(name), "frames-%llu.json",
                  static_cast<unsigned long long>(impl_->frameDumps));
    std::ofstream out(config_.directory / name, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        diagnostics_.push_back("cannot write frames dump");
        return;
    }

    DeepState ds;
    ds.nodeLimit = config_.frameNodeLimit;
    ds.out.reserve(1 << 20);
    ds.out += "{\"reason\":";
    appendJsonString(ds.out, reason);
    ds.out += ",\"frames\":[";

    bool firstFrame = true;
    for (CallInfo* ci = state->ci; ci > state->base_ci; --ci)
    {
        if (!ttisfunction(ci->func))
            continue;
        Closure* cl = clvalue(ci->func);
        if (!firstFrame)
            ds.out.push_back(',');
        firstFrame = false;

        int pc = -1;
        if (!cl->isC && cl->l.p && ci->savedpc)
            pc = static_cast<int>(ci->savedpc - cl->l.p->code);

        ds.out += "{\"pc\":" + std::to_string(pc);
        ds.out += ",\"f\":";
        encodeDeepClosure(state, ds, cl, 0);
        ds.out += ",\"r\":[";
        if (!cl->isC)
        {
            const int registers = static_cast<int>(ci->top - ci->base);
            for (int i = 0; i < registers; ++i)
            {
                if (i > 0)
                    ds.out.push_back(',');
                encodeDeep(state, ds, ci->base + i, 1);
            }
        }
        ds.out += "]}";
        if (ds.nodes >= ds.nodeLimit)
        {
            ds.truncated = true;
            break;
        }
    }

    ds.out += "],\"truncated\":";
    ds.out += ds.truncated ? "true" : "false";
    ds.out += "}\n";
    out.write(ds.out.data(), static_cast<std::streamsize>(ds.out.size()));
    ++impl_->frameDumps;
    diagnostics_.push_back(std::string("frames dumped on ") + std::string(reason) +
                           (ds.truncated ? " (truncated)" : ""));
}

void VmCapture::writeTrace()
{
    std::ofstream out(config_.directory / "trace.txt",
                      std::ios::binary | std::ios::trunc);
    if (!out || impl_->trace.empty())
        return;

    const std::size_t count = impl_->traceWrapped ? impl_->trace.size() : impl_->traceHead;
    const std::size_t start = impl_->traceWrapped ? impl_->traceHead : 0;
    out << count << " samples of upvalue " << config_.traceUpvalue
        << (impl_->traceWrapped ? " (ring wrapped; oldest first)\n" : "\n");

    // Run-length encoded: a loop writes the same short sequence
    // millions of times and printing it verbatim would say nothing.
    // The whole ring, not a 20,000-step tail: a prototype that runs early
    // scrolls out of a short window and then looks as if it never ran.
    const std::size_t tail = count;
    std::vector<std::string> lines;
    std::string previous;
    std::uint64_t repeats = 0;
    for (std::size_t i = count - tail; i < count; ++i)
    {
        const auto& entry = impl_->trace[(start + i) % impl_->trace.size()];
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%p@%.17g", entry.first, entry.second);
        const std::string current(buffer);
        if (current == previous)
        {
            ++repeats;
            continue;
        }
        if (!previous.empty())
            lines.push_back(previous + (repeats > 1 ? " x" + std::to_string(repeats) : ""));
        previous = current;
        repeats = 1;
    }
    if (!previous.empty())
        lines.push_back(previous + (repeats > 1 ? " x" + std::to_string(repeats) : ""));

    out << "\n== closures, fingerprinted while executing ==\n";
    for (const auto& entry : impl_->traceFingerprints)
    {
        char address[32];
        std::snprintf(address, sizeof(address), "%p", entry.first);
        out << address << ' ' << entry.second << '\n';
    }

    out << "\n== last " << lines.size() << " distinct steps ==\n";
    for (const std::string& line : lines)
        out << line << '\n';
}

void VmCapture::finish(lua_State* state, bool ok, std::string_view error)
{
    if (config_.strings && state)
        sweepStrings(state);
    if (config_.heap && state)
        dumpHeap(state);

    if (impl_->stringsOut)
        impl_->stringsOut.flush();
    if (impl_->dumpOut)
        impl_->dumpOut.flush();

    if (config_.chunks)
    {
        std::ofstream index(config_.directory / "chunks.json",
                            std::ios::binary | std::ios::trunc);
        if (index)
        {
            index << "[\n";
            for (std::size_t i = 0; i < impl_->chunkIndex.size(); ++i)
            {
                index << "  " << impl_->chunkIndex[i];
                if (i + 1 < impl_->chunkIndex.size())
                    index << ',';
                index << '\n';
            }
            index << "]\n";
        }
    }

    if (config_.stackProfileMs > 0)
        writeProfile(state);

    if (config_.traceUpvalue >= 0)
        writeTrace();

    if (config_.errors)
    {
        std::vector<std::pair<std::string, std::uint64_t>> sites(
            impl_->errorSites.begin(), impl_->errorSites.end());
        std::sort(sites.begin(), sites.end(),
                  [](const std::pair<std::string, std::uint64_t>& a,
                     const std::pair<std::string, std::uint64_t>& b) { return a.second > b.second; });
        std::ofstream out(config_.directory / "errors.txt",
                          std::ios::binary | std::ios::trunc);
        if (out)
        {
            out << impl_->errorCount << " protected errors, "
                << sites.size() << " distinct\n\n";
            for (const auto& site : sites)
                out << site.second << "  " << site.first << '\n';
        }
    }

    if (!config_.statusPath.empty())
    {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - impl_->started)
                                 .count();
        std::string json = "{\n";
        json += "  \"ran_ok\": ";
        json += ok ? "true" : "false";
        json += ",\n  \"error\": ";
        appendJsonString(json, error);
        json += ",\n  \"seconds\": " + std::to_string(elapsed / 1000.0);
        json += ",\n  \"interrupts\": " + std::to_string(impl_->interrupts);
        json += ",\n  \"chunks\": " + std::to_string(impl_->chunkCount);
        json += ",\n  \"largest_chunk\": " + std::to_string(impl_->largestChunk);
        json += ",\n  \"strings\": " + std::to_string(impl_->stringsWritten);
        json += ",\n  \"string_sweeps\": " + std::to_string(impl_->sweeps);
        json += ",\n  \"strings_truncated\": ";
        json += impl_->stringsFull ? "true" : "false";
        json += ",\n  \"dumps\": " + std::to_string(impl_->dumpSequence);
        json += ",\n  \"heap_tables\": " + std::to_string(impl_->heapTables);
        json += ",\n  \"frame_dumps\": " + std::to_string(impl_->frameDumps);
        json += ",\n  \"protected_errors\": " + std::to_string(impl_->errorCount);
        json += ",\n  \"protected_error_sites\": " + std::to_string(impl_->errorSites.size());
        json += ",\n  \"stack_samples\": " + std::to_string(impl_->stackSampleCount);
        json += ",\n  \"diagnostics\": [";
        for (std::size_t i = 0; i < diagnostics_.size(); ++i)
        {
            if (i)
                json += ", ";
            appendJsonString(json, diagnostics_[i]);
        }
        json += "]\n}\n";
        std::ofstream status(config_.statusPath, std::ios::binary | std::ios::trunc);
        if (status)
            status << json;
    }
}
