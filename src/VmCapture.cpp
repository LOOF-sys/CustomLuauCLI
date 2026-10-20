#if defined(_MSC_VER)
#include <excpt.h>   // EXCEPTION_EXECUTE_HANDLER, for the heap-walk guard
#endif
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
    std::uint64_t dumpSequence = 0;

    // Run guards -----------------------------------------------------------
    std::chrono::steady_clock::time_point started{};
    std::chrono::steady_clock::time_point deadline{};
    std::uint64_t interrupts = 0;
    std::uint64_t nextStringSweep = 0;
    std::uint64_t nextBufferSweep = 0;
    std::ofstream buffersOut;
    std::uint64_t bufferSweeps = 0;
    std::uint64_t bufferSweepRecords = 0;
    // content digests already written, so a long-lived buffer is not re-emitted
    // every sweep while a buffer whose CONTENTS change still is
    std::unordered_set<std::uint64_t> bufferSeen;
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
    std::ofstream envOut;
    std::uint64_t envEntries = 0;
    std::uint64_t envErrors = 0;
    std::uint64_t envGlobalMisses = 0;
    std::uint64_t envGlobalReads = 0;
    std::uint64_t envTableAccesses = 0;
    bool envLogBreak[4] = {false, false, false, false};
    // Off keeps the channel active --
    // counters advance and break still fires -- without writing to log.txt.
    bool envLogToFile = true;
    // The two environment hooks are metatable surgery; installing either
    // twice would wrap it twice.
    bool globalHookInstalled = false;
    // Environment tables by identity, with the name they are reached under.
    // Populated by reading the chain, never by writing to it.
    std::unordered_map<void*, std::string> envTables;
    bool envTablesCollected = false;
    bool tableHookInstalled = false;
    std::string lastEnvError;
    // Which C functions the environment exported, captured before the script
    // runs. Keyed on the lua_CFunction rather than the closure, because the
    // Roblox environment builds a fresh closure per method access -- game and
    // every Instance hand out a new one each time -- so closure identity would
    // miss exactly the calls this is for.
    std::unordered_map<const void*, std::string> envFunctions;
    // The same surface keyed on closure identity, which distinguishes closures
    // that share a lua_CFunction. Consulted first; envFunctions is the fallback
    // for the fresh-closure-per-access case above.
    std::unordered_map<const void*, std::string> envClosures;
    std::unordered_map<std::string, std::uint64_t> envCounts;
    // The C call whose results have not been read yet. Only one is ever
    // outstanding: no step fires while a C function runs, so the next step in
    // the calling frame is where its results appear.
    struct EnvPending
    {
        CallInfo* ci = nullptr;
        int resultRegister = 0;
        int wanted = 0;
        // Both captured when the call is logged, not when the line is finally
        // written. A call that never returns is flushed when some outer frame
        // completes, which can be thousands of calls later -- reading either of
        // these at that point describes the flush, not the call.
        std::uint64_t total = 0;
        std::uint64_t entryNumber = 0;
        std::string name;
        std::string text;
    };
    std::vector<EnvPending> envPending;
    std::string envLineBuffer;

    // Every log line is buffered and released in call order.
    //
    // Lines are PRODUCED out of order by construction: a call's line is not
    // finished until its result arrives, and a call abandoned by an error is
    // not known to be abandoned until some outer frame completes -- thousands
    // of calls later in a stack overflow. Writing as-you-go therefore scattered
    // those entries far from their own position.
    //
    // `position` is the entry number a line belongs after; `sequence` keeps
    // lines emitted at the same position in the order they were produced. A
    // line can be released once no still-outstanding call could produce a lower
    // position -- that is the front of envPending, which is ordered by
    // construction.
    struct EnvOutLine
    {
        std::uint64_t position = 0;
        std::uint64_t sequence = 0;
        std::string text;
    };
    std::vector<EnvOutLine> envOutBuffer;
    std::uint64_t envOutSequence = 0;

    // The path an object was handed out under, learned as the program fetches
    // it. The census can name every TABLE it walked, but userdata cannot be
    // enumerated -- Enum and Enum.KeyCode are both userdata here -- so the only
    // way to know that a particular object is Enum.KeyCode is to watch the
    // fetch that produced it. Without this a hoisted `local e = Enum.KeyCode`
    // could only be named by its type, and `e.A` read as `Enum.A`: a member
    // that does not exist on Enum, naming the wrong table.
    //
    // The value is taken from the destination register on the NEXT instruction,
    // raw, so no metamethod runs and the program cannot see it happen.
    std::unordered_map<const void*, std::string> objectPaths;
    int pathFetchRegister = -1;
    CallInfo* pathFetchCi = nullptr;
    std::string pathFetchPath;

    // Closures the environment minted, learned by watching what a member read
    // on an environment object produced.
    //
    // This closes a bypass. Types like CFrame, Random and RBXScriptSignal build
    // a FRESH closure on every __index instead of caching one per name the way
    // Instances do, so such a closure is in no export map and the call guard --
    // which exists to reject closures the script built with newcclosure --
    // rejected it too. A script could therefore hoist any environment method
    //     local f = cf.ToEulerAnglesXYZ
    //     f(cf)
    // and every call through `f` was invisible, while the colon form was logged.
    //
    // The value is read from the destination register on the NEXT instruction:
    // the fetch has happened by then and the register is read raw, so nothing
    // here runs a metamethod the script could observe.
    std::unordered_set<const void*> envMintedClosures;
    int memberFetchRegister = -1;
    CallInfo* memberFetchCi = nullptr;

    // A FASTCALL is provisional. Luau runs a supported builtin inline and jumps
    // over the GETIMPORT+CALL that follows; when the builtin table does not
    // support the call it FALLS THROUGH to that ordinary path instead. Logging
    // the FASTCALL immediately counted both, inflating every running total by a
    // factor that varies per function. The record is held until the next
    // instruction says which way it went.
    bool fastcallPending = false;
    CallInfo* fastcallCi = nullptr;
    const Instruction* fastcallResume = nullptr;
    Proto* fastcallProto = nullptr;
    int fastcallPcOffset = 0;
    std::string fastcallName;
    // Rendered at the FASTCALL, before the builtin runs: the arguments are
    // already in place -- that is how the builtin receives them -- and by the
    // time the call is committed they have been overwritten by the result.
    std::string fastcallArgs;
    int fastcallResultRegister = -1;
    int fastcallResults = 0;

    std::ofstream samplesOut;
    std::uint64_t samplesWritten = 0;
    std::string sampleLine;

    // Protected errors -----------------------------------------------------
    std::unordered_map<std::string, std::uint64_t> errorSites;
    std::uint64_t errorCount = 0;

    // Heap -----------------------------------------------------------------
    std::uint64_t heapTables = 0;
    std::uint64_t heapBuffers = 0;
    std::uint64_t heapBufferBytes = 0;
};

namespace
{

// *** NOT IN THE REGISTRY. *** The capture used to park a pointer to itself at
// registry["__customluau_vm_capture"], and --debugger turns the capture on, so
// an executor script's debug.getregistry() grew an entry by that name exactly
// when it was being debugged. Keyed by the VM's global state instead.
std::unordered_map<const void*, VmCapture*>& installedCaptures()
{
    static std::unordered_map<const void*, VmCapture*> captures;
    return captures;
}

VmCapture* captureFromState(lua_State* state)
{
    if (!state)
        return nullptr;
    const auto found = installedCaptures().find(state->global);
    return found == installedCaptures().end() ? nullptr : found->second;
}

} // namespace

namespace
{
// *** CANONICAL ENV LOG: pointers become per-run ordinals. ***
//
// A raw address answers "which object" only within one run. Comparing a program
// against a rewritten version of itself -- the thing an A/B of a devirtualiser
// needs -- every address differs, so a plain diff reports every line as changed
// and the real question is buried. An ordinal allocated in FIRST-SEEN order
// keeps the part that carries meaning (the same table twice is the same ordinal
// twice; two different tables stay different) and drops the part that does not.
//
// Counted per KIND rather than from one shared counter: if one build allocates
// a function where the other allocates a table, per-kind numbering keeps the
// remaining objects aligned instead of shifting everything after it by one.
//
// File-scope because the two renderers below are free functions reached from a
// dozen VmCapture members, and a capture process runs ONE capture. It is reset
// when a capture starts so a second capture in the same process still begins at
// #1 rather than inheriting the first one's numbering.
// *** THE KEY IS (POINTER, KIND), NOT THE POINTER ALONE. ***
//
// Keying on the address by itself is wrong, and it produced a log that
// contradicted itself in the field:
//
//     #146752  coroutine.wrap(function#7824) -> function#7825   a real function
//     #162676  GetService(userdata#35, "HttpService") -> function#7825
//     #162681  type(function#7825) -> "userdata"     <-- the log arguing with itself
//
// The function was collected and a userdata was allocated at the same address,
// so the cached label came back for an object of a different type. Including
// the kind in the key means a recycled address gets a fresh ordinal whenever
// the type changes.
//
// KNOWN LIMITATION, stated because it matters for what this mode is FOR: this
// does not fix reuse by an object of the SAME type. If a table is collected and
// another table lands on its address, both still print `table#N`, so two
// distinct objects can share an ordinal and a real difference can be masked.
// Fixing that properly needs liveness the tracer does not have -- anchoring
// objects to keep addresses unique would change the GC behaviour of the program
// being measured, which is worse than the problem. So: DIFFERENT ordinals prove
// the objects differ; IDENTICAL ordinals are strong evidence, not proof.
struct EnvCanonicaliser
{
    bool enabled = false;
    // --envdump-exact: numbers and vector components in %.17g, which round-trips
    // a double, instead of the readable %.14g that does not. Replaying a logged
    // call bit-exactly against a real client needs the exact inputs.
    bool exactNumbers = false;
    // Keyed by "<kind>@<address>" so the kind is part of the identity without
    // needing an ordered map or a hash for std::pair.
    std::unordered_map<std::string, std::string> labels;
    std::unordered_map<std::string, std::size_t> counters;

    void reset()
    {
        labels.clear();
        counters.clear();
    }

    const std::string& label(const char* kind, const void* pointer)
    {
        char address[32];
        std::snprintf(address, sizeof(address), "@%p", pointer);
        std::string key = std::string(kind) + address;
        const auto found = labels.find(key);
        if (found != labels.end())
            return found->second;
        const std::size_t ordinal = ++counters[kind];
        return labels.emplace(std::move(key),
                              std::string(kind) + "#" + std::to_string(ordinal))
            .first->second;
    }
};

EnvCanonicaliser& envCanonicaliser()
{
    static EnvCanonicaliser instance;
    return instance;
}
} // namespace

VmCapture::VmCapture(CaptureConfig config)
    : config_(std::move(config))
    , impl_(std::make_unique<Impl>())
{
    std::error_code ec;
    std::filesystem::create_directories(config_.directory, ec);

    // Canonical rendering is read by two free functions that no member can
    // reach a config through, so the choice is published here and the ordinal
    // table cleared -- a second capture in one process starts again at #1
    // rather than continuing the first one's numbering.
    envCanonicaliser().enabled = config_.envLogCanonical;
    envCanonicaliser().exactNumbers = config_.envLogExact;
    envCanonicaliser().reset();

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
}

// Reports which substitutions were used. The destructor brackets the run, and
// the flag forces the module on, so this always runs when the flag is given.
VmCapture::~VmCapture()
{
    vmCaptureReportPath2DSubstitutions();
    if (installedState_)
    {
        const auto found = installedCaptures().find(installedState_);
        if (found != installedCaptures().end() && found->second == this)
            installedCaptures().erase(found);
    }
}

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

    // *** RESERVE BEFORE PUSHING, OR A NESTED TABLE KILLS THE PROCESS. ***
    // lua_next leaves a key AND a value on the stack, and the two recursive
    // calls below run with both still there -- so a table nested N deep holds
    // 2N slots at once. Nothing reserved them: the pushes ran past the
    // allocated stack and the process SEGFAULTED at roughly 50 levels of
    // nesting, comfortably before kMaxDumpDepth (96) could stop it, so the
    // depth guard never got the chance to do its job.
    //
    // A guest reaches this through __cap_dump under --capture-values, which is
    // exactly what a capture run of an unpacked payload does, and nested tables
    // are the normal shape of unpacked data.
    if (!lua_checkstack(state, 4))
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

    // Guarded, because --spoof-source alone must flatten the SOURCE and leave
    // the lines alone. Unguarded, reaching here with line == 0 (which is what
    // --spoof-source on its own now does) would silently report every function
    // as defined on line 0 -- a far louder tell than the newlines being hidden.
    if (line > 0)
    {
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
    // EITHER spoof brings us in here. This used to test spoofLine alone, so
    // --spoof-source ON ITS OWN did nothing at all: the flag parsed, appeared in
    // --help, was listed in enabled() so a capture object existed, and then this
    // returned before ever reaching the flattening. It only ever worked as a
    // side effect of --spoof-lines, which sets both.
    if (config_.spoofLine <= 0 && !config_.spoofSource)
        return;
    if (!lua_isfunction(state, index) || lua_iscfunction(state, index))
        return;
    const Closure* cl = static_cast<const Closure*>(lua_topointer(state, index));
    if (!cl || cl->isC || !cl->l.p)
        return;
    std::unordered_set<Proto*> seen;
    spoofProtoLines(state, cl->l.p, config_.spoofLine, config_.spoofSource, seen);
}


bool VmCapture::wantsEnvGlobalLog() const noexcept
{
    // Independent of the call channel: a run may ask for global reads without
    // asking for call tracing.
    return config_.envLogGlobals || config_.envLogAllGlobals;
}





// Set while a capture with --envdump exists. A global rather than a registry
// lookup because the raise path is on the error path of every environment
// call and must cost nothing when the option is off.
bool gEnvErrorsWanted = false;
std::unordered_map<std::string, std::vector<double>> gPath2DSubstitutions;
// Keys the guest ASKED for and we did not have. An unused map entry is almost
// always a near-miss on the argument -- the guest passes float32(0.2) as the
// double 0.20000000298023224 and a hand-written 0.20000000298023 matches nothing
// -- so pairing the two turns a silent no-op into a self-fixing diagnostic.
// *** WHICH ENTRIES WERE ACTUALLY USED. *** A map can load cleanly and answer
// questions the guest never asks -- wrong argument, wrong curve -- and the
// loading message cannot see that, because it counts what was READ from the
// file rather than what was HIT. That failure cost a real experiment: a map
// built for an older build's arguments reported "5 queries loaded" and
// substituted nothing.
std::unordered_map<std::string, std::size_t> gPath2DHits;
std::unordered_set<std::string> gPath2DMisses;
std::unordered_map<std::string, std::string> gPath2DLabels;

// One "Method [arg] = v [v ...]" per line; # and blank lines ignored.
//
// *** The argument is keyed on its BIT PATTERN, not its text. *** Writing the
// decimal the probe used is enough -- 0.77777779102325 in the file matches the
// double the guest passes. Keying on text looked simpler and silently missed 4
// of 5 real keys, because "%.17g" renders that value as 0.77777779102324995.
// A miss is invisible (the query just computes), so the fragile form was worse
// than useless.
std::string vmCapturePath2DKey(std::string_view method, const double* argument)
{
    std::string key(method);
    if (argument)
    {
        std::uint64_t bits = 0;
        std::memcpy(&bits, argument, sizeof(bits));
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), " %016llx",
            static_cast<unsigned long long>(bits));
        key += buffer;
    }
    return key;
}

void vmCaptureLoadPath2DSubstitutions(const std::filesystem::path& path,
    std::vector<std::string>& diagnostics)
{
    gPath2DSubstitutions.clear();
    gPath2DHits.clear();
    gPath2DLabels.clear();
    if (path.empty())
        return;
    std::ifstream input(path);
    if (!input)
    {
        // *** LOUD, not a diagnostic. *** This flag exists to run a controlled
        // experiment; silently computing as usual on a mistyped path would read as
        // "substitution made no difference", which is the wrong answer to the only
        // question the flag is for. Capture diagnostics are not printed on every
        // run, so this goes straight to stderr.
        std::fprintf(stderr, "[path2d-substitute] CANNOT READ '%s' -- no queries\n"
            "                    will be substituted\n", path.string().c_str());
        diagnostics.push_back("cannot read path2d substitution map");
        return;
    }
    std::string line;
    while (std::getline(input, line))
    {
        const std::size_t comment = line.find('#');
        if (comment != std::string::npos)
            line.erase(comment);
        const std::size_t split = line.find('=');
        if (split == std::string::npos)
            continue;
        std::istringstream head(line.substr(0, split));
        std::string name;
        if (!(head >> name))
            continue;
        double argument = 0.0;
        const bool hasArgument = static_cast<bool>(head >> argument);
        std::vector<double> values;
        std::istringstream rest(line.substr(split + 1));
        double value = 0.0;
        while (rest >> value)
            values.push_back(value);
        if (values.empty())
            continue;
        const std::string key = vmCapturePath2DKey(name, hasArgument ? &argument : nullptr);
        // the decimal as written, so the report names the row the reader wrote
        std::ostringstream label;
        label << name;
        if (hasArgument)
            label << ' ' << std::setprecision(17) << argument;
        gPath2DLabels[key] = label.str();
        gPath2DSubstitutions[key] = std::move(values);
    }
    std::fprintf(stderr, "[path2d-substitute] %zu queries loaded from '%s'\n",
        gPath2DSubstitutions.size(), path.string().c_str());
    if (gPath2DSubstitutions.empty())
        std::fprintf(stderr, "[path2d-substitute] WARNING: the file parsed to zero "
            "entries -- check the format is 'Method [arg] = value...'\n");
    diagnostics.push_back("path2d substitutions loaded: "
        + std::to_string(gPath2DSubstitutions.size()));
}

const std::vector<double>* vmCapturePath2DSubstitution(const std::string& key)
{
    const auto found = gPath2DSubstitutions.find(key);
    if (found == gPath2DSubstitutions.end())
    {
        gPath2DMisses.insert(key);
        return nullptr;
    }
    ++gPath2DHits[key];
    return &found->second;
}

void vmCaptureReportPath2DSubstitutions()
{
    if (gPath2DSubstitutions.empty())
        return;
    std::vector<std::string> unused;
    for (const auto& entry : gPath2DSubstitutions)
        if (gPath2DHits.find(entry.first) == gPath2DHits.end())
        {
            const auto label = gPath2DLabels.find(entry.first);
            unused.push_back(label == gPath2DLabels.end() ? entry.first : label->second);
        }
    std::sort(unused.begin(), unused.end());
    std::fprintf(stderr, "[path2d-substitute] %zu of %zu entries were used\n",
        gPath2DSubstitutions.size() - unused.size(), gPath2DSubstitutions.size());
    for (const std::string& name : unused)
    {
        std::fprintf(stderr, "[path2d-substitute]   NEVER ASKED FOR: %s\n", name.c_str());
        // Show what the guest DID ask for on the same method. The usual cause
        // is a hand-written argument that is not the exact double: float32(0.2)
        // is 0.20000000298023224, and 0.20000000298023 matches nothing at all.
        const std::size_t space = name.find(' ');
        const std::string method =
            space == std::string::npos ? name : name.substr(0, space);
        // Sorted, not set order: this is diagnostic output people compare
        // between runs, so it must not depend on hash iteration order.
        std::vector<std::string> misses(gPath2DMisses.begin(), gPath2DMisses.end());
        std::sort(misses.begin(), misses.end());
        for (const std::string& miss : misses)
        {
            if (miss.size() <= method.size() || miss[method.size()] != ' '
                || miss.compare(0, method.size(), method) != 0)
                continue;
            unsigned long long bits = 0;
            if (std::sscanf(miss.c_str() + method.size() + 1, "%llx", &bits) != 1)
                continue;
            double asked = 0.0;
            std::memcpy(&asked, &bits, sizeof(asked));
            std::fprintf(stderr, "[path2d-substitute]     the guest asked for"
                " %.17g -- use that exact value\n", asked);
        }
    }
    if (!unused.empty())
        std::fprintf(stderr, "[path2d-substitute]   an unused entry usually means the "
            "guest asks a different argument or builds a different curve\n");

    // EVERY missed query, once, in the map file's own format.
    //
    // The per-entry detail above only reaches methods that happen to have an
    // UNUSED entry, so a query on a method whose entries all matched is never
    // named -- and that is precisely the query the next iteration needs.
    //
    // This matters more than it looks because the Path2D queries are an
    // ANSWER-DEPENDENT CHAIN: measured on luraph-v15-1, substituting nothing
    // asks three arguments, substituting a single one asks eight. There is no
    // static list to capture; the list only exists relative to a set of answers,
    // so a map has to be built by iterating -- run, read this block, capture
    // those exact arguments, add them, run again.
    //
    // Split by whether a CLIENT is actually needed. Every plain-t query is
    // bit-identical to a client already (measured: repro/_e126_cli.txt against
    // _e126_rbx.txt), so only the arc-length family costs a capture. Sending
    // someone to measure a GetPositionOnCurve wastes their time.
    if (gPath2DMisses.empty())
        return;
    std::vector<std::string> all(gPath2DMisses.begin(), gPath2DMisses.end());
    std::sort(all.begin(), all.end());

    bool wroteExact = false;
    bool wroteClient = false;
    for (int pass = 0; pass < 2; ++pass)
    {
        for (const std::string& miss : all)
        {
            const std::size_t space = miss.find(' ');
            if (space == std::string::npos)
                continue;
            const std::string method = miss.substr(0, space);
            const bool needsClient = method.size() > 9
                && method.compare(method.size() - 9, 9, "ArcLength") == 0;
            if (needsClient != (pass == 1))
                continue;

            unsigned long long bits = 0;
            if (std::sscanf(miss.c_str() + space + 1, "%llx", &bits) != 1)
                continue;
            double asked = 0.0;
            std::memcpy(&asked, &bits, sizeof(asked));

            if (pass == 0 && !wroteExact)
            {
                // NO ACTION for these, and saying so matters. An unlisted query
                // computes natively, and for the plain-t family that answer is
                // already bit-identical to a client -- so adding them to the map
                // would achieve nothing. They are listed only so the chain can be
                // read. Printing them in "= ? ?" form invited exactly the wasted
                // capture this block exists to prevent.
                std::fprintf(stderr, "[path2d-substitute] asked and not in the map,"
                    " but NO ACTION NEEDED -- this host answers the plain-t family"
                    " bit-exactly, and an unlisted query already computes natively:\n");
                wroteExact = true;
            }
            if (pass == 1 && !wroteClient)
            {
                std::fprintf(stderr, "[path2d-substitute] ASKED BUT NOT IN THE MAP --"
                    " these NEED A CLIENT. Capture each and paste the lines below in,"
                    " replacing the question marks:\n");
                wroteClient = true;
            }
            if (pass == 0)
                std::fprintf(stderr, "[path2d-substitute]   (%s %.17g)\n",
                    method.c_str(), asked);
            else
                std::fprintf(stderr, "[path2d-substitute]   %s %.17g = ? ?\n",
                    method.c_str(), asked);
        }
    }
    std::fprintf(stderr, "[path2d-substitute] the queries are an answer-dependent"
        " chain, so expect this list to CHANGE once these are answered -- build the"
        " map by iterating, not in one pass\n");
}

bool vmCaptureHasPath2DSubstitutions()
{
    return !gPath2DSubstitutions.empty();
}

bool vmCaptureWantsEnvironmentErrors()
{
    return gEnvErrorsWanted;
}

void vmCaptureNoteEnvironmentError(lua_State* state, const char* message)
{
    if (VmCapture* capture = captureFromState(state))
        capture->noteEnvironmentError(state, message);
}

// Tables the environment exported at T0. A file-scope set rather than per
// VmCapture: the call log is consulted from a hot path and this is read once
// per NAMECALL.
std::unordered_set<const void*> gIntegratedTables;
// The names too, for the write side: overwriting a name the environment
// exported is tampering, while the program assigning its own global is not.
std::unordered_set<std::string> gIntegratedNames;
// Every object the environment exported, by address: tables, functions and
// userdata alike. Membership is identity, so an alias gives the same answer.
std::unordered_set<const void*> gIntegratedObjects;
// ...and the name each table was exported under, so a write into one can say
// `string.rep` rather than `?.rep`. The pair is known during the same walk;
// environmentTableName only knows tables it has been asked about elsewhere.
std::unordered_map<const void*, std::string> gIntegratedTableNames;
bool gIntegratedTablesCaptured = false;

void vmCaptureIntegratedTables(lua_State* thread)
{
    if (!thread || gIntegratedTablesCaptured)
        return;
    gIntegratedTablesCaptured = true;

    // A census of the environment BY POINTER, not by name.
    //
    // A pointer is the object's identity; a name is one of many ways to reach
    // it. Keying on names meant every alias had to be anticipated -- `local d =
    // debug; d.info(...)` reaches the same table through a name the census
    // never saw -- and every missed alias was silent. Every Lua object has an
    // address and the environment is fully formed at this instant, so recording
    // the address of everything reachable makes a miss impossible instead of
    // merely unlikely.
    //
    // The walk is exhaustive rather than depth-limited. The previous version
    // stopped one level below the environment chain, which left Enum.KeyCode
    // and every other nested table untracked. A visited set makes exhaustive
    // terminate despite _G._G == _G and the cycles between library tables.
    //
    // A table the program CLONES -- table.clone(debug) -- is deliberately out
    // of scope: the clone is a new object at a new address and is the program's
    // own data. Its contents are still the environment's functions, and calls
    // to those are caught by the call path, which admits every C closure that
    // is not a newcclosure fake. Nothing is lost by not chasing copies.
    //
    // Every read is raw: lua_next ignores __pairs, lua_getmetatable is not
    // stopped by __metatable, and __index is fetched with lua_rawget rather
    // than lua_getfield. No metamethod runs, so the program cannot observe the
    // census happening.
    const int base = lua_gettop(thread);

    // Scratch list of tables still to expand. Holding them in a Lua table keeps
    // them anchored against collection for the length of the walk.
    lua_newtable(thread);
    const int scratch = lua_gettop(thread);

    if (lua_isfunction(thread, 1))
        lua_getfenv(thread, 1); // the chunk's own environment; nothing runs yet
    else
        lua_pushvalue(thread, LUA_GLOBALSINDEX);
    const int chain = lua_gettop(thread);

    std::unordered_set<const void*> seen;
    std::vector<std::string> pendingPaths;
    int pending = 0;

    // `parentPath` is how the table being expanded is reached, so a nested
    // table is named by its whole path -- Enum.KeyCode, not KeyCode, and not
    // the parent's name. Breadth-first plus first-write-wins means each object
    // keeps the SHORTEST path to it, so `table` does not become `_G.table`.
    const auto expand = [&](int slot, bool topLevel, const std::string& parentPath) {
        lua_pushnil(thread);
        while (lua_next(thread, slot) != 0)
        {
            const char* keyName =
                lua_type(thread, -2) == LUA_TSTRING ? lua_tostring(thread, -2) : nullptr;
            if (topLevel && keyName)
                gIntegratedNames.insert(keyName);
            const std::string path = keyName
                ? (parentPath.empty() ? std::string(keyName) : parentPath + "." + keyName)
                : parentPath;

            const int valueType = lua_type(thread, -1);
            if (valueType == LUA_TTABLE || valueType == LUA_TFUNCTION
                || valueType == LUA_TUSERDATA)
            {
                if (const void* address = lua_topointer(thread, -1))
                {
                    gIntegratedObjects.insert(address);
                    if (valueType == LUA_TTABLE)
                    {
                        gIntegratedTables.insert(address);
                        if (keyName)
                            gIntegratedTableNames.emplace(address, path);
                        if (seen.insert(address).second)
                        {
                            lua_pushvalue(thread, -1); // a copy for the scratch list
                            lua_rawseti(thread, scratch, ++pending);
                            pendingPaths.push_back(path);
                        }
                    }
                }
            }
            lua_pop(thread, 1);
        }
    };

    // The environment itself, then whatever its metatable chain resolves to.
    for (int depth = 0; depth < 8 && lua_istable(thread, chain); ++depth)
    {
        if (const void* address = lua_topointer(thread, chain))
        {
            gIntegratedObjects.insert(address);
            gIntegratedTables.insert(address);
            seen.insert(address);
        }
        expand(chain, true, std::string());
        if (!lua_getmetatable(thread, chain))
            break;
        lua_pushliteral(thread, "__index");
        lua_rawget(thread, -2);
        lua_remove(thread, -2);
        lua_replace(thread, chain);
    }

    // Then everything those tables referenced, to exhaustion. `pending` grows
    // as the walk discovers more, which is why the bound is re-read each pass.
    for (int index = 1; index <= pending; ++index)
    {
        lua_rawgeti(thread, scratch, index);
        if (lua_istable(thread, -1))
            expand(lua_gettop(thread), false, pendingPaths[static_cast<std::size_t>(index) - 1]);
        lua_pop(thread, 1);
    }

    lua_settop(thread, base);
}

void vmCaptureSpoofLines(lua_State* state, int index)
{
    if (VmCapture* capture = captureFromState(state))
        capture->applyLineSpoof(state, index);
}

void VmCapture::install(lua_State* state)
{
    installedCaptures()[state->global] = this;
    installedState_ = state->global;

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

namespace
{
// Collect every lua_CFunction reachable from the environment. Tables are walked
// through their values and their metatables, which is how the Instance and
// service metatables -- where game:GetService and every method dispatcher live
// -- get included.
void collectEnvFunctions(lua_State* state, int index,
                         std::unordered_map<const void*, std::string>& out,
                         std::unordered_map<const void*, std::string>& exact,
                         std::unordered_set<const void*>& seen, int depth,
                         const std::string& path)
{
    // The executor splits the environment into getgenv()/getrenv() halves, so
    // reaching a Roblox library member costs three metatable hops before the
    // table it lives in: thread env -> globals -> genv -> renv -> string ->
    // member. Six was enough before that split and silently clipped the
    // Roblox half afterwards.
    if (depth > 12)
        return;
    const void* identity = lua_topointer(state, index);
    if (identity && !seen.insert(identity).second)
        return;

    if (lua_isfunction(state, index) && lua_iscfunction(state, index))
    {
        const Closure* cl = static_cast<const Closure*>(lua_topointer(state, index));
        if (cl && cl->isC)
        {
            // The path it was found at beats the closure's own debugname: the
            // executor registers most of its surface under one generic name, and
            // the standard libraries record only the leaf.
            const std::string named = path.empty() ? std::string("?") : path;

            // Exact identity first. Several distinct closures can share one
            // lua_CFunction -- the executor wraps all 22 buffer readers and
            // writers in one watcher, so keying only on c.f collapses them into
            // whichever name the table walk reached first and reports every
            // buffer call under that one name.
            const auto sameClosure = exact.find(identity);
            if (sameClosure == exact.end() || sameClosure->second.size() > named.size())
                exact[identity] = named;

            const void* key = reinterpret_cast<const void*>(cl->c.f);
            const auto existing = out.find(key);
            if (existing == out.end() || existing->second.size() > named.size())
                out[key] = named;
        }
        return;
    }
    if (!lua_istable(state, index))
        return;

    const int table = lua_absindex(state, index);
    lua_pushnil(state);
    while (lua_next(state, table) != 0)
    {
        std::string childPath = path;
        if (lua_type(state, -2) == LUA_TSTRING)
        {
            const char* key = lua_tostring(state, -2);
            // Metamethod keys are plumbing, not names. luaL_sandbox puts the
            // real globals behind __index, and folding that in would prefix
            // every single function with it.
            const bool plumbing = key[0] == '_' && key[1] == '_';
            if (!plumbing)
            {
                if (!childPath.empty())
                    childPath += '.';
                childPath += key;
            }
        }
        collectEnvFunctions(state, lua_gettop(state), out, exact, seen, depth + 1, childPath);
        lua_pop(state, 1);
    }

    if (lua_getmetatable(state, table))
    {
        collectEnvFunctions(state, lua_gettop(state), out, exact, seen, depth + 1, path);
        lua_pop(state, 1);
    }
}
} // namespace

// Defined in RobloxEnvironment.cpp. Fills name/class/path for an Instance,
// class alone for a datatype, and answers false for anything else -- which is
// what lets an unrecognised userdata keep its plain rendering.
//
// At global scope on purpose: declaring `namespace roblox` INSIDE the anonymous
// namespace below creates a second, distinct roblox and every existing
// roblox:: use in this file becomes ambiguous.
namespace roblox
{
bool describeRobloxUserdata(lua_State* state, int index, std::string& name,
                            std::string& className, std::string& path) noexcept;
} // namespace roblox

namespace
{
// One argument or result, rendered for a human reading log.txt rather than for
// a parser. Deep contents are not the point here: what called what, with what,
// and what came back is.
// Defined further down; canonical mode needs them up here. A STRING VALUE can
// carry a script path and a line number too -- an error object returned by
// pcall is the everyday case -- and those are exactly the parts that move
// between builds. Suppressing the call SITE while leaving the same information
// inside a rendered string is the identical leak this mode exists to close.
std::string shortenPaths(std::string_view text);
std::string canonicaliseLineNumbers(std::string text);

void appendEnvValue(std::string& out, lua_State* state, const TValue* v)
{
    switch (ttype(v))
    {
    case LUA_TNIL: out += "nil"; return;
    case LUA_TBOOLEAN: out += bvalue(v) ? "true" : "false"; return;
    case LUA_TNUMBER:
    {
        char text[40];
        const double n = nvalue(v);
        if (n == static_cast<double>(static_cast<long long>(n)))
            std::snprintf(text, sizeof(text), "%lld", static_cast<long long>(n));
        else
            std::snprintf(text, sizeof(text),
                          envCanonicaliser().exactNumbers ? "%.17g" : "%.14g", n);
        out += text;
        return;
    }
    case LUA_TVECTOR:
    {
        // *** A Vector3 IS NOT USERDATA HERE. *** Luau has a native vector type
        // and this environment uses it, so a Vector3 fell through to the address
        // path and rendered as "vector: 0000000000000000" -- a vector is not
        // collectable, so there was no pointer to print and the zero was noise.
        //
        // It gets its class and its COMPONENTS rather than the
        // (userdata: addr, class: X) shape the real userdata take: there is no
        // address to give, and for a value type the components ARE the identity.
        // Printing a fake address would be worse than printing none.
        const float* components = vvalue(v);
        char vectorText[96];
        std::snprintf(vectorText, sizeof(vectorText),
                      envCanonicaliser().exactNumbers ? "(Vector3: %.9g, %.9g, %.9g)"
                                                      : "(Vector3: %.14g, %.14g, %.14g)",
                      static_cast<double>(components[0]),
                      static_cast<double>(components[1]),
                      static_cast<double>(components[2]));
        out += vectorText;
        return;
    }
    case LUA_TSTRING:
    {
        const TString* text = tsvalue(v);
        // Canonical mode normalises FIRST and truncates SECOND. Doing it the
        // other way lets a long prefix push the differing part past the 120-char
        // limit, which is precisely how this leak survived a hand check: the
        // paths happened to be long, the tail was cut off, and two logs that
        // really did differ compared equal.
        std::string canonical;
        const char* data = text->data;
        std::size_t length = text->len;
        if (envCanonicaliser().enabled)
        {
            canonical = canonicaliseLineNumbers(
                shortenPaths(std::string_view(text->data, text->len)));
            data = canonical.data();
            length = canonical.size();
        }
        const std::size_t limit = length > 120 ? 120 : length;
        out.push_back('"');
        for (std::size_t i = 0; i < limit; ++i)
        {
            const char c = data[i];
            if (c == '"' || c == '\\')
            {
                out.push_back('\\');
                out.push_back(c);
            }
            else if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else if (c == '\t') out += "\\t";
            else if (static_cast<unsigned char>(c) < 0x20) out.push_back('?');
            else out.push_back(c);
        }
        out.push_back('"');
        if (length > limit)
            out += "...";
        return;
    }
    case LUA_TTABLE:
    {
        if (envCanonicaliser().enabled)
        {
            out += envCanonicaliser().label("table", hvalue(v));
            return;
        }
        char address[32];
        std::snprintf(address, sizeof(address), "table: %p", static_cast<const void*>(hvalue(v)));
        out += address;
        return;
    }
    default:
    {
        // *** A C CLOSURE AND A LUA CLOSURE USED TO RENDER IDENTICALLY. ***
        // Both came out as "function: 0x...", which cost a real investigation:
        // reading xpcall(function: 0x..., function: 0x...) off this log, it is
        // impossible to tell whether the callee was the guest's own Lua closure
        // or an environment C function -- and that distinction is exactly what
        // decides whether the call is visible to a LOP_CALL-derived tracer. It
        // was read as "a Lua function, so nothing is hidden", when 55 of the
        // sample's 59 protected calls were passing C functions.
        //
        // A C closure now carries its name, so the two are distinguishable at a
        // glance and the name is greppable.
        if (ttisfunction(v))
        {
            const Closure* fn = clvalue(v);
            // The C/Lua distinction and the C debugname are kept in canonical
            // mode: both are stable across builds, and the comment above records
            // what it cost to learn that telling them apart matters.
            const char* debugname = (fn && fn->isC) ? fn->c.debugname : nullptr;
            if (envCanonicaliser().enabled)
            {
                out += envCanonicaliser().label("function", fn);
                if (fn && fn->isC)
                {
                    out += " [C:";
                    out += (debugname && *debugname) ? debugname : "?";
                    out += "]";
                }
                return;
            }
            char address[96];
            if (fn && fn->isC)
            {
                std::snprintf(address, sizeof(address), "function: %p [C:%s]",
                              static_cast<const void*>(fn),
                              debugname && *debugname ? debugname : "?");
            }
            else
            {
                std::snprintf(address, sizeof(address), "function: %p",
                              static_cast<const void*>(fn));
            }
            out += address;
            return;
        }
        // *** A USERDATA SAYS WHAT IT IS. ***
        //
        // "userdata: 0x1234" is true and useless -- an Instance, a Vector3 and a
        // RaycastParams all render identically, so the log says only that
        // something opaque went past. An Instance additionally has a place in
        // the tree, which is the thing a reader actually wants:
        //
        //   (userdata: 0x1234, name: Part123, class: Part, path: Workspace.Part)
        //   (userdata: 0x1234, name: game, class: DataModel, path: game)
        //   (userdata: 0x1234, class: Vector3)
        //
        // Only what applies is emitted: a datatype has no name and no path, so
        // it gets the class alone. An unrecognised userdata keeps the plain
        // form rather than growing empty fields.
        if (ttisuserdata(v) && state)
        {
            std::string name, className, path;
            bool described = false;
            // describeRobloxUserdata reads through the stack, so the value is
            // pushed for the length of the call and popped straight after. The
            // guest's stack is left exactly as it was found.
            if (lua_checkstack(state, 2))
            {
                setobj2s(state, state->top, const_cast<TValue*>(v));
                state->top++;
                described = roblox::describeRobloxUserdata(state, -1, name, className, path);
                state->top--;
            }
            if (described)
            {
                out += "(";
                if (envCanonicaliser().enabled)
                    out += envCanonicaliser().label("userdata", gcvalue(v));
                else
                {
                    char address[40];
                    std::snprintf(address, sizeof(address), "userdata: %p",
                                  static_cast<const void*>(gcvalue(v)));
                    out += address;
                }
                if (!name.empty())
                    out += ", name: " + name;
                if (!className.empty())
                    out += ", class: " + className;
                if (!path.empty())
                    out += ", path: " + path;
                out += ")";
                return;
            }
        }
        if (envCanonicaliser().enabled && iscollectable(v))
        {
            // Threads, userdata and buffers reach here. They carry addresses for
            // the same reason tables do, and are canonicalised the same way.
            out += envCanonicaliser().label(lua_typename(nullptr, ttype(v)), gcvalue(v));
            return;
        }
        char address[40];
        std::snprintf(address, sizeof(address), "%s: %p", lua_typename(nullptr, ttype(v)),
                      iscollectable(v) ? static_cast<const void*>(gcvalue(v)) : nullptr);
        out += address;
        return;
    }
    }
}

// Defined further down; declared here so the error path can format values.
void appendTValue(std::string& out, const TValue* v);

// What the failing operation was actually working on.
//
// raiseLuaError reports before it unwinds, so the C function that is about to
// throw still has its own arguments on the stack: for a method call slot 1 is
// the receiver and the rest are what the caller passed. Without them the log
// says an error happened and where, but not what was checked -- which is the
// question the reader has.
//
// Values are read as raw TValues. lua_tolstring would coerce the slot in place
// and those slots belong to the guest.
// argumentsLive says whether the raiser's own arguments are still on the
// stack. They are at the raise (raiseLuaError reports before it throws) and
// they are NOT once the error is in flight: by then the slot holds the error
// MESSAGE, and printing that as "params: (1)" invents an argument the caller
// never passed. The function's identity survives either way, so that is all
// the protected-call path reports.
void appendEnvErrorOperands(std::string& out, lua_State* state, bool argumentsLive)
{
    if (state->ci == state->base_ci || !ttisfunction(state->ci->func))
        return;
    const Closure* raiser = clvalue(state->ci->func);
    if (!raiser || !raiser->isC)
        return; // only the environment's own C functions raise through here

    // A raiser with nothing on its stack was called with no arguments. Saying
    // so beats printing nothing, which reads the same as "not reported" and
    // leaves the reader unable to tell the two apart.
    if (!argumentsLive)
    {
        if (raiser->c.debugname)
        {
            out += "\n      in      : ";
            out += raiser->c.debugname;
        }
        return;
    }

    const int count = static_cast<int>(state->top - state->base);
    if (count <= 0)
    {
        if (raiser->c.debugname)
        {
            out += "\n      in      : ";
            out += raiser->c.debugname;
        }
        out += "\n      params  : (none)";
        return;
    }
    constexpr int kMaxOperands = 8;
    const int shown = count < kMaxOperands ? count : kMaxOperands;

    if (raiser->c.debugname)
    {
        out += "\n      in      : ";
        out += raiser->c.debugname;
    }

    // Slot 1 is the receiver only for a method call. Instance.new("Bad") is a
    // plain function, so its slot 1 is the first argument and reporting it as
    // the object would name the wrong thing. A table or userdata there is
    // something an operation is performed ON; anything else is an argument.
    const int firstType = ttype(state->base);
    const bool haveReceiver = firstType == LUA_TTABLE || firstType == LUA_TUSERDATA;
    const int firstParam = haveReceiver ? 1 : 0;

    if (haveReceiver)
    {
        out += "\n      object  : ";
        appendEnvValue(out, state, state->base);
        out += "  [";
        out += luaL_typename(state, 1);
        out += "]";
    }

    if (shown <= firstParam)
    {
        // A receiver and nothing else -- e.g. Enum.Material:FromName(). Silence
        // here would read the same as "operands not reported".
        out += "\n      params  : (none)";
    }
    if (shown > firstParam)
    {
        out += "\n      params  : ";
        for (int index = firstParam; index < shown; ++index)
        {
            if (index > firstParam)
                out += " , ";
            out += "(";
            out += std::to_string(index + 1);
            out += ") ";
            appendEnvValue(out, state, state->base + index);
            out += "  [";
            out += luaL_typename(state, index + 1);
            out += "]";
        }
        if (count > shown)
        {
            out += " , ... ";
            out += std::to_string(count - shown);
            out += " more";
        }
    }
}

// Where the call was made from, as chunk:line plus the exact instruction.
// Just the file name. A chunk name is an absolute path, and repeating it on
// every one of hundreds of thousands of lines buries the part that varies.
std::string_view baseName(std::string_view path)
{
    const std::size_t cut = path.find_last_of("/" "\\");
    return cut == std::string_view::npos ? path : path.substr(cut + 1);
}

// Luau puts the chunk name into error text as `<chunk>:<line>: message`, so the
// same path shows up there too. Shorten any whitespace-delimited token that
// looks like a path, leaving the rest of the message alone.
std::string shortenPaths(std::string_view text)
{
    // Newlines separate too: an error carries its traceback, and treating a
    // line break as part of a token merges "backtrace:" into the path that
    // follows and loses the label.
    const auto isSeparator = [](char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    };
    std::string out;
    out.reserve(text.size());
    std::size_t index = 0;
    while (index < text.size())
    {
        const std::size_t start = index;
        while (index < text.size() && !isSeparator(text[index]))
            ++index;
        std::string_view token = text.substr(start, index - start);
        if (token.find('/') != std::string_view::npos ||
            token.find('\\') != std::string_view::npos)
        {
            out += baseName(token);
        }
        else
        {
            out += token;
        }
        while (index < text.size() && isSeparator(text[index]))
            out.push_back(text[index++]);
    }
    return out;
}

// An error MESSAGE carries a position too -- "ServerScriptService.ed_0:9839:
// attempt to ..." -- and it reaches the log through a different path from
// appendEnvSite, so suppressing the site alone leaves it behind. That is the
// exact line a consumer's regex missed, turning a clean A/B into a false
// "DIFFERS", so it is handled here rather than left to each reader.
//
// Only the DIGITS are replaced, not the whole prefix: the chunk name is the
// same in both builds and is worth keeping, while the line number is precisely
// what a rewrite moves. Every occurrence is rewritten, not just the first, so
// an embedded traceback is covered as well.
//
// A guest string that happens to contain ":123:" is rewritten too. That is
// accepted: this mode exists to make two logs comparable, and a false match
// costs a line of noise where a missed one costs a wrong conclusion.
//
// *** TWO SHAPES, NOT ONE. *** The first version handled only `:<digits>:` --
// the position prefix of a message. A STACK BACKTRACE frame is written
// `<chunk>:<line>` with NOTHING after the number:
//
//     stack backtrace:
//     [C] function error
//     build.lua:1                 <- was left alone, and moves with the layout
//
// so a run that ended in an error still diffed on every frame. Reported from a
// real A/B where a 199-line shift turned 14 backtrace frames into 14 spurious
// differences and an IDENTICAL verdict into DIFFERS. A number at the end of a
// token is now rewritten too, which keeps the frame COUNT -- and therefore the
// shape of the stack -- comparable while the numbers stop mattering.
std::string canonicaliseLineNumbers(std::string text)
{
    const auto isSeparator = [](char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    };
    std::string out;
    out.reserve(text.size());
    std::size_t index = 0;
    while (index < text.size())
    {
        if (text[index] == ':' && index + 1 < text.size() &&
            static_cast<unsigned char>(text[index + 1]) >= '0' &&
            static_cast<unsigned char>(text[index + 1]) <= '9')
        {
            std::size_t scan = index + 1;
            while (scan < text.size() && text[scan] >= '0' && text[scan] <= '9')
                ++scan;
            if (scan < text.size() && text[scan] == ':')
            {
                out += ":?:";
                index = scan + 1;
                continue;
            }
            // End of the string, or end of this whitespace-delimited token: a
            // backtrace frame. Anything else -- a digit run followed by more
            // word characters -- is left alone, so "a:1b" is not touched.
            if (scan == text.size() || isSeparator(text[scan]))
            {
                out += ":?";
                index = scan;
                continue;
            }
        }
        out.push_back(text[index++]);
    }
    return out;
}

void appendEnvSite(std::string& out, Proto* proto, int pc)
{
    // Canonical mode drops the site outright. `script:line pc=N` is precisely
    // the field that moves when a rewrite adds or removes lines, so a log meant
    // to be compared across builds cannot carry it. The surrounding separators
    // are left alone: they land identically in both logs, so they cost a little
    // whitespace and no diff noise.
    if (envCanonicaliser().enabled)
        return;
    if (!proto)
    {
        out += "?";
        return;
    }
    // *** USE THE SAME SHORT NAME ERRORS USE. ***
    //
    // proto->source is the RAW chunk name. For a file that is "@path/to/x.lua"
    // and reads fine, but a chunk from `loadstring(src)` with no name given
    // carries THE ENTIRE SOURCE as its name -- newlines included. Every log
    // entry for such a chunk then embedded the whole script and split itself
    // across as many lines as the script has, which for a payload fetched at
    // runtime meant a log where nothing could be found and the file grew by the
    // size of the payload on EVERY line.
    //
    // luaO_chunkid is what Luau already uses for error messages, which is why
    // `[string "local x = 1..."]:3: boom` was correct while the log was not. It
    // truncates and single-lines, so the two now agree.
    // *** USE THE RETURN VALUE. *** luaO_chunkid does NOT always write into the
    // buffer: when the name is already short it returns a pointer INTO the
    // source (past the '@' or '='), leaving buf untouched. Reading buf
    // regardless prints uninitialised stack memory, which is exactly what the
    // first version of this did -- binary garbage in place of the file name for
    // every ordinary file-backed chunk.
    //
    // It also strips the '@'/'=' prefix itself, so nothing further is needed.
    char shortened[LUA_IDSIZE];
    const char* rawSource = proto->source ? getstr(proto->source) : "?";
    const std::size_t rawLength = proto->source ? proto->source->len : 1;
    const char* source =
        luaO_chunkid(shortened, sizeof(shortened), rawSource, rawLength);
    out += baseName(source);
    out += ':';
    out += std::to_string(proto->lineinfo ? luaG_getline(proto, pc) : -1);
    out += " pc=";
    out += std::to_string(pc);
}
} // namespace

namespace roblox
{
// Defined in RobloxDebugger.cpp. The debugger's own activity is excluded
// from the environment log.
bool debuggerInCallback() noexcept;
// Whether the nearest Lua caller is the debugger's environment. This is NOT the
// same question as debuggerInCallback(), and asking only the latter was a bug.
bool debuggerEnvIsCalling(lua_State* state) noexcept;
// Defined in ExecutorEnvironment.cpp; declared here rather than pulling that
// header in, to keep this translation unit's include graph as it was.
bool executorIsForwardedClosure(const void* function) noexcept;
void debuggerBreakNow(lua_State* state, const char* label) noexcept;
}

namespace
{
// newcclosure(f) hands back a C closure holding f as upvalue 1. Excluding that
// wrapper from the call log is right -- the guest manufactured it -- but when f
// is itself an environment C function the exclusion took the REAL call with it:
//     local p = newcclosure(print)
//     p("hi")        -- printed, and logged NOTHING, not even under another name
// An obfuscator that wraps its whole library set this way erases that set from
// the dump, which reads as "the host never saw print" rather than "the log
// dropped it". Unwrap to whatever the trampoline forwards to, so the
// environment function is logged under its own name.
//
// A wrapped LUA function still returns nullptr and stays excluded: its body
// runs bytecode, so the calls it makes are already logged at their own sites,
// and logging the wrapper too would double-count them.
[[nodiscard]] Closure* unwrapForwardedClosure(Closure* closure) noexcept
{
    // Bounded: newcclosure(newcclosure(f)) is legal, and a cycle must not hang.
    for (int depth = 0; depth < 8; ++depth)
    {
        if (!closure || !closure->isC)
            return nullptr;
        if (!roblox::executorIsForwardedClosure(
                reinterpret_cast<const void*>(closure->c.f)))
            return closure;
        if (closure->nupvalues < 1 || !ttisfunction(&closure->c.upvals[0]))
            return nullptr;
        closure = clvalue(&closure->c.upvals[0]);
    }
    return nullptr;
}

// *** "AM I INSIDE A CALLBACK" IS THE WRONG QUESTION. ***
//
// Every exclusion in this file used to ask debuggerInCallback() alone. That
// only covers code running while an xdebug callback is firing -- and the most
// common way the debugger runs code is NOT that. A hook it installs
// (`xdebug.hookfunc(string.rep, ...)`) executes during GUEST execution, so
// debuggerInCallback() is false throughout, and every host call the hook body
// made was logged as if the program under inspection had made it. A one-line
// hook produced seven entries attributed to the guest, and the call totals
// counted them.
//
// The executor's file routines hit this exact bug first and already ask the
// right question -- see useRealFiles() in ExecutorEnvironment.cpp, whose
// comment says "What matters is whose code is calling, not where the
// interpreter happens to be." This file never got the same fix.
//
// So: the debugger is acting if a callback is firing OR the nearest Lua caller
// is the debugger's own environment.
[[nodiscard]] inline bool debuggerIsActing(lua_State* state) noexcept
{
    return roblox::debuggerInCallback() || roblox::debuggerEnvIsCalling(state);
}
} // namespace

void VmCapture::snapshotEnvironment(lua_State* state)
{
    if (!config_.envLog || !state)
        return;
    std::unordered_set<const void*> seen;
    lua_pushvalue(state, LUA_GLOBALSINDEX);
    collectEnvFunctions(state, lua_gettop(state), impl_->envFunctions,
                        impl_->envClosures, seen, 0, std::string());
    lua_pop(state, 1);
    diagnostics_.push_back("env log watching " +
        std::to_string(impl_->envFunctions.size()) + " environment functions");
}

namespace
{
// Constant string at a prototype index, or nullptr when it is not a string.
const TString* constantString(const Proto* proto, int index)
{
    if (!proto || index < 0 || index >= proto->sizek)
        return nullptr;
    const TValue* value = &proto->k[index];
    return ttisstring(value) ? tsvalue(value) : nullptr;
}
} // namespace

void VmCapture::onEnvStep(lua_State* state)
{
    if (!wantsAnyEnvLog() || !state || debuggerIsActing(state))
        return;
    // Note: no early return on the limit here. Results of calls already logged
    // still have to be picked up, or the last entry never gets its return value.
    CallInfo* ci = state->ci;
    if (ci <= state->base_ci || !ttisfunction(ci->func))
        return;
    Closure* frame = clvalue(ci->func);
    if (frame->isC || !frame->l.p)
        return;
    Proto* proto = frame->l.p;

    // luau_callhook advanced savedpc past the executing instruction before
    // handing control here, so the instruction to decode is one word back.
    const Instruction* pc = ci->savedpc;
    if (!pc || pc <= proto->code)
        return;
    --pc;

    // Results of calls logged earlier. No step fires while a C function runs,
    // so reaching a frame again means every call made from it has returned.
    // Anything still pending in a deeper frame belongs to a call that never came
    // back -- it errored -- and is written out saying so rather than dropped.
    // Collected first and written in call order below. envPending is a stack,
    // so popping it yields the deepest call first -- and when a stack overflow
    // unwinds many frames at once, that wrote abandoned entries thousands of
    // lines away from where they belong, out of order among themselves. The
    // entry number is the call order and is restored here.
    std::vector<Impl::EnvPending> ready;
    while (!impl_->envPending.empty())
    {
        Impl::EnvPending& pending = impl_->envPending.back();
        if (pending.ci < ci)
            break; // an outer frame's call is still in progress
        const bool completed = pending.ci == ci;
        if (completed)
        {
            const StkId base = ci->base + pending.resultRegister;
            if (pending.wanted < 0)
            {
                // MULTRET: only the consuming instruction knows how many, and
                // by now the top has moved on.
                pending.text += "  -> (multret)";
            }
            else if (pending.wanted == 0)
            {
                pending.text += "  -> ()";
            }
            else
            {
                pending.text += "  -> ";
                for (int index = 0; index < pending.wanted && base + index < ci->top; ++index)
                {
                    if (index > 0)
                        pending.text += ", ";
                    appendEnvValue(pending.text, state, base + index);
                }
            }
        }
        else
        {
            pending.text += "  -> <did not return>";
        }
        pending.text += "  [total ";
        pending.text += std::to_string(pending.total);
        pending.text += "]\n";
        ready.push_back(std::move(pending));
        impl_->envPending.pop_back();
        if (completed)
            break;
    }
    if (!ready.empty())
    {
        std::sort(ready.begin(), ready.end(),
            [](const Impl::EnvPending& a, const Impl::EnvPending& b) {
                return a.entryNumber < b.entryNumber;
            });
        for (const Impl::EnvPending& entry : ready)
            emitEnvLine(std::move(entry.text), entry.entryNumber);
    }
    if (impl_->envEntries % 128 == 0)
        impl_->envOut.flush();

    const Instruction instruction = *pc;
    const int opcode = LUAU_INSN_OP(instruction);

    // The object fetched on the previous instruction has landed; remember the
    // path it came from so a later read on it can be named exactly.
    if (impl_->pathFetchRegister >= 0)
    {
        const int reg = impl_->pathFetchRegister;
        CallInfo* owner = impl_->pathFetchCi;
        std::string path = std::move(impl_->pathFetchPath);
        impl_->pathFetchRegister = -1;
        impl_->pathFetchCi = nullptr;
        impl_->pathFetchPath.clear();
        if (owner == ci && !path.empty())
        {
            const StkId slot = ci->base + reg;
            if (slot < ci->top && iscollectable(slot)
                && impl_->objectPaths.size() < (1u << 16))
                impl_->objectPaths.emplace(static_cast<const void*>(gcvalue(slot)),
                                           std::move(path));
        }
    }

    // Settle the previous FASTCALL now that the VM has shown which path it took.
    if (impl_->fastcallPending)
    {
        // Only a resolution in the SAME frame can speak for it. A bail that
        // calls out lands in the callee, and an error inside an xpcall handler
        // unwinds past the frame entirely -- either way the next instruction
        // belongs to someone else and saying "consumed" there logged a builtin
        // that the ordinary path was also about to log.
        const bool sameFrame = ci == impl_->fastcallCi;
        const bool consumed = sameFrame && pc != impl_->fastcallResume;
        impl_->fastcallPending = false;
        if (consumed)
        {
            const std::string name = impl_->fastcallName;
            const std::uint64_t total = ++impl_->envCounts[name];
            ++impl_->envEntries;
            if (impl_->envLogBreak[1])
                roblox::debuggerBreakNow(state, name.c_str());

            std::string line = "#";
            line += std::to_string(impl_->envEntries);
            line += "  ";
            appendEnvSite(line, impl_->fastcallProto, impl_->fastcallPcOffset);
            line += "  ";
            line += name;
            line += "(";
            line += impl_->fastcallArgs;
            line += ")";
            // The builtin left its results in the same register window it took
            // its arguments from, and this is the first instruction after it
            // ran, so they are still there.
            if (impl_->fastcallResultRegister >= 0)
            {
                const StkId ra = ci->base + impl_->fastcallResultRegister;
                if (impl_->fastcallResults < 0)
                {
                    line += "  -> (multret)";
                }
                else if (impl_->fastcallResults == 0)
                {
                    line += "  -> ()";
                }
                else
                {
                    line += "  -> ";
                    for (int index = 0; index < impl_->fastcallResults; ++index)
                    {
                        const StkId slot = ra + index;
                        if (slot >= ci->top)
                            break;
                        if (index > 0)
                            line += ", ";
                        appendEnvValue(line, state, slot);
                    }
                }
            }
            line += "  [builtin]  [total ";
            line += std::to_string(total);
            line += "]";
            line.push_back('\n');
            if (impl_->envLogToFile && impl_->envOut.is_open())
            {
                emitEnvLine(std::move(line), impl_->envEntries);
            }
        }
        // Bailed: dropped on purpose. The GETIMPORT+CALL it fell through to is
        // about to be logged by the ordinary path, and counting both is the
        // defect this exists to prevent.
    }

    // --envdump-members: every member read or write on a HOST object --
    // userdata (Instances, datatypes, signals) or a vector. A Luraph VM indexes
    // `inst[k]` with the key in a register, so GETTABLE as well as GETTABLEKS;
    // neither reaches the call log, which made every property read of a
    // fingerprint (Name, Parent, AbsoluteSize, X) invisible. Decoded from the
    // instruction stream like everything else here: nothing is installed.
    if (config_.envLogMembers
        && (opcode == LOP_GETTABLEKS || opcode == LOP_GETTABLE
            || opcode == LOP_SETTABLEKS || opcode == LOP_SETTABLE)
        && !(config_.envLogMax > 0 && impl_->envEntries >= config_.envLogMax))
    {
        const StkId object = ci->base + LUAU_INSN_B(instruction);
        const bool keyed = opcode == LOP_GETTABLEKS || opcode == LOP_SETTABLEKS;
        const TString* key = nullptr;
        if (keyed)
        {
            key = constantString(proto, static_cast<int>(pc[1]));
        }
        else
        {
            const StkId slot = ci->base + LUAU_INSN_C(instruction);
            if (slot < ci->top && ttisstring(slot))
                key = tsvalue(slot);
        }
        if (key && object < ci->top && (ttisuserdata(object) || ttisvector(object)))
        {
            const bool write = opcode == LOP_SETTABLEKS || opcode == LOP_SETTABLE;
            const std::string name = std::string(write ? "[newindex] ." : "[index] .")
                + std::string(getstr(key), key->len);
            const std::uint64_t total = ++impl_->envCounts[name];
            ++impl_->envEntries;
            Impl::EnvPending entry;
            std::string& line = entry.text;
            line += "#";
            line += std::to_string(impl_->envEntries);
            line += "  ";
            appendEnvSite(line, proto, static_cast<int>(pc - proto->code));
            line += write ? "  [newindex] " : "  [index] ";
            appendEnvValue(line, state, object);
            line += " .";
            line.append(getstr(key), key->len);
            if (write)
            {
                const StkId value = ci->base + LUAU_INSN_A(instruction);
                line += " = ";
                if (value < ci->top)
                    appendEnvValue(line, state, value);
                line += "  [total ";
                line += std::to_string(total);
                line += "]\n";
                emitEnvLine(std::move(line), impl_->envEntries);
            }
            else
            {
                // The value lands in A; the next step in this frame reads it,
                // and a read that raised is flushed as <did not return>.
                entry.ci = ci;
                entry.resultRegister = LUAU_INSN_A(instruction);
                entry.wanted = 1;
                entry.name = name;
                entry.total = total;
                entry.entryNumber = impl_->envEntries;
                impl_->envPending.push_back(std::move(entry));
            }
        }
    }

    // Global reads and environment member reads are decoded straight out of the
    // instruction stream. They used to be collected by replacing the guest's
    // library tables with metatable proxies, which changed what the guest could
    // observe -- pairs() saw an empty table, getmetatable() saw a proxy, and the
    // read path gained a Lua-visible __index. Reading the opcode costs the guest
    // nothing and cannot be seen at all.
    if (opcode == LOP_GETGLOBAL)
    {
        if (const TString* name = constantString(proto, static_cast<int>(pc[1])))
        {
            noteEnvironmentGlobalRead(state, getstr(name), name->len);
            // The global itself lands in the destination register, so its name
            // is that object's path. Without this the ROOT of a hoisted chain
            // could only be named by type: `local es = Enum` then `es.KeyCode`
            // read as Enums.KeyCode, and `local w = game` as Instance.Name.
            impl_->pathFetchRegister = LUAU_INSN_A(instruction);
            impl_->pathFetchCi = ci;
            impl_->pathFetchPath.assign(getstr(name), name->len);
        }
        return;
    }
    // The write side. VmCapture decoded only reads -- GETGLOBAL, GETTABLEKS,
    // GETIMPORT, NAMECALL -- so a script REPLACING part of the environment left
    // no trace at all. For a tool whose job is watching hostile code that is the
    // more interesting half: `print = myPrint` or `string.rep = f` is tampering,
    // and it was invisible.
    //
    // Only names and tables the environment exported at T0 are reported. A
    // program assigning its own global is its own business and would bury the
    // signal, which is the same rule the globals monitor settled on.
    if (opcode == LOP_SETGLOBAL)
    {
        if (const TString* key = constantString(proto, static_cast<int>(pc[1])))
        {
            const std::string name(getstr(key), key->len);
            if (gIntegratedTablesCaptured && gIntegratedNames.count(name) != 0)
            {
                std::string site;
                appendEnvSite(site, proto, static_cast<int>(pc - proto->code));
                noteEnvironmentWrite(state, site, name);
            }
        }
        return;
    }
    if (opcode == LOP_SETTABLEKS)
    {
        const StkId owner = ci->base + LUAU_INSN_B(instruction);
        if (owner < ci->top && ttistable(owner) && gIntegratedTablesCaptured
            && gIntegratedTables.count(hvalue(owner)) != 0)
        {
            if (const TString* key = constantString(proto, static_cast<int>(pc[1])))
            {
                std::string site;
                appendEnvSite(site, proto, static_cast<int>(pc - proto->code));
                std::string ownerName;
                if (const auto found = gIntegratedTableNames.find(hvalue(owner));
                    found != gIntegratedTableNames.end())
                    ownerName = found->second;
                else if (const char* known = environmentTableName(hvalue(owner)))
                    ownerName = known;
                else
                    ownerName = "?";
                noteEnvironmentWrite(state, site,
                    ownerName + "." + std::string(getstr(key), key->len),
                    hvalue(owner));
            }
        }
        else if (config_.envLogGuestCalls && owner < ci->top
                 && ttistable(owner))
        {
            // A write to one of the SCRIPT'S OWN tables. Normally out of
            // scope -- env logging reports what a script does to its HOST --
            // but the table-state rule needs every table ever written,
            // including the guest's, or it cannot clear a single read.
            if (const TString* key = constantString(proto,
                                                    static_cast<int>(pc[1])))
            {
                std::string site;
                appendEnvSite(site, proto,
                              static_cast<int>(pc - proto->code));
                noteEnvironmentWrite(state, site,
                    "?." + std::string(getstr(key), key->len),
                    hvalue(owner));
            }
        }
        return;
    }
    // SETLIST fills a table constructor: `SHARED_T = {10, 20, 30}` never
    // reaches SETTABLE at all, so without this the table is never recorded as
    // written and `ext & written_tables` stays empty -- which let the junkfold
    // mutation suite FOLD a function reading that shared table, on 12 of 14
    // bases. Construction counts as a write for this rule: the question it
    // answers is "did the script put contents in this table", and a
    // script-filled table is not one whose reads can be pinned.
    if (config_.envLogGuestCalls && opcode == LOP_SETLIST)
    {
        const StkId target = ci->base + LUAU_INSN_A(instruction);
        if (target < ci->top && ttistable(target))
        {
            std::string site;
            appendEnvSite(site, proto, static_cast<int>(pc - proto->code));
            noteEnvironmentWrite(state, site, "?.{}", hvalue(target));
        }
        return;
    }
    // SETTABLE (dynamic key) and SETTABLEN (numeric key) write tables too.
    // Covering only SETTABLEKS would be UNSOUND rather than conservative: the
    // table-state rule reads "was this table ever written?", so a write it
    // never sees makes a mutable table look frozen and clears a fold that
    // should have been refused. Key text is not recoverable for these, and is
    // not needed -- the rule turns on the table IDENTITY.
    if (config_.envLogGuestCalls
        && (opcode == LOP_SETTABLE || opcode == LOP_SETTABLEN))
    {
        const StkId owner = ci->base + LUAU_INSN_B(instruction);
        if (owner < ci->top && ttistable(owner))
        {
            std::string site;
            appendEnvSite(site, proto, static_cast<int>(pc - proto->code));
            noteEnvironmentWrite(state, site, "?.[]", hvalue(owner));
        }
        return;
    }
    // GETTABLE (dynamic key) and GETTABLEN (numeric key) read tables too, and
    // `SHARED_T[1]` -- the exact shape the leaking mutants used -- is a
    // GETTABLEN. Covering only GETTABLEKS leaves those reads invisible.
    if (config_.envLogGuestCalls
        && (opcode == LOP_GETTABLE || opcode == LOP_GETTABLEN))
    {
        const StkId table = ci->base + LUAU_INSN_B(instruction);
        if (table < ci->top && ttistable(table))
            noteEnvironmentMemberRead(state, hvalue(table), "[]", 2);
        return;
    }
    if (opcode == LOP_GETTABLEKS)
    {
        const StkId table = ci->base + LUAU_INSN_B(instruction);
        if (table < ci->top && ttistable(table))
        {
            if (const TString* key = constantString(proto, static_cast<int>(pc[1])))
                noteEnvironmentMemberRead(state, hvalue(table), getstr(key), key->len);
        }
        else if (table < ci->top && ttisuserdata(table))
        {
            // Lua cannot fabricate userdata: any userdata receiver came from the
            // host, so a member read on one is an environment access by
            // construction. Instances ARE userdata, so testing only ttistable
            // made every property read on the Roblox object graph invisible --
            // game.Workspace, part.Parent, player.Character left no trace, and
            // only FAILED reads surfaced, through the error channel. A sample
            // reading a property it expects to exist was unobservable.
            if (const TString* key = constantString(proto, static_cast<int>(pc[1])))
            {
                // luaL_typename resolves __type with a raw metatable read, so
                // the owner reads Instance / Random / RBXScriptSignal rather
                // than a bare "userdata", and no metamethod runs.
                lua_checkstack(state, 1);
                setobj2s(state, state->top, table);
                state->top++;
                // The path this object was handed out under, if it was seen
                // being fetched; its type otherwise, which is all that is known
                // for an object the program got some other way.
                const char* owner = luaL_typename(state, -1);
                if (const auto known =
                        impl_->objectPaths.find(static_cast<const void*>(gcvalue(table)));
                    known != impl_->objectPaths.end())
                    owner = known->second.c_str();
                const std::size_t ownerLen = owner ? std::strlen(owner) : 0;
                if (owner && ownerLen > 0)
                {
                    noteEnvironmentImportRead(state, owner, ownerLen, getstr(key), key->len);
                    impl_->pathFetchRegister = LUAU_INSN_A(instruction);
                    impl_->pathFetchCi = ci;
                    impl_->pathFetchPath =
                        std::string(owner) + "." + std::string(getstr(key), key->len);
                }
                lua_pop(state, 1);
            }
        }
        return;
    }
    if (opcode == LOP_GETIMPORT)
    {
        // The fused form: aux packs a count and up to three constant indices,
        // so `string.format` arrives as one instruction with no GETGLOBAL and no
        // GETTABLEKS. A proxy could never see this at all -- at -O1 the import
        // is resolved once and cached, so the table is never indexed again.
        const std::uint32_t aux = pc[1];
        const int count = static_cast<int>(aux >> 30);
        const int ids[3] = {static_cast<int>((aux >> 20) & 1023),
                            static_cast<int>((aux >> 10) & 1023),
                            static_cast<int>(aux & 1023)};
        if (count >= 1)
            if (const TString* root = constantString(proto, ids[0]))
            {
                noteEnvironmentGlobalRead(state, getstr(root), root->len);
                if (count == 1)
                {
                    impl_->pathFetchRegister = LUAU_INSN_A(instruction);
                    impl_->pathFetchCi = ci;
                    impl_->pathFetchPath.assign(getstr(root), root->len);
                }
                // The owner accumulates. Reporting the ROOT for every member --
                // which is what stood here -- turned Enum.KeyCode.A into the
                // pair (Enum.KeyCode, Enum.A): the second names a member that
                // does not exist on Enum and hides which table was really
                // indexed. Two-part imports like string.format were unaffected,
                // which is why it went unnoticed.
                std::string owner(getstr(root), root->len);
                for (int index = 1; index < count && index < 3; ++index)
                    if (const TString* member = constantString(proto, ids[index]))
                    {
                        noteEnvironmentImportRead(state, owner.c_str(), owner.size(),
                                                  getstr(member), member->len);
                        owner += ".";
                        owner.append(getstr(member), member->len);
                        // The last member of the import is what lands in the
                        // register, so that is the object this path names.
                        impl_->pathFetchRegister = LUAU_INSN_A(instruction);
                        impl_->pathFetchCi = ci;
                        impl_->pathFetchPath = owner;
                    }
            }
        return;
    }

    // A call the compiler lowered to a builtin. FASTCALL runs the builtin inline
    // and jumps over the ordinary GETIMPORT+CALL that follows, so that CALL
    // never executes and decoding CALL alone missed every builtin call --
    // string.sub, buffer.writeu8, math.floor. The id is operand A in every form.
    if (config_.envLog
        && (opcode == LOP_FASTCALL || opcode == LOP_FASTCALL1 || opcode == LOP_FASTCALL2
            || opcode == LOP_FASTCALL2K || opcode == LOP_FASTCALL3))
    {
        if (config_.envLogMax > 0 && impl_->envEntries >= config_.envLogMax)
            return;
        const char* builtin = luauBuiltinName(LUAU_INSN_A(instruction));
        if (!builtin)
            return;
        // Recorded, not emitted. On success the VM resumes at pc + C + 1,
        // past the GETIMPORT+CALL it skipped; on a bail it continues into them
        // and the ordinary call path logs the same call WITH its arguments and
        // result, which is the better record of the two. The next instruction
        // decides which one survives.
        impl_->fastcallPending = true;
        // The BAIL address, not the resume address: LOP_FASTCALL does
        // `insn = *pc++` before anything else, so on success it lands at
        // pc + skip + 2 -- an off-by-one that is easy to get wrong and that
        // silently discards every successful builtin. On a bail it simply
        // continues at pc + 1, which needs no arithmetic and cannot drift.
        // The instruction AFTER this one, which is where a bail continues.
        // FASTCALL is one word but FASTCALL2/2K/3 carry an AUX word, so a fixed
        // +1 committed every bailed two-word form -- bit32.arshift inside an
        // xpcall handler was logged by the builtin path AND by the ordinary
        // GETIMPORT+CALL it fell through to. getOpLength is the VM's own answer.
        impl_->fastcallResume =
            pc + Luau::getOpLength(static_cast<LuauOpcode>(LUAU_INSN_OP(instruction)));
        impl_->fastcallCi = ci;
        impl_->fastcallProto = proto;
        impl_->fastcallPcOffset = static_cast<int>(pc - proto->code);
        impl_->fastcallName = builtin;

        // Luau executes the builtin inline and jumps over the GETIMPORT+CALL
        // that follows, so the tracer never saw an argument list and wrote a
        // bare "(...)": every math, bit32 and string call by a script that does
        // not defeat import folding was logged as content-free. The guarded
        // CALL carries the register window -- the VM itself reads it from there
        // -- so the arguments can be rendered here and the results after.
        impl_->fastcallArgs.clear();
        impl_->fastcallResultRegister = -1;
        impl_->fastcallResults = 0;
        {
            const Instruction* scan = pc
                + Luau::getOpLength(static_cast<LuauOpcode>(LUAU_INSN_OP(instruction)));
            for (int hop = 0; hop < 5; ++hop)
            {
                const int scanOp = LUAU_INSN_OP(*scan);
                if (scanOp == LOP_CALL)
                {
                    const int resultRegister = LUAU_INSN_A(*scan);
                    const StkId ra = ci->base + resultRegister;
                    // Where the arguments live depends on the variant. Only
                    // the plain FASTCALL has them staged in the call window;
                    // the fused forms pass them straight from their own
                    // operands and the window still holds whatever was there
                    // before -- reading it gave bit32.bxor(12, "Instance")
                    // for bit32.bxor(12, 10).
                    const std::uint32_t aux = *(pc + 1);
                    const auto addReg = [&](int reg) {
                        const StkId slot = ci->base + reg;
                        if (slot >= ci->top)
                            return;
                        if (!impl_->fastcallArgs.empty())
                            impl_->fastcallArgs += ", ";
                        appendEnvValue(impl_->fastcallArgs, state, slot);
                    };
                    const auto addConstant = [&](int index) {
                        if (!impl_->fastcallArgs.empty())
                            impl_->fastcallArgs += ", ";
                        appendEnvValue(impl_->fastcallArgs, state, &proto->k[index]);
                    };
                    switch (opcode)
                    {
                    case LOP_FASTCALL1:
                        addReg(LUAU_INSN_B(instruction));
                        break;
                    case LOP_FASTCALL2:
                        addReg(LUAU_INSN_B(instruction));
                        addReg(static_cast<int>(aux));
                        break;
                    case LOP_FASTCALL2K:
                        addReg(LUAU_INSN_B(instruction));
                        addConstant(static_cast<int>(aux));
                        break;
                    case LOP_FASTCALL3:
                        addReg(LUAU_INSN_B(instruction));
                        addReg(LUAU_INSN_AUX_A(aux));
                        addReg(LUAU_INSN_AUX_B(aux));
                        break;
                    default:
                    {
                        const int declared = LUAU_INSN_B(*scan) - 1;
                        const int count = declared >= 0
                            ? declared
                            : static_cast<int>(state->top - ra - 1);
                        for (int index = 0; index < count; ++index)
                        {
                            const StkId slot = ra + 1 + index;
                            if (slot >= ci->top)
                                break;
                            if (index > 0)
                                impl_->fastcallArgs += ", ";
                            appendEnvValue(impl_->fastcallArgs, state, slot);
                        }
                        break;
                    }
                    }
                    impl_->fastcallResultRegister = resultRegister;
                    impl_->fastcallResults = LUAU_INSN_C(*scan) - 1;
                    break;
                }
                scan += Luau::getOpLength(static_cast<LuauOpcode>(scanOp));
            }
        }
        return;
    }

    // obj:Method() is NAMECALL immediately followed by CALL, and the VM falls
    // through from one into the other without returning to the dispatch loop
    // ("intentional fallthrough to CALL" in lvmexecute.cpp). The hook is never
    // invoked for that CALL, so decoding CALL alone missed every method call a
    // script makes -- game:Destroy(), part:IsA(), and the whole Instance method
    // surface were invisible here. The method is named at the NAMECALL but not
    // yet resolved, so this reports the call by receiver type and method name.
    if (opcode == LOP_NAMECALL && config_.envLog)
    {
        if (config_.envLogMax > 0 && impl_->envEntries >= config_.envLogMax)
            return;
        const TString* method = constantString(proto, static_cast<int>(pc[1]));
        const StkId object = ci->base + LUAU_INSN_B(instruction);
        if (!method || object >= ci->top)
            return;

        // A method on a table the PROGRAM built is its own code, not the
        // environment surface this log exists to describe.
        //
        // This branch was added for the Instance methods -- game:Destroy(),
        // part:IsA() -- whose receivers are userdata and are untouched here. A
        // plain table receiver that was not part of the environment at T0 is
        // the program's own object, and on an obfuscated sample that is the
        // overwhelming majority of the log: 388,568 of 1,780,050 lines, tens of
        // thousands apiece for names like zO and hO that are its VM dispatch.
        //
        // Filtering on the METHOD does not work here: the lookup that would
        // resolve it is a rawget, and a dispatch table supplies its methods
        // through a metatable, so the method resolves to nothing. The receiver
        // is what answers.
        if (ttistable(object) && gIntegratedTablesCaptured && !gIntegratedTables.empty()
            && gIntegratedTables.count(hvalue(object)) == 0)
            return;

        // Logged as the ordinary call it is: the method name, with the receiver
        // as the first argument, exactly as `Method(obj)` would be recorded.
        std::string name(getstr(method), method->len);
        const std::uint64_t total = ++impl_->envCounts[name];
        ++impl_->envEntries;
        if (impl_->envLogBreak[1])
            roblox::debuggerBreakNow(state, name.c_str());

        // *** THE ARGUMENTS ARE IN PLACE HERE, AND THIS USED TO CLAIM THEY
        // WERE NOT. *** What stood here rendered every namecall as
        //     rep("A", ...)  [namecall]
        // on the stated grounds that only the receiver existed yet. That is
        // wrong: Luau REQUIRES a NAMECALL to be immediately followed by its
        // CALL, so the call site has already evaluated the arguments into the
        // registers above the frame, and the fused CALL's B field says how many
        // there are. The debugger's namecall watch has always read them this
        // way; only this logger elided them.
        //
        // The cost of the elision was not cosmetic. It made an argument list
        // that EXISTS look like one that could not be seen, and a reader
        // grepping the log for a value it contained found nothing -- which is
        // how a namecall to a C function got misfiled as a second logger blind
        // spot. Same category as the pcall gap below: an absence in the log
        // that does not mean an absence in the run.
        //
        // NAMECALL is two words, so the fused CALL is at pc[2].
        const int calleeRegister = LUAU_INSN_A(instruction);
        const Instruction fused = pc[2];
        const int fusedB = LUAU_INSN_B(fused);
        // B counts the callee and the receiver among its arguments. B == 0 is
        // variadic and has no static count, but the multret expression that
        // produced the arguments already set top to the end of them, and this
        // runs before NAMECALL touches anything.
        const int extraArguments = fusedB > 1
            ? fusedB - 2
            : (fusedB == 0 ? std::max(0,
                   static_cast<int>(state->top - state->base) - (calleeRegister + 2))
                           : 0);

        Impl::EnvPending entry;
        std::string& line = entry.text;
        line += "#";
        line += std::to_string(impl_->envEntries);
        line += "  ";
        appendEnvSite(line, proto, static_cast<int>(pc - proto->code));
        line += "  ";
        line += name;
        line += "(";
        appendEnvValue(line, state, object);
        for (int index = 0; index < extraArguments; ++index)
        {
            const StkId slot = ci->base + calleeRegister + 2 + index;
            if (slot >= ci->top || slot >= state->top)
                break;
            line += ", ";
            appendEnvValue(line, state, slot);
        }
        line += ")  [namecall]";

        // The result lands in the callee's register once the fused CALL
        // returns, exactly as it does for a direct call, so it can be settled
        // the same way. Namecalls used to carry no result at all.
        entry.ci = ci;
        entry.resultRegister = calleeRegister;
        entry.wanted = LUAU_INSN_C(fused) > 0 ? LUAU_INSN_C(fused) - 1 : -1;
        entry.name = name;
        entry.total = total;
        entry.entryNumber = impl_->envEntries;
        impl_->envPending.push_back(std::move(entry));
        return;
    }

    if (opcode != LOP_CALL)
        return;
    if (!config_.envLog)
        return;

    const int functionRegister = LUAU_INSN_A(instruction);
    const int argumentField = LUAU_INSN_B(instruction);
    const int resultField = LUAU_INSN_C(instruction);

    const StkId callee = ci->base + functionRegister;
    if (callee >= ci->top || !ttisfunction(callee))
        return;
    Closure* target = clvalue(callee);
    // A Lua callee is the script's own code. Logged only on request -- and
    // EVERY union access below has to be guarded once it is, because Closure
    // overlays its C and Lua halves. Relaxing this test alone segfaulted the
    // run (exit 139): `target->c.f` and `c.debugname` are garbage for a Lua
    // closure, and the crash presented through a pipe as rc=0 with an empty
    // log, which reads like the flag simply doing nothing.
    const bool calleeIsLua = !target->isC;
    if (calleeIsLua && !config_.envLogGuestCalls)
        return;

    // Every C closure call is environment surface, with ONE exclusion: the fake
    // C closures newcclosure builds to make a Lua function look native. That
    // wrapper is the only way a script can manufacture a C closure, so it is
    // the only thing this has to reject, and it is one pointer comparison.
    //
    // What stood here tried to PROVE each callee belonged to the environment --
    // by closure identity, then by C function pointer, then by scanning the
    // Instance method-name cache with lua_next on every call that missed the
    // first two -- and DROPPED anything it could not attribute. Attribution is
    // a naming problem; using it as an admission test meant any type that mints
    // a fresh closure per __index (CFrame, Random, RBXScriptSignal) vanished
    // from the log the moment its method was hoisted:
    //     local f = cf.ToEulerAnglesXYZ
    //     f(cf)                            -- was never logged
    // Each such type needed its own special case, and a missing one was silent.
    // Inverting the test removes the whole category, and the per-call registry
    // scan with it.
    // newcclosure's fake C closures are the one thing to reject here; a Lua
    // callee cannot be one, and reading `c.f` to ask would be the union bug.
    if (!calleeIsLua
        && roblox::executorIsForwardedClosure(reinterpret_cast<const void*>(target->c.f)))
    {
        Closure* forwarded = unwrapForwardedClosure(target);
        if (!forwarded)
            return;
        target = forwarded;
    }

    // Naming, best effort. Never a filter: an unnamed call is still a call, and
    // reporting it as "?" beats not reporting it.
    // Factored into a lambda because the pcall/xpcall unwrap below has to name
    // closures the LOP_CALL path never sees.
    const auto nameOf = [this](Closure* fn) -> std::string {
        if (const auto byClosure = impl_->envClosures.find(fn);
            byClosure != impl_->envClosures.end())
            return byClosure->second;
        if (!fn->isC)
        {
            // A guest closure names itself through its prototype. Same shape as
            // RobloxDebugger's closureDebugName; the C lookups below would read
            // the wrong half of the union.
            return fn->l.p && fn->l.p->debugname ? getstr(fn->l.p->debugname)
                                                 : "?";
        }
        if (const auto byFunction =
                impl_->envFunctions.find(reinterpret_cast<const void*>(fn->c.f));
            byFunction != impl_->envFunctions.end())
            return byFunction->second;
        // The name the environment gave the closure when it built it.
        return fn->c.debugname ? fn->c.debugname : "?";
    };

    std::string methodName = nameOf(target);
    const std::string* exported = &methodName;

    if (config_.envLogMax > 0 && impl_->envEntries >= config_.envLogMax)
        return;

    const std::string name = *exported;
    const std::uint64_t total = ++impl_->envCounts[name];
    ++impl_->envEntries;
    if (impl_->envLogBreak[1])
        roblox::debuggerBreakNow(state, name.c_str());

    Impl::EnvPending entry;
    std::string& line = entry.text;
    line += "#";
    line += std::to_string(impl_->envEntries);
    line += "  ";
    appendEnvSite(line, proto, static_cast<int>(pc - proto->code));
    line += "  ";
    line += name;
    line += "(";
    const int arguments = argumentField > 0
        ? argumentField - 1
        : static_cast<int>(state->top - (callee + 1));
    for (int index = 0; index < arguments; ++index)
    {
        const StkId slot = callee + 1 + index;
        if (slot >= ci->top)
            break;
        if (index > 0)
            line += ", ";
        appendEnvValue(line, state, slot);
    }
    line += ")";

    // The results land in the same registers once the call returns; pick them up
    // on the next step that reaches this frame.
    entry.ci = ci;
    entry.resultRegister = functionRegister;
    entry.wanted = resultField > 0 ? resultField - 1 : -1;
    entry.name = name;
    entry.total = total;
    entry.entryNumber = impl_->envEntries;
    impl_->envPending.push_back(std::move(entry));

    // *** pcall AND xpcall DISPATCH THEIR CALLEE INSIDE C, NOT THROUGH
    // LOP_CALL, SO THIS LOGGER NEVER SAW IT. ***
    //
    //     pcall(Instance.new, "BoolValue")     <- the Instance.new call was
    //                                             ABSENT from the log
    //     pcall(function() Instance.new(...) end)  <- logged, because the Lua
    //                                             closure runs bytecode and its
    //                                             LOP_CALL is visible
    //
    // The pcall itself was always logged, carrying the callee as an ARGUMENT --
    // which is what made this so easy to miss: the log looked populated. But a
    // call that happened and is absent from the log is indistinguishable from a
    // call that never happened, and an audit that concluded "the sample never
    // touches X" from an envdump was unsound while this existed. That is the
    // same failure mode that produced the FromName retraction.
    //
    // Handled here rather than by hooking every C entry point: pcall's callee is
    // sitting on the stack at the moment the pcall is logged, so one unwrap
    // catches it. The loop is for NESTING -- pcall(pcall, f, ...) -- where each
    // level dispatches the next inside C as well.
    //
    // RESIDUAL, AND DELIBERATELY NOT PAPERED OVER: any OTHER C function that
    // calls a C callback internally has the same shape (table.sort with a C
    // comparator, gsub with a C replacement). Those take a Lua function in every
    // case measured so far, and inventing an unwrap per builtin without a
    // reported case would be guessing. Only pcall/xpcall are unwrapped.
    const auto isProtectedCall = [](const std::string& fn) {
        // Luau registers pcall's C function under the name ypcall.
        return fn == "pcall" || fn == "ypcall" || fn == "xpcall";
    };
    if (!isProtectedCall(name))
        return;

    std::string outer = name;
    StkId slot = callee + 1;              // the protected callee
    // How many values the CURRENT protected call received. Bounding the render
    // by ci->top instead of this printed the callee itself as a trailing
    // argument -- pcall(Instance.new, "BoolValue") came out as
    // Instance.new("BoolValue", function: ...).
    int remaining = arguments;
    while (isProtectedCall(outer))
    {
        if (remaining <= 0 || slot >= ci->top || slot >= state->top
            || !ttisfunction(slot))
            break;
        Closure* inner = clvalue(slot);
        // xpcall(f, handler, ...) puts the handler between the callee and its
        // arguments; pcall(f, ...) does not.
        const int consumed = outer == "xpcall" ? 2 : 1;
        StkId innerArgs = slot + consumed;
        const int innerCount = remaining - consumed;
        if (innerCount < 0)
            break;
        if (!inner->isC)
            break;    // a Lua callee runs bytecode, so its own calls are visible
        if (roblox::executorIsForwardedClosure(reinterpret_cast<const void*>(inner->c.f)))
        {
            Closure* forwarded = unwrapForwardedClosure(inner);
            if (!forwarded)
                break;
            inner = forwarded;
        }
        if (config_.envLogMax > 0 && impl_->envEntries >= config_.envLogMax)
            break;

        const std::string innerName = nameOf(inner);
        const std::uint64_t innerTotal = ++impl_->envCounts[innerName];
        ++impl_->envEntries;

        std::string text;
        text += "#";
        text += std::to_string(impl_->envEntries);
        text += "  ";
        appendEnvSite(text, proto, static_cast<int>(pc - proto->code));
        text += "  ";
        text += innerName;
        text += "(";
        for (int index = 0; index < innerCount; ++index)
        {
            const StkId argument = innerArgs + index;
            if (argument >= ci->top || argument >= state->top)
                break;
            if (index > 0)
                text += ", ";
            appendEnvValue(text, state, argument);
        }
        text += ")";
        // The result is genuinely not observable from here -- it is consumed by
        // pcall inside C and never lands in a register this frame. Saying so
        // beats printing an empty tuple that reads as "returned nothing".
        text += "  -> (dispatched by ";
        text += outer;
        text += ", result not observable)  [total ";
        text += std::to_string(innerTotal);
        text += "]";
        text.push_back('\n');
        emitEnvLine(std::move(text), impl_->envEntries);

        if (impl_->envLogBreak[1])
            roblox::debuggerBreakNow(state, innerName.c_str());

        outer = innerName;
        slot = innerArgs;
        remaining = innerCount;
    }
}

bool VmCapture::wantsAnyEnvLog() const noexcept
{
    return config_.envLog || config_.envLogGlobals || config_.envLogAllGlobals
        || config_.envLogTables;
}

// Which tables belong to the environment, by identity. Collected once by
// walking the global chain and RECORDING pointers -- nothing is written, so the
// guest cannot tell the walk happened. _G, shared and xdebug are excluded for
// the same reasons as before: the first two are the script's own storage and
// the third is the debugger's.
bool VmCapture::isEnvironmentTable(lua_State* state, void* table)
{
    if (!table)
        return false;
    // When the census exists it is the answer -- it is exhaustive, so a table
    // it does not hold is the program's. The lazy walk below is only for runs
    // that never took one.
    if (gIntegratedTablesCaptured)
        return gIntegratedTables.count(table) != 0;
    if (!impl_->envTablesCollected)
    {
        impl_->envTablesCollected = true;
        const int base = lua_gettop(state);
        lua_pushvalue(state, LUA_GLOBALSINDEX);
        for (int depth = 0; depth < 8 && lua_istable(state, -1); ++depth)
        {
            const int level = lua_gettop(state);
            impl_->envTables.emplace(const_cast<void*>(lua_topointer(state, level)), "_ENV");
            lua_pushnil(state);
            while (lua_next(state, level) != 0)
            {
                if (lua_istable(state, -1) && lua_type(state, -2) == LUA_TSTRING)
                {
                    const char* name = lua_tostring(state, -2);
                    const bool excluded = std::strcmp(name, "_G") == 0 ||
                        std::strcmp(name, "shared") == 0 || std::strcmp(name, "xdebug") == 0;
                    if (!excluded)
                        impl_->envTables.emplace(
                            const_cast<void*>(lua_topointer(state, -1)), name);
                }
                lua_pop(state, 1);
            }
            if (!lua_getmetatable(state, level))
                break;
            lua_getfield(state, -1, "__index");
            lua_remove(state, -2);
        }
        lua_settop(state, base);
    }
    return impl_->envTables.count(table) != 0;
}

// A global read. "index" reports only the ones that resolve to nil; "global"
// and "nested" report every one. The lookup is a plain table walk over a chain
// this host keeps free of C metamethods, so it runs no guest code.
// The name of a Luau builtin by its bytecode id, so a call the compiler
// lowered to a FASTCALL can be reported like any other. Generated from the
// LuauBuiltinFunction enum: the id is the enum's own ordinal.
const char* const kBuiltinNames[] = {
    "", "assert", "math.abs", "math.acos",
    "math.asin", "math.atan2", "math.atan", "math.ceil",
    "math.cosh", "math.cos", "math.deg", "math.exp",
    "math.floor", "math.fmod", "math.frexp", "math.ldexp",
    "math.log10", "math.log", "math.max", "math.min",
    "math.modf", "math.pow", "math.rad", "math.sinh",
    "math.sin", "math.sqrt", "math.tanh", "math.tan",
    "bit32.arshift", "bit32.band", "bit32.bnot", "bit32.bor",
    "bit32.bxor", "bit32.btest", "bit32.extract", "bit32.lrotate",
    "bit32.lshift", "bit32.replace", "bit32.rrotate", "bit32.rshift",
    "type", "string.byte", "string.char", "string.len",
    "typeof", "string.sub", "math.clamp", "math.sign",
    "math.round", "rawset", "rawget", "rawequal",
    "table.insert", "table.unpack", "vector", "bit32.countlz",
    "bit32.countrz", "select", "rawlen", "bit32.extractk",
    "getmetatable", "setmetatable", "tonumber", "tostring",
    "bit32.byteswap", "buffer.readi8", "buffer.readu8", "buffer.writeu8",
    "buffer.readi16", "buffer.readu16", "buffer.writeu16", "buffer.readi32",
    "buffer.readu32", "buffer.writeu32", "buffer.readf32", "buffer.writef32",
    "buffer.readf64", "buffer.writef64", "vector.magnitude", "vector.normalize",
    "vector.cross", "vector.dot", "vector.floor", "vector.ceil",
    "vector.abs", "vector.sign", "vector.clamp", "vector.min",
    "vector.max", "math.lerp", "vector.lerp", "math.isnan",
    "math.isinf", "math.isfinite", "integer_create", "integer_tonumber",
    "integer_neg", "integer_add", "integer_sub", "integer_mul",
    "integer_div", "integer_min", "integer_max", "integer_rem",
    "integer_idiv", "integer_udiv", "integer_urem", "integer_mod",
    "integer_clamp", "integer_band", "integer_bor", "integer_bnot",
    "integer_bxor", "integer_lt", "integer_le", "integer_ult",
    "integer_ule", "integer_gt", "integer_ge", "integer_ugt",
    "integer_uge", "integer_lshift", "integer_rshift", "integer_arshift",
    "integer_lrotate", "integer_rrotate", "integer_extract", "integer_btest",
    "integer_countrz", "integer_countlz", "integer_bswap", "buffer.readinteger",
    "buffer.writeinteger",
};

const char* luauBuiltinName(int id)
{
    if (id <= 0 || id >= static_cast<int>(sizeof(kBuiltinNames) / sizeof(kBuiltinNames[0])))
        return nullptr;
    const char* name = kBuiltinNames[id];
    return (name && name[0]) ? name : nullptr;
}


namespace
{
// *** THE DEBUGGER'S ENVIRONMENT IS NOT THE GUEST'S. ***
//
// `--envdump` answers "what does this program do to its host". `xdebug` is a
// SEPARATE environment the debugger installs beside the guest's; its functions
// and globals belong to the tooling, not to the program under test, so tracing
// them tells you about the instrument rather than the subject.
//
// The call path already excluded it -- xdebug is skipped when the environment
// function set is walked -- but the GLOBAL READ and TABLE ACCESS paths did not,
// so a guest that so much as mentioned `xdebug` produced entries for a table it
// was never being measured against. One predicate, consulted by every path, so
// the exclusion cannot be right in one place and wrong in another.
//
// Note this hides the NAME from the log, not from the guest: xdebug stays
// visible and callable exactly as before. Concealing the table itself is
// xdebug.hookfunc's job, and a different one.
[[nodiscard]] bool isDebuggerEnvironmentName(const char* name, std::size_t len) noexcept
{
    static constexpr std::string_view kDebuggerGlobal = "xdebug";
    return name && len == kDebuggerGlobal.size()
        && std::memcmp(name, kDebuggerGlobal.data(), len) == 0;
}
} // namespace

void VmCapture::noteEnvironmentGlobalRead(lua_State* state, const char* name, std::size_t len)
{
    if (!wantsEnvGlobalLog() || !name || len == 0)
        return;
    if (isDebuggerEnvironmentName(name, len))
        return;
    const int base = lua_gettop(state);
    lua_getfield(state, LUA_GLOBALSINDEX, name);
    const bool missing = lua_isnil(state, -1);
    lua_settop(state, base);
    if (missing)
    {
        noteEnvironmentGlobalMiss(state, name, len);
        return;
    }
    if (config_.envLogAllGlobals)
        noteEnvironmentGlobalHit(state, name, len);
}

// A global read that resolved. Only "global" and "nested" record these; a miss
// is reported by noteEnvironmentGlobalMiss, which says so in its own words.
void VmCapture::noteEnvironmentGlobalHit(lua_State* state, const char* name, std::size_t len)
{
    if (!config_.envLogAllGlobals || debuggerIsActing(state))
        return;
    if (isDebuggerEnvironmentName(name, len))
        return;
    if (config_.envLogMax > 0 && impl_->envEntries >= config_.envLogMax)
        return;
    if (!impl_->envLogToFile || !impl_->envOut.is_open())
    {
        ++impl_->envGlobalReads;
        return;
    }

    std::string line = "=  GLOBAL READ  ";
    bool sited = false;
    for (CallInfo* ci = state->ci; ci > state->base_ci && !sited; --ci)
    {
        if (!ttisfunction(ci->func))
            continue;
        Closure* frame = clvalue(ci->func);
        if (frame->isC || !frame->l.p)
            continue;
        appendEnvSite(line, frame->l.p, pcRel(ci->savedpc, frame->l.p));
        sited = true;
    }
    if (!sited)
        line += "?";
    line += "  :  ";
    line.append(name, len);
    line.push_back('\n');
    emitEnvLine(std::move(line), impl_->envEntries);
    ++impl_->envGlobalReads;
    ++impl_->envEntries;
    if ((impl_->envEntries & 127) == 0)
        impl_->envOut.flush();
}

// The reverse of environmentTableName: a name back to the table it stands for.
//
// An IMPORT read (`table.pack`, `http.request`) reaches the VM as a
// global.field PAIR OF NAMES -- GETIMPORT never materialises the owner table,
// so the read site has no pointer to log. That left every TABLE ACCESS line
// name-only, and the purity analysis cannot answer "was a table this call read
// ever written?" from a name: two different tables both reached as `x.field`
// are the same text.
//
// Resolved by scanning the name maps rather than by asking the VM. Looking the
// global up with lua_getglobal/lua_rawget would manipulate the Lua stack in the
// middle of instruction dispatch, inside a log hook -- a good way to corrupt a
// run in a way that reads like an obfuscator defence. The maps are small and
// already in hand.
const void* VmCapture::environmentTableByName(const char* name,
                                              std::size_t len) const
{
    if (!name || len == 0)
        return nullptr;
    const std::string_view wanted(name, len);
    for (const auto& entry : gIntegratedTableNames)
        if (entry.second == wanted)
            return entry.first;
    for (const auto& entry : impl_->envTables)
        if (entry.second == wanted)
            return entry.first;
    return nullptr;
}

const char* VmCapture::environmentTableName(void* table) const
{
    // The T0 census first: it walks the whole graph and knows each table by its
    // full path. impl_->envTables is the older, chain-only map and survives
    // only for runs where no census was taken.
    if (const auto named = gIntegratedTableNames.find(table);
        named != gIntegratedTableNames.end())
        return named->second.c_str();
    const auto found = impl_->envTables.find(table);
    return found == impl_->envTables.end() ? "?" : found->second.c_str();
}

// A write into the environment, reported in the same shape as a read so the two
// sit together in the log and diff against each other.
// Buffer one log line at `position`, then release whatever is now safe.
void VmCapture::emitEnvLine(std::string text, std::uint64_t position)
{
    if (!impl_->envLogToFile || !impl_->envOut.is_open())
        return;
    Impl::EnvOutLine line;
    line.position = position;
    line.sequence = ++impl_->envOutSequence;
    line.text = std::move(text);
    impl_->envOutBuffer.push_back(std::move(line));
    drainEnvLines(false);
}

// Release every buffered line that no outstanding call can precede. `all`
// forces the buffer out regardless, for the end of the run.
void VmCapture::drainEnvLines(bool all)
{
    if (impl_->envOutBuffer.empty() || !impl_->envOut.is_open())
        return;

    // The oldest call still awaiting a result. Anything at or after its
    // position may still be preceded by it, so it has to wait.
    std::uint64_t barrier = ~std::uint64_t{0};
    if (!all && !impl_->envPending.empty())
        barrier = impl_->envPending.front().entryNumber;

    // A pathological run must not buy ordering with unbounded memory.
    constexpr std::size_t kMaxHeld = 1u << 16;
    if (impl_->envOutBuffer.size() > kMaxHeld)
        barrier = ~std::uint64_t{0};

    if (barrier != ~std::uint64_t{0}
        && std::none_of(impl_->envOutBuffer.begin(), impl_->envOutBuffer.end(),
            [barrier](const Impl::EnvOutLine& line) { return line.position < barrier; }))
        return;

    std::sort(impl_->envOutBuffer.begin(), impl_->envOutBuffer.end(),
        [](const Impl::EnvOutLine& a, const Impl::EnvOutLine& b) {
            return a.position != b.position ? a.position < b.position : a.sequence < b.sequence;
        });

    std::size_t written = 0;
    for (const Impl::EnvOutLine& line : impl_->envOutBuffer)
    {
        if (line.position >= barrier)
            break;
        impl_->envOut.write(line.text.data(), static_cast<std::streamsize>(line.text.size()));
        ++written;
    }
    impl_->envOutBuffer.erase(impl_->envOutBuffer.begin(),
                              impl_->envOutBuffer.begin() + static_cast<std::ptrdiff_t>(written));
    impl_->envOut.flush();
}

void VmCapture::noteEnvironmentWrite(lua_State* state, const std::string& site,
                                     const std::string& target,
                                     const void* identity)
{
    if (!wantsAnyEnvLog() || debuggerIsActing(state))
        return;
    if (!impl_->envLogToFile || !impl_->envOut.is_open())
        return;
    if (config_.envLogMax > 0 && impl_->envEntries >= config_.envLogMax)
        return;
    (void)state;
    std::string line = "~  WRITE  ";
    line += site;
    line += "  :  ";
    line += target;
    if (identity)
    {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "  @%p", identity);
        line += buffer;
    }
    line.push_back('\n');
    emitEnvLine(std::move(line), impl_->envEntries);
}

void VmCapture::noteEnvironmentMemberRead(lua_State* state, void* table, const char* key, std::size_t len)
{
    if (!wantsEnvTableLog() || !key || len == 0)
        return;
    // Under --envdump-guest the SCRIPT'S OWN tables count too. Logging reads of
    // environment tables only made the table-state rule unsound rather than
    // conservative: a function reading a shared script table reported an EMPTY
    // read set, so nothing refused it and the mutation suite LEAKED 15 folds
    // that must not happen (`shared_table_read` folded on 8 different bases).
    if (!config_.envLogGuestCalls && !isEnvironmentTable(state, table))
        return;
    noteEnvironmentTableAccess(state, environmentTableName(table), key, len,
                               table);
}

void VmCapture::noteEnvironmentImportRead(lua_State* state, const char* owner, std::size_t ownerLen,
                                          const char* key, std::size_t len)
{
    if (!wantsEnvTableLog() || !owner || ownerLen == 0 || !key || len == 0)
        return;
    noteEnvironmentTableAccess(state, owner, key, len,
                               environmentTableByName(owner, ownerLen));
}

void VmCapture::noteEnvironmentGlobalMiss(lua_State* state, const char* name, std::size_t len)
{
    if (!wantsEnvGlobalLog() || !name || len == 0 || debuggerIsActing(state))
        return;
    if (isDebuggerEnvironmentName(name, len))
        return;
    if (config_.envLogMax > 0 && impl_->envEntries >= config_.envLogMax)
        return;

    // The break is independent of the file: "debug" mode writes nothing and
    // still has to stop the debugger.
    if (impl_->envLogBreak[2])
        roblox::debuggerBreakNow(state, std::string(name, len).c_str());
    if (!impl_->envLogToFile || !impl_->envOut.is_open())
    {
        ++impl_->envGlobalMisses;
        return;
    }

    std::string line = "?  GLOBAL MISS  ";
    bool sited = false;
    for (CallInfo* ci = state->ci; ci > state->base_ci && !sited; --ci)
    {
        if (!ttisfunction(ci->func))
            continue;
        Closure* frame = clvalue(ci->func);
        if (frame->isC || !frame->l.p)
            continue; // the __index closure itself has no line of its own
        appendEnvSite(line, frame->l.p, pcRel(ci->savedpc, frame->l.p));
        sited = true;
    }
    if (!sited)
        line += "?";
    line += "  :  ";
    line.append(name, len);
    line.push_back('\n');
    if (impl_->envLogToFile)
        emitEnvLine(std::move(line), impl_->envEntries);
    ++impl_->envGlobalMisses;
}

void VmCapture::configureEnvLog(int channel, bool enabled, std::uint64_t max, bool brk,
                                bool toFile)
{
    // --envdump opens the log up front; a run that only turns it on later has
    // to open it here, or every entry would be written to a closed stream.
    if (enabled && toFile && !impl_->envOut.is_open())
    {
        std::error_code directoryError;
        std::filesystem::create_directories(config_.directory, directoryError);
        impl_->envOut.open(config_.directory / "log.txt",
                           std::ios::binary | std::ios::trunc);
    }
    switch (channel)
    {
    case 1:
        config_.envLog = enabled;
        config_.envLogMax = max;
        break;
    case 2:
        config_.envLogGlobals = enabled;
        break;
    case 3:
        config_.envLogTables = enabled;
        break;
    default:
        return;
    }
    impl_->envLogBreak[channel] = brk;
    impl_->envLogToFile = toFile;

    // No handle exists unless something is actually being written. Turning
    // file logging off, or turning every channel off, closes it: with the file
    // silent the only consumer left is the debugger's break.
    const bool anyChannel =
        config_.envLog || config_.envLogGlobals || config_.envLogAllGlobals
        || config_.envLogTables;
    if ((!toFile || !anyChannel) && impl_->envOut.is_open())
    {
        impl_->envOut.flush();
        impl_->envOut.close();
    }
}

bool VmCapture::wantsEnvTableLog() const noexcept
{
    return config_.envLogTables;
}

void VmCapture::noteEnvironmentTableAccess(lua_State* state, const char* owner,
                                           const char* key, std::size_t len,
                                           const void* identity)
{
    if (!wantsEnvTableLog() || !key || len == 0 || debuggerIsActing(state))
        return;
    // Reads of xdebug.<anything> are the debugger surface, not the guest's.
    if (owner && isDebuggerEnvironmentName(owner, std::strlen(owner)))
        return;
    if (config_.envLogMax > 0 && impl_->envEntries >= config_.envLogMax)
        return;

    if (impl_->envLogBreak[3])
    {
        std::string label = owner ? std::string(owner) + '.' : std::string();
        label.append(key, len);
        roblox::debuggerBreakNow(state, label.c_str());
    }
    if (!impl_->envLogToFile || !impl_->envOut.is_open())
    {
        ++impl_->envTableAccesses;
        return;
    }

    std::string line = "?  TABLE ACCESS  ";
    bool sited = false;
    for (CallInfo* ci = state->ci; ci > state->base_ci && !sited; --ci)
    {
        if (!ttisfunction(ci->func))
            continue;
        Closure* frame = clvalue(ci->func);
        if (frame->isC || !frame->l.p)
            continue;
        appendEnvSite(line, frame->l.p, pcRel(ci->savedpc, frame->l.p));
        sited = true;
    }
    if (!sited)
        line += "?";
    line += "  :  ";
    if (owner)
    {
        line += owner;
        line += '.';
    }
    line.append(key, len);
    // The table's ADDRESS, not just its name. The purity analysis has to
    // decide "was a table this call read ever written?", and a name cannot
    // answer it: two distinct tables both reached as `x.field` log the same
    // text. Without this the analysis has to refuse every call that touches
    // a table, which folds nothing at all.
    if (identity)
    {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "  @%p", identity);
        line += buffer;
    }
    line.push_back(0x0a);
    if (impl_->envLogToFile)
        emitEnvLine(std::move(line), impl_->envEntries);
    ++impl_->envTableAccesses;
}

void VmCapture::noteEnvironmentError(lua_State* state, const char* message)
{
    if (!config_.envLogErrors || !wantsAnyEnvLog() || !impl_->envOut.is_open() || !message ||
        debuggerIsActing(state))
        return;

    // The same error can also reach onProtectedError when the raise happened to
    // be yieldable. Recording it once is what the reader wants.
    if (impl_->lastEnvError == message)
        return;
    impl_->lastEnvError = message;

    std::string line = "!  ERROR raised by the environment  ";
    bool sited = false;
    for (CallInfo* ci = state->ci; ci > state->base_ci && !sited; --ci)
    {
        if (!ttisfunction(ci->func))
            continue;
        Closure* frame = clvalue(ci->func);
        if (frame->isC || !frame->l.p)
            continue; // the raising C function has no line of its own
        appendEnvSite(line, frame->l.p, pcRel(ci->savedpc, frame->l.p));
        sited = true;
    }
    if (!sited)
        line += "?";
    line += "  :  ";
    line += envCanonicaliser().enabled ? canonicaliseLineNumbers(shortenPaths(message))
                                       : shortenPaths(message);
    // The operands come after the message so the first line still reads as one
    // grep-able summary; the detail is indented under it.
    appendEnvErrorOperands(line, state, true);
    line.push_back('\n');
    if (impl_->envLogToFile)
        emitEnvLine(std::move(line), impl_->envEntries);
    ++impl_->envErrors;
}

void VmCapture::writeEnvSummary(bool ok, std::string_view runError)
{
    if (!wantsAnyEnvLog() || !impl_->envOut.is_open())
        return;

    // The run is over, so nothing can precede what is still held: release it
    // all before the summary, or a call abandoned at the very end would be
    // dropped instead of merely late.
    drainEnvLines(true);

    // How the run itself ended. debugprotectederror only fires for errors under
    // pcall/xpcall, so without this an unprotected error -- the one that
    // actually stopped the run -- left no trace in the log at all.
    if (!ok)
    {
        std::string line = "!  RUN ENDED WITH AN ERROR  :  ";
        line += runError.empty() ? std::string("<no message>")
            : (envCanonicaliser().enabled ? canonicaliseLineNumbers(shortenPaths(runError))
                                          : shortenPaths(runError));
        line.push_back('\n');
        if (impl_->envLogToFile)
        impl_->envOut.write(line.data(), static_cast<std::streamsize>(line.size()));
    }

    // A trailing tally, so "how many times was this called" does not mean
    // counting lines in a file that can run to millions of them.
    std::vector<std::pair<std::string, std::uint64_t>> totals(
        impl_->envCounts.begin(), impl_->envCounts.end());
    std::sort(totals.begin(), totals.end(), [](const auto& a, const auto& b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
    });

    std::string out = "\n===== environment call totals =====\n";
    for (const auto& [name, count] : totals)
    {
        out += name;
        out += " x";
        out += std::to_string(count);
        out.push_back('\n');
    }
    out += "distinct functions called: " + std::to_string(totals.size()) + "\n";
    out += "calls logged: " + std::to_string(impl_->envEntries);
    if (config_.envLogMax > 0 && impl_->envEntries >= config_.envLogMax)
        out += " (limit reached; later calls were not logged)";
    out.push_back('\n');
    out += "protected-call errors logged: " + std::to_string(impl_->envErrors) + "\n";
    if (config_.envLogGlobals || config_.envLogAllGlobals)
    {
        out += "global misses logged: " + std::to_string(impl_->envGlobalMisses) + "\n";
    }
    if (config_.envLogAllGlobals)
    {
        out += "global reads logged: " + std::to_string(impl_->envGlobalReads) + "\n";
    }
    if (config_.envLogTables)
    {
        out += "table accesses logged: " + std::to_string(impl_->envTableAccesses) + "\n";
    }
    impl_->envOut.write(out.data(), static_cast<std::streamsize>(out.size()));
    impl_->envOut.flush();
}

bool VmCapture::wantsEnvLog() const noexcept
{
    return config_.envLog;
}

bool VmCapture::deadlineExpired() const noexcept
{
    if (config_.runSeconds <= 0.0)
        return false;
    return std::chrono::steady_clock::now() >= impl_->deadline;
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
    // Any channel writes to the log, not just call tracing: --envdump false
    // with a global mode asks for globals alone, and must still get a file.
    if (wantsAnyEnvLog() && !impl_->envOut.is_open())
    {
        impl_->envOut.open(config_.directory / "log.txt", std::ios::binary | std::ios::trunc);
        if (!impl_->envOut)
            diagnostics_.push_back("cannot write log.txt");
        else
            gEnvErrorsWanted = true;
    }
    vmCaptureLoadPath2DSubstitutions(config_.path2dSubstitute, diagnostics_);
    impl_->nextStringSweep = config_.stringSweepInterrupts;
    impl_->nextBufferSweep = config_.bufferSweepInterrupts;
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

    if (config_.sampleInterval > 0 && impl_->interrupts % config_.sampleInterval == 0)
        sample(state);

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

    if (config_.bufferSweepInterrupts > 0 && impl_->interrupts >= impl_->nextBufferSweep)
    {
        impl_->nextBufferSweep = impl_->interrupts + config_.bufferSweepInterrupts;
        sweepBuffers(state);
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

    // An error swallowed by pcall/xpcall is invisible from the script's own
    // output, which is exactly why a build uses one. Record it alongside the
    // calls so the trace shows what failed as well as what ran.
    // Error logging is its own switch: a dump that traces only globals still
    // records what a pcall swallowed, unless told not to.
    if (config_.envLogErrors && wantsAnyEnvLog() && impl_->envOut.is_open())
    {
        std::string line = "!  ERROR under protected call  ";
        bool sited = false;
        for (CallInfo* ci = state->ci; ci > state->base_ci && !sited; --ci)
        {
            if (!ttisfunction(ci->func))
                continue;
            Closure* frame = clvalue(ci->func);
            if (frame->isC || !frame->l.p)
                continue; // pcall itself is a C frame and has no line
            appendEnvSite(line, frame->l.p, pcRel(ci->savedpc, frame->l.p));
            sited = true;
        }
        if (!sited)
            line += "?";
        line += "  :  ";
        if (lua_type(state, -1) == LUA_TSTRING)
        {
            std::size_t size = 0;
            const char* data = lua_tolstring(state, -1, &size);
            std::string text = shortenPaths(std::string_view(data, size > 400 ? 400 : size));
            if (envCanonicaliser().enabled)
                text = canonicaliseLineNumbers(std::move(text));
            line += text;
        }
        else
        {
            // A non-string error object is what the handler receives, so record
            // its type rather than pretending there was a message.
            line += "<";
            line += lua_typename(state, lua_type(state, -1));
            line += ">";
        }
        // debugprotectederror fires at the raise, BEFORE the stack unwinds to
        // the pcall, so the raising C function is still state->ci and its
        // arguments are still live. That matters most here: the library probes
        // a build harvests go through luaL_argerror rather than the
        // environment's own raise, so this is the only place their identity is
        // recoverable -- and "missing argument #1" with no function named is
        // exactly the line a reader cannot act on.
        appendEnvErrorOperands(line, state, false);
        line.push_back('\n');
        if (impl_->envLogToFile)
        emitEnvLine(std::move(line), impl_->envEntries);
        ++impl_->envErrors;
    }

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

namespace
{

// One sweep's worth of buffer collection. Kept out of the visitor so the walk
// itself stays a plain filter.
struct BufferSweep
{
    std::ofstream* out = nullptr;
    std::unordered_set<std::uint64_t>* seen = nullptr;
    std::uint64_t limit = 0;
    std::uint64_t sweep = 0;
    std::uint64_t written = 0;
    std::string line;
};

bool bufferSweepVisitor(void* context, lua_Page*, GCObject* gco)
{
    if (gco->gch.tt != LUA_TBUFFER)
        return false;
    BufferSweep* s = static_cast<BufferSweep*>(context);
    Buffer* b = gco2buf(gco);
    if (b->len == 0)
        return false;

    // DEDUPLICATE ON CONTENT, not address. A long-lived buffer would otherwise be
    // re-emitted on every sweep, and addresses are reused after a collection so
    // they identify nothing. Hashing the bytes means each distinct STATE is
    // written once -- including the states a buffer passes through as it is
    // decrypted in place, which is the interesting part.
    std::uint64_t hash = 1469598103934665603ull;          // FNV-1a
    for (unsigned i = 0; i < b->len; ++i)
    {
        hash ^= static_cast<unsigned char>(b->data[i]);
        hash *= 1099511628211ull;
    }
    hash ^= static_cast<std::uint64_t>(b->len) * 1099511628211ull;
    if (!s->seen->insert(hash).second)
        return false;

    const std::uint64_t total = static_cast<std::uint64_t>(b->len);
    const std::uint64_t written = s->limit != 0 && total > s->limit ? s->limit : total;

    char address[32];
    std::snprintf(address, sizeof(address), "%p", static_cast<const void*>(b));

    static const char* digits = "0123456789abcdef";
    std::string& line = s->line;
    line.clear();
    line += "{\"sweep\":" + std::to_string(s->sweep);
    line += ",\"id\":";
    appendJsonString(line, address);
    line += ",\"len\":" + std::to_string(total);
    if (written < total)
        line += ",\"clipped\":" + std::to_string(written);
    line += ",\"b\":\"";
    line.reserve(line.size() + std::size_t(written) * 2 + 8);
    for (std::uint64_t i = 0; i < written; ++i)
    {
        const unsigned char c = static_cast<unsigned char>(b->data[i]);
        line.push_back(digits[c >> 4]);
        line.push_back(digits[c & 0xf]);
    }
    line += "\"}\n";
    s->out->write(line.data(), static_cast<std::streamsize>(line.size()));
    ++s->written;
    return false;
}

} // namespace

// A buffer that is decrypted, USED and DROPPED never reaches the end-of-run heap
// dump -- it is collected first. Luraph decrypts stages progressively and drops
// the earlier ones, so the end of the run is precisely the wrong moment to look.
// This is the same problem the string sweep solves, and it gets the same fix.
void VmCapture::sweepBuffers(lua_State* state)
{
    if (config_.bufferSweepInterrupts == 0 || !state)
        return;
    if (!impl_->buffersOut.is_open())
    {
        impl_->buffersOut.open(config_.directory / "buffers.jsonl",
                               std::ios::binary | std::ios::trunc);
        if (!impl_->buffersOut)
        {
            diagnostics_.push_back("cannot write buffers.jsonl");
            return;
        }
    }

    ++impl_->bufferSweeps;
    BufferSweep sweep;
    sweep.out = &impl_->buffersOut;
    sweep.seen = &impl_->bufferSeen;
    sweep.limit = config_.bufferLimit;
    sweep.sweep = impl_->bufferSweeps;
    sweep.line.reserve(1 << 16);
    luaM_visitgco(state, &sweep, &bufferSweepVisitor);
    impl_->bufferSweepRecords += sweep.written;
}

void VmCapture::reportBufferSweeps()
{
    if (config_.bufferSweepInterrupts == 0)
        return;
    diagnostics_.push_back("buffer sweeps: " + std::to_string(impl_->bufferSweeps)
        + ", " + std::to_string(impl_->bufferSweepRecords)
        + " distinct buffer states written to buffers.jsonl");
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
    std::uint64_t buffers = 0;
    std::uint64_t bufferBytes = 0;
    std::uint64_t bufferLimit = 0;   // 0 = unlimited
    std::uint64_t clipped = 0;
    // objects the walk could not read; see heapVisitor
    std::uint64_t faulted = 0;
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

// *** ONE UNREADABLE OBJECT MUST NOT COST THE WHOLE DUMP. ***
//
// A guest stopped by a deadline can leave a table in a state this walk cannot
// safely read. Reported from the field with a deterministic repro
// (147/luraph-14.7-4.lua): the walk reaches the same object every time and
// faults, at any --run-seconds, and the process dies with SIGSEGV -- losing not
// just that object but the 118 records already found, because the stream was
// never flushed.
//
// The object always has the same shape: an empty array part and lsizenode 17,
// i.e. a 131,072-node hash part, sitting immediately after a 131,072-element
// array table. That is what a table being GROWN looks like, which points at the
// deadline unwinding out of the middle of luaH_resize and leaving lsizenode and
// node disagreeing -- but *** THAT IS A HYPOTHESIS, NOT A ROOT CAUSE. *** It
// has not been proved, and this guard does not depend on it being right: if the
// node array cannot be read, no bound computed from the table's own fields can
// be trusted either.
//
// So the walk keeps whatever it can read and says what it could not, which is
// strictly better than the alternative on offer -- and every record is flushed
// as it is produced, so a fault can never discard work already done.
bool heapVisitorBody(HeapWalk* walk, GCObject* gco);

bool heapVisitor(void* context, lua_Page*, GCObject* gco)
{
    HeapWalk* walk = static_cast<HeapWalk*>(context);
#if defined(_MSC_VER)
    __try
    {
        return heapVisitorBody(walk, gco);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ++walk->faulted;
        return false;
    }
#else
    return heapVisitorBody(walk, gco);
#endif
}

bool heapVisitorBody(HeapWalk* walk, GCObject* gco)
{

    // BUFFERS ARE DUMPED DIRECTLY, not only where a table happens to reach them.
    //
    // appendTValue already serialises a buffer, so a buffer stored IN a table came
    // out here before. That is not where an obfuscated sample keeps one: Luraph
    // v15 holds its decrypted stage in an upvalue of the VM closure, so it is
    // reachable from no table at all and the heap dump was silent about the single
    // most interesting object in the process.
    //
    // luaM_visitgco already walks every GC object, buffers included, so emitting
    // them costs one branch. The point is a SAME-RUN snapshot: pairing a string
    // trace against the buffers live at the same instant is what gives string
    // recovery a real denominator instead of a count of what was noticed.
    if (gco->gch.tt == LUA_TBUFFER)
    {
        Buffer* b = gco2buf(gco);
        if (b->len == 0)
            return false;

        char address[32];
        std::snprintf(address, sizeof(address), "%p", static_cast<const void*>(b));

        // Hex DOUBLES the payload, and a protected sample holds several large
        // buffers at once, so --capture-buffer-limit can bound what is written.
        // "len" stays the TRUE length and a clipped record says so, because a
        // silently short buffer would read as a complete one.
        const std::uint64_t total = static_cast<std::uint64_t>(b->len);
        const std::uint64_t written =
            walk->bufferLimit != 0 && total > walk->bufferLimit ? walk->bufferLimit : total;

        static const char* digits = "0123456789abcdef";
        std::string& line = walk->line;
        line.clear();
        line += "{\"id\":";
        appendJsonString(line, address);
        line += ",\"kind\":\"buffer\",\"len\":";
        line += std::to_string(total);
        if (written < total)
        {
            line += ",\"clipped\":";
            line += std::to_string(written);
            ++walk->clipped;
        }
        line += ",\"b\":\"";
        line.reserve(line.size() + std::size_t(written) * 2 + 8);
        for (std::uint64_t i = 0; i < written; ++i)
        {
            const unsigned char c = static_cast<unsigned char>(b->data[i]);
            line.push_back(digits[c >> 4]);
            line.push_back(digits[c & 0xf]);
        }
        line += "\"}\n";
        walk->out->write(line.data(), static_cast<std::streamsize>(line.size()));
        walk->out->flush();
        ++walk->buffers;
        walk->bufferBytes += static_cast<std::uint64_t>(b->len);
        return false;
    }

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
    walk->out->flush();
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
    walk.bufferLimit = config_.bufferLimit;
    walk.line.reserve(1 << 16);
    luaM_visitgco(state, &walk, &heapVisitor);
    impl_->heapTables = walk.tables;
    impl_->heapBuffers = walk.buffers;
    impl_->heapBufferBytes = walk.bufferBytes;
    std::string note = "heap: " + std::to_string(walk.tables) + " tables, "
        + std::to_string(walk.buffers) + " buffers, "
        + std::to_string(walk.bufferBytes) + " buffer bytes";
    if (walk.clipped != 0)
        note += " (" + std::to_string(walk.clipped)
             + " clipped by --capture-buffer-limit)";
    // A short dump must never look like a complete one. The diagnostics list
    // only reaches an optional status file, so this also goes to stderr: a
    // heap.jsonl that is quietly missing objects is worse than one that says
    // so, and the caller has no other way to tell.
    if (walk.faulted != 0)
    {
        note += " -- " + std::to_string(walk.faulted)
             + " object(s) could not be read and were SKIPPED; heap.jsonl is"
               " incomplete";
        std::fprintf(stderr,
                     "capture: %llu heap object(s) could not be read and were"
                     " skipped; heap.jsonl is INCOMPLETE\n",
                     static_cast<unsigned long long>(walk.faulted));
    }
    diagnostics_.push_back(note);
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

namespace
{
// Shallow encoding: a sample is about (pc -> register value) facts, so scalars
// are written inline and anything reference-shaped becomes its address. Deep
// encoding here would cost more than the sampling it is meant to make cheap,
// and the address is the join key that lets two samples be correlated.
void appendSampleValue(std::string& out, const TValue* v, int stringLimit)
{
    switch (ttype(v))
    {
    case LUA_TNIL:
        out += "null";
        return;
    case LUA_TBOOLEAN:
        out += ttisboolean(v) && bvalue(v) ? "true" : "false";
        return;
    case LUA_TNUMBER:
    {
        char text[40];
        const double n = nvalue(v);
        // NaN and the infinities have NO JSON spelling, and "%.17g" renders them
        // as -nan(ind) / inf, which is not parseable -- one such register turns
        // the whole record into garbage for every consumer of samples.jsonl.
        // Measured on a real sample: 284 of ~5,000 records were unparseable.
        // Tagged the same way the deep encoder's appendNumber already does it,
        // so both files spell them alike. The integer test below must come AFTER
        // this: casting a NaN or an infinity to long long is undefined.
        if (n != n)
        {
            out += "{\"$n\":\"nan\"}";
            return;
        }
        if (n == std::numeric_limits<double>::infinity())
        {
            out += "{\"$n\":\"inf\"}";
            return;
        }
        if (n == -std::numeric_limits<double>::infinity())
        {
            out += "{\"$n\":\"-inf\"}";
            return;
        }
        if (n == static_cast<double>(static_cast<long long>(n)))
            std::snprintf(text, sizeof(text), "%lld", static_cast<long long>(n));
        else
            std::snprintf(text, sizeof(text), "%.17g", n);
        out += text;
        return;
    }
    case LUA_TSTRING:
    {
        const TString* text = tsvalue(v);
        const int length = static_cast<int>(text->len) < stringLimit
            ? static_cast<int>(text->len)
            : stringLimit;
        out += "{\"s\":";
        appendJsonString(out, std::string_view(getstr(text), static_cast<std::size_t>(length)));
        if (static_cast<int>(text->len) > length)
            out += ",\"cut\":true";
        out += "}";
        return;
    }
    default:
    {
        char address[32];
        const void* pointer = iscollectable(v) ? static_cast<const void*>(gcvalue(v)) : nullptr;
        std::snprintf(address, sizeof(address), "%p", pointer);
        out += "{\"o\":";
        appendJsonString(out, address);
        out += ",\"tt\":" + std::to_string(ttype(v)) + "}";
        return;
    }
    }
}
} // namespace

void VmCapture::sample(lua_State* state)
{
    if (config_.sampleInterval == 0 || !state)
        return;

    if (!impl_->samplesOut.is_open())
    {
        impl_->samplesOut.open(config_.directory / "samples.jsonl",
                               std::ios::binary | std::ios::trunc);
        if (!impl_->samplesOut)
        {
            diagnostics_.push_back("cannot write samples.jsonl");
            config_.sampleInterval = 0; // do not retry on every interrupt
            return;
        }
    }

    std::string& line = impl_->sampleLine;
    line.clear();
    line += "{\"n\":" + std::to_string(impl_->samplesWritten);
    line += ",\"i\":" + std::to_string(impl_->interrupts);
    line += ",\"d\":" +
        std::to_string(static_cast<long long>(state->ci - state->base_ci));
    line += ",\"f\":[";

    int written = 0;
    for (CallInfo* ci = state->ci; ci > state->base_ci && written < config_.sampleFrames; --ci)
    {
        if (!ttisfunction(ci->func))
            continue;
        Closure* cl = clvalue(ci->func);
        if (cl->isC)
            continue; // no registers to report

        if (written > 0)
            line.push_back(',');
        ++written;

        Proto* proto = cl->l.p;
        // pcRel, not a raw subtraction. The interrupt hook is entered with
        // savedpc already advanced past the executing instruction (see
        // VM_INTERRUPT), and an outer frame's savedpc is a return address
        // pointing after its call. pcRel backs both off by one, which is the
        // same index luaG_getline resolves a line from -- so `pc` names the
        // instruction whose registers are being reported, not the next one.
        const int pc = proto && ci->savedpc ? pcRel(ci->savedpc, proto) : -1;

        char address[32];
        std::snprintf(address, sizeof(address), "%p", static_cast<void*>(proto));
        line += "{\"pc\":" + std::to_string(pc);
        if (proto && proto->lineinfo)
            line += ",\"line\":" + std::to_string(luaG_getline(proto, pc));
        line += ",\"proto\":";
        appendJsonString(line, address);
        std::snprintf(address, sizeof(address), "%p", static_cast<void*>(cl));
        line += ",\"fn\":";
        appendJsonString(line, address);
        if (proto && proto->debugname)
        {
            line += ",\"name\":";
            appendJsonString(line, getstr(proto->debugname));
        }

        line += ",\"r\":[";
        const int registers = static_cast<int>(ci->top - ci->base);
        for (int index = 0; index < registers; ++index)
        {
            if (index > 0)
                line.push_back(',');
            appendSampleValue(line, ci->base + index, config_.sampleStringLimit);
        }
        line += "]";

        // Upvalues, in the same value format as the registers above. An
        // interpreter written as a closure keeps its state here rather than in a
        // register -- a Luraph VM holds the GUEST program counter in an upvalue
        // and does SETUPVAL/GETUPVAL on it every dispatch -- so registers alone
        // cannot say where such a program is executing. Indexed as U0..Un to
        // match the disassembly's numbering.
        if (cl->nupvalues > 0)
        {
            line += ",\"u\":[";
            for (int index = 0; index < cl->nupvalues; ++index)
            {
                if (index > 0)
                    line.push_back(',');
                // An upvalue whose enclosing scope is still live is OPEN: the slot
                // holds a UPVAL object pointing at the stack, not the value. Report
                // what it points AT, or every upvalue of a running closure comes
                // out as an opaque {"tt":16} pointer -- which is precisely the
                // case this is for, since a VM's pc upvalue is open the whole time
                // its interpreter is on the stack. Same deref the deep encoder does.
                const TValue* slot = &cl->l.uprefs[index];
                if (ttisupval(slot))
                    slot = upvalue(slot)->v;
                appendSampleValue(line, slot, config_.sampleStringLimit);
            }
            line += "]";
        }

        // Active local names, so a register can be read back as the variable it
        // holds rather than a bare slot number.
        if (proto && proto->sizelocvars > 0)
        {
            line += ",\"l\":{";
            bool firstLocal = true;
            for (int slot = 0; slot < proto->sizelocvars; ++slot)
            {
                const LocVar& variable = proto->locvars[slot];
                if (!variable.varname)
                    continue;
                if (pc < variable.startpc || pc >= variable.endpc)
                    continue; // not in scope at this pc
                if (!firstLocal)
                    line.push_back(',');
                firstLocal = false;
                appendJsonString(line, getstr(variable.varname));
                line += ":" + std::to_string(static_cast<int>(variable.reg));
            }
            line += "}";
        }
        line += "}";
    }

    line += "]}\n";
    impl_->samplesOut.write(line.data(), static_cast<std::streamsize>(line.size()));
    ++impl_->samplesWritten;

    // These runs are long and are often stopped by a deadline or by hand.
    // Flushing periodically bounds what a hard stop can lose, without paying
    // for a flush on every sample.
    if (impl_->samplesWritten % 256 == 0)
        impl_->samplesOut.flush();
}

void VmCapture::dumpFrames(lua_State* state, std::string_view reason)
{
    dumpFramesWithPending(state, reason, {});
}

void VmCapture::dumpFramesWithPending(lua_State* state, std::string_view reason,
                                      const std::vector<PendingThreadInfo>& pending)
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

    ds.out += "]";

    // The scheduler's still-parked coroutines. This is where the live state is
    // when a run ends on a deadline: the script's own thread has usually
    // returned (so "frames" above is empty), and what kept the process alive is
    // one of these -- a task.wait sleeper, a task.delay callback, or a thread in
    // signal:Wait() for an event that cannot arrive offline. Each entry says WHY
    // it is still queued as well as where it is parked, because the count alone
    // cannot tell a sleeper from a signal waiter.
    if (!pending.empty())
    {
        ds.out += ",\"pending\":[";
        bool firstPending = true;
        for (const PendingThreadInfo& info : pending)
        {
            if (!info.thread)
                continue;
            if (!firstPending)
                ds.out.push_back(',');
            firstPending = false;
            ds.out += "{\"reason\":";
            appendJsonString(ds.out, info.reason);
            if (std::string_view(info.reason) == "timer")
            {
                ds.out += ",\"resumeAt\":";
                appendNumber(ds.out, info.resumeAt);
                ds.out += ",\"waitStarted\":";
                appendNumber(ds.out, info.waitStarted);
            }
            else if (std::string_view(info.reason) == "signal")
            {
                ds.out += ",\"signal\":";
                appendJsonString(ds.out, info.signalKey);
            }
            ds.out += ",\"frames\":[";
            bool firstParked = true;
            for (CallInfo* ci = info.thread->ci; ci > info.thread->base_ci; --ci)
            {
                if (!ttisfunction(ci->func))
                    continue;
                Closure* cl = clvalue(ci->func);
                if (!firstParked)
                    ds.out.push_back(',');
                firstParked = false;

                int pc = -1;
                if (!cl->isC && cl->l.p && ci->savedpc)
                    pc = static_cast<int>(ci->savedpc - cl->l.p->code);

                ds.out += "{\"pc\":" + std::to_string(pc);
                ds.out += ",\"f\":";
                encodeDeepClosure(info.thread, ds, cl, 0);
                ds.out += ",\"r\":[";
                if (!cl->isC)
                {
                    const int registers = static_cast<int>(ci->top - ci->base);
                    for (int i = 0; i < registers; ++i)
                    {
                        if (i > 0)
                            ds.out.push_back(',');
                        encodeDeep(info.thread, ds, ci->base + i, 1);
                    }
                }
                ds.out += "]}";
                if (ds.nodes >= ds.nodeLimit)
                {
                    ds.truncated = true;
                    break;
                }
            }
            ds.out += "]}";
            if (ds.nodes >= ds.nodeLimit)
            {
                ds.truncated = true;
                break;
            }
        }
        ds.out += "]";
    }

    ds.out += ",\"truncated\":";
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
    writeEnvSummary(ok, error);
    // *** THE BRACES WERE MISSING. *** sweepBuffers and reportBufferSweeps read
    // as part of the `config_.strings && state` branch and are not -- they ran
    // unconditionally, including with a NULL state, which is reachable now that
    // the scheduler exits close the capture. The buffer sweep is wanted whenever
    // buffers are being captured, not when strings are.
    if (config_.strings && state)
        sweepStrings(state);
    if (state)
    {
        // one last sweep, so a buffer alive at the end is in buffers.jsonl too
        sweepBuffers(state);
        reportBufferSweeps();
    }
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
        json += ",\n  \"heap_buffers\": " + std::to_string(impl_->heapBuffers);
        json += ",\n  \"heap_buffer_bytes\": " + std::to_string(impl_->heapBufferBytes);
        json += ",\n  \"buffer_sweeps\": " + std::to_string(impl_->bufferSweeps);
        json += ",\n  \"buffer_sweep_records\": " + std::to_string(impl_->bufferSweepRecords);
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


bool vmCaptureConfigureEnvLog(lua_State* state, int channel, bool enabled,
                              std::uint64_t max, bool brk, bool toFile)
{
    VmCapture* capture = captureFromState(state);
    if (!capture || channel < 1 || channel > 3)
        return false;
    capture->configureEnvLog(channel, enabled, max, brk, toFile);
    return true;
}
