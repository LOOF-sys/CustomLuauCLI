#include "SymbolicEngine.hpp"
#include "CustomLuauHost.h"

#include "Ast.hpp"
#include "AstPasses.hpp"
#include "BufferStore.hpp"
#include "HostCollector.hpp"
#include "LuauAssemblyFormatter.hpp"
#include "ProcessMemory.hpp"
#include "RobloxDebugger.hpp"
#include "ExecutorEnvironment.hpp"

#include "lua.h"
#include "lualib.h"

#include "lapi.h"
#include "ldebug.h"
#include "ldo.h"
#include "lfunc.h"
#include "lgc.h"
#include "lmem.h"
#include "lobject.h"
#include "lstate.h"
#include "lstring.h"
#include "ltable.h"
#include "ltm.h"
#include "lvm.h"

#include "Luau/Bytecode.h"
#include "Luau/BytecodeUtils.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <deque>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#include <process.h>
#include <share.h>
#else
#include <unistd.h>
#endif

namespace roblox::symbolic
{
namespace
{
// ============================================================== the node graph
//
// Every instruction that computes something from a transparently-symbolized
// value (a T-sym) becomes a Node; the register, table slot or upvalue it writes
// is shadowed with the node's id. A node's operands name the nodes that fed it,
// so the graph IS the register history the concretization walk follows: from
// a vreg write or a call back to the vreg reads that started the chain.

using SymId = std::uint32_t;

enum class Kind : std::uint8_t
{
    VRead,  // a read of the virtual context: the origin of a T-sym
    VWrite, // a write to the virtual context: always a concrete event
    Op,     // arithmetic, comparison helpers, concat, unary
    Load,   // index of a table that is not virtual context
    Store,  // store into a table that is not virtual context
    Call,   // a call: concrete whenever any T-sym reaches it
    Jcc,    // a conditional jump whose condition is a T-sym
    Return, // a return carrying T-syms
    Origin, // symbolic.symbolize() on an instruction
    Move,   // MOVE / GETUPVAL / GETVARARGS: the value is passed through
    History, // a register write no T-sym reached: what C-sym follows past a concrete operand
    VJump,  // symbolic.vip: a write to the VIP its callback explored with another value
};

const char* kindName(Kind kind)
{
    switch (kind)
    {
    case Kind::VRead: return "vread";
    case Kind::VWrite: return "vwrite";
    case Kind::Op: return "op";
    case Kind::Load: return "load";
    case Kind::Store: return "store";
    case Kind::Call: return "call";
    case Kind::Jcc: return "jcc";
    case Kind::Return: return "return";
    case Kind::Origin: return "origin";
    case Kind::Move: return "move";
    case Kind::History: return "history";
    case Kind::VJump: return "vjump";
    }
    return "?";
}

constexpr std::uint8_t kSpeculative = 1;  // produced on a symbolic.jcc path
constexpr std::uint8_t kPlumbing = 2;     // unpack/select/rawget...: the VM moving vregs
constexpr std::uint8_t kSkipped = 4;      // an impure call a speculative path did not perform
constexpr std::uint8_t kHostStore = 8;    // a store a C __newindex receives: the call rule
constexpr std::uint8_t kReal = 16;        // an instruction run in real mode (symbolic.vmexit)
// a store or load whose only T-sym input is the value it moves: the value
// moved as it is, which keeps its T-symbol's limits (TsymState)
constexpr std::uint8_t kMoved = 32;
// walked by a C-sym walk and used up, but kept from the output by a poison
constexpr std::uint8_t kVoided = 128;
// A write's mark (Node::poison): 0 none; 1-3 symbolic.history_void's mode
// 0-2, plus one; kForget symbolic.history_forget (see
// Engine::concretizePoisoned).
constexpr std::uint8_t kForget = 4;

// One input of a node. `sym` is the node that produced it; when there is none
// the operand was concrete and `text` is its rendered value.
struct Operand
{
    SymId sym = 0;
    // Which result of `sym` (a call's second return is part 1).
    std::uint16_t part = 0;
    std::string text;
    // A concrete operand is rendered only if a node is actually made from it
    // -- almost no instruction makes one, and rendering every operand of every
    // instruction was most of the engine's cost.
    bool lazy = false;
    TValue value{};
    // Where the value came from when it is not a T-sym: the node that last
    // wrote the register (or vararg, or upvalue) it was read from -- what C-sym
    // follows past a concrete operand. reg/version name that state, R5[2]
    // (version -1: the register was not written by tracked code in this
    // activation).
    SymId hist = 0;
    std::uint16_t histPart = 0;
    std::int16_t reg = -1;
    std::int32_t version = -1;
    std::uint64_t regFrame = 0;
    // 1: an object slot read -- T1[12], `object` naming the table or buffer,
    // `hist` the write its value came from and `version` that write's index.
    std::uint8_t role = 0;
    std::uint32_t object = 0;
    // The input when its entry is on disk: where (segment, offset), its seq,
    // and whether it was a T-sym input.
    std::uint64_t spilled = 0;
    std::uint64_t spilledSeq = 0;
    bool spilledSym = false;
};

struct Node
{
    std::uint64_t seq = 0;
    std::uint32_t mark = 0;
    bool live = false;
    bool concrete = false;
    // References to this entry: from later entries, from register and slot
    // states. Saturates at 255 (then only the backup trace frees it).
    std::uint8_t refs = 0;
    bool queued = false;
    std::uint32_t tmark = 0;
    std::uint32_t rootMark = 0;
    Kind kind = Kind::Op;
    std::uint8_t flags = 0;
    std::uint8_t branch = 0; // 1 = reached by the jump, 2 = by falling through
    // the write's history_void / history_forget mark (kForget), 0 none
    std::uint8_t poison = 0;
    std::uint8_t opcode = 0;
    std::uint32_t insn = 0;
    std::uint32_t aux = 0;
    const Proto* proto = nullptr;
    int pc = -1;
    // the instruction's own address (proto->code + pc), taken while it ran
    std::uint64_t address = 0;
    int line = -1;
    const lua_State* thread = nullptr;
    int depth = 0;
    std::uint64_t frame = 0;
    const void* closure = nullptr;
    bool hasVpc = false;
    double vpc = 0;
    const void* vfunc = nullptr;
    std::uint64_t vframe = 0;
    std::uint64_t jcc = 0;
    std::uint64_t jccFirst = 0;
    int jccPc = -1;
    int scopePc = -1;
    int jccDepth = -1;
    std::uint64_t jccFrame = 0;
    std::uint64_t exploration = 0;
    std::vector<Operand> operands;
    std::string label;
    std::string value;
    int container = -1;
    int taken = -1;
    int target = -1;
    int fallthrough = -1;
    std::uint64_t calleeFrame = 0;
    std::uint32_t history = 0;
    // For a call: how many operands after the callee are arguments. A
    // transparent Lua call appends its callee's returns after them.
    int argCount = -1;
    // The register this node wrote and which write of it this was, within
    // one activation: its index in that register's history (R3[2]).
    std::int16_t dest = -1;
    std::int32_t destVersion = -1;
    std::uint64_t destFrame = 0;
    // The table or buffer slot this node wrote -- T3[13], B4[96] -- and its
    // index in that slot's history. The key is kept as a number (an array
    // index, a buffer's bit offset) or, rendered while it was alive, as text.
    std::uint32_t object = 0;
    std::int32_t objectVersion = -1;
    // 0 none, 1 a number (slotNumber), 2 rendered text (slot), 3 a string key
    // as it is (slot), 4 a boolean (slotNumber 0 or 1). A vread's or vwrite's
    // own key is kept the same way, as the value it was where it can be.
    std::uint8_t slotKind = 0;
    double slotNumber = 0;
    std::string slot;
};

// *** HISTORY GIVES ITS FREE SLOTS BACK. *** (owner, 2026-10-12: history is
// 1.5 GB in memory -- not 1.5 GB plus every slot it ever had.) Each entry is
// a heap block of its own, reached by its id. A free slot keeps its block for
// the next entry while history is within its budget; past it the block is
// given back, and the id names `dead` (an entry that is not live) until it is
// used again. A block is never moved: a Node& stays good until its slot is
// given back, which happens only in a collection.
class NodePool
{
public:
    NodePool() = default;
    NodePool(const NodePool&) = delete;
    NodePool& operator=(const NodePool&) = delete;
    ~NodePool()
    {
        for (Node* n : slots_)
            if (n != &dead_)
                delete n;
    }

    Node& operator[](std::size_t id) { return *slots_[id]; }
    const Node& operator[](std::size_t id) const { return *slots_[id]; }
    std::size_t size() const { return slots_.size(); }
    bool empty() const { return slots_.empty(); }
    void emplace_back()
    {
        std::unique_ptr<Node> n(new Node());
        slots_.push_back(n.get());
        n.release();
    }
    // whether slot `id` has its block
    bool held(std::size_t id) const { return slots_[id] != &dead_; }
    void giveBack(std::size_t id)
    {
        if (held(id))
        {
            delete slots_[id];
            slots_[id] = &dead_;
        }
    }
    // slot `id`'s block again, a new entry's
    void take(std::size_t id)
    {
        if (!held(id))
            slots_[id] = new Node();
    }
    std::uint64_t pointerBytes() const { return slots_.capacity() * sizeof(Node*); }

private:
    std::vector<Node*> slots_;
    Node dead_;
};

// What symbolic.symbolized() hands out: a C-symbolic entry, the instruction's
// bytes and its symbol information (what the output stores, see writeEntry),
// with what is derived from them filled in when it is read.
struct Entry
{
    std::uint64_t seq = 0;
    Kind kind = Kind::Op;
    std::uint8_t flags = 0;
    // the instruction as it ran: its word, and its aux word when it has one
    std::uint32_t insn = 0;
    std::uint32_t aux = 0;
    // where it ran
    const Proto* proto = nullptr;
    int pc = -1;
    std::uint64_t address = 0;
    int line = -1;
    std::uint64_t frame = 0;
    bool hasVpc = false;
    double vpc = 0;
    const void* vfunc = nullptr;
    std::uint64_t vframe = 0;
    std::uint64_t exploration = 0;
    // the output table it is in: its thread's number (ThreadState::outputThread)
    std::uint32_t thread = 0;
    std::vector<std::pair<std::uint64_t, std::string>> operands;
    std::vector<std::uint16_t> parts;
    std::string label;
    std::string value;
    int container = -1;
    int taken = -1;
    std::uint64_t calleeFrame = 0;
    int argCount = -1;
    std::int16_t dest = -1;
    std::int32_t destVersion = -1;
    std::uint64_t destFrame = 0;
    std::uint32_t object = 0;
    std::int32_t objectVersion = -1;
    std::string slot;
    // A vread's or vwrite's key: Node::slotKind's 1, 3 or 4, else 0.
    std::uint8_t keyKind = 0;
    double keyNumber = 0;
    std::string keyText;
    // Per operand: the history entry it came from when it was not a T-sym
    // (seq 0: a T-sym, or a value with no history) and the register state.
    struct HistRef
    {
        std::uint64_t seq = 0;
        std::int16_t reg = -1;
        std::int32_t version = -1;
        std::uint8_t role = 0;
    };
    std::vector<HistRef> hist;
    // the C-symbolic event itself: the entry its walk started from
    bool root = false;
    // a jcc the jcc callback inverted ("!"): the run took the other side
    bool inverted = false;

    // Derived when the entry is read (Engine::finishEntry), never stored:
    // the opcode and a jump's targets from the bytes, the container's owner,
    // and the disassembly text.
    std::uint8_t opcode = 0;
    int target = -1;
    int fallthrough = -1;
    const void* owner = nullptr;
    std::string text;
};

// ================================================================== shadows

struct Shadow
{
    SymId sym = 0;
    std::uint16_t part = 0;
    // The value the slot held when the shadow was written. A slot whose value
    // no longer matches was overwritten by something the engine did not see --
    // a C function, an error unwind, a debugger edit -- and is concrete again.
    TValue value{};
    // The slot's history: the node that last wrote it, T-sym or not; which
    // write of the slot that was in its activation; the activation; and the
    // commit that wrote it (one instruction's writes count once).
    SymId hist = 0;
    std::uint16_t histPart = 0;
    std::int32_t version = -1;
    std::uint64_t frame = 0;
    std::uint64_t stamp = 0;
};

// The history of a closed upvalue, or of a value a closure captured.
struct UpHist
{
    SymId hist = 0;
    std::uint16_t part = 0;
    std::uint64_t order = 0;
    TValue value{};
};

bool sameValue(const TValue* a, const TValue* b)
{
    if (a->tt != b->tt)
        return false;
    switch (a->tt)
    {
    case LUA_TNIL:
        return true;
    case LUA_TBOOLEAN:
        return (a->value.b != 0) == (b->value.b != 0);
    case LUA_TNUMBER:
        return std::memcmp(&a->value.n, &b->value.n, sizeof(double)) == 0;
    case LUA_TINTEGER:
        return a->value.l == b->value.l;
    case LUA_TLIGHTUSERDATA:
        return a->value.p == b->value.p && a->extra[0] == b->extra[0];
    case LUA_TVECTOR:
        return std::memcmp(&a->value, &b->value, sizeof(Value)) == 0
            && std::memcmp(a->extra, b->extra, sizeof(a->extra)) == 0;
    default:
        return iscollectable(a) && a->value.gc == b->value.gc;
    }
}

// A table slot, an upvalue, or a captured value, as a hashable key.
struct HeapKey
{
    const void* obj = nullptr;
    std::uint64_t bits = 0;
    std::uint8_t tag = 0; // 1 number 2 gc 3 boolean 4 lightuserdata 5 integer 10 UpVal* 11 captured TValue*

    bool operator==(const HeapKey& other) const
    {
        return obj == other.obj && bits == other.bits && tag == other.tag;
    }
};

struct HeapKeyHash
{
    std::size_t operator()(const HeapKey& key) const
    {
        std::size_t h = std::hash<const void*>()(key.obj);
        h ^= std::hash<std::uint64_t>()(key.bits) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        return h ^ key.tag;
    }
};

bool makeKey(const void* object, const TValue* key, HeapKey& out)
{
    out.obj = object;
    switch (key->tt)
    {
    case LUA_TNUMBER:
    {
        double n = key->value.n;
        if (n != n)
            return false;
        if (n == 0)
            n = 0; // -0 and 0 are the same key
        std::memcpy(&out.bits, &n, sizeof(n));
        out.tag = 1;
        return true;
    }
    case LUA_TINTEGER:
        out.bits = static_cast<std::uint64_t>(key->value.l);
        out.tag = 5;
        return true;
    case LUA_TBOOLEAN:
        out.bits = key->value.b ? 1 : 0;
        out.tag = 3;
        return true;
    case LUA_TLIGHTUSERDATA:
        out.bits = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(key->value.p))
            ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(key->extra[0])) << 48);
        out.tag = 4;
        return true;
    default:
        if (iscollectable(key))
        {
            out.bits = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(key->value.gc));
            out.tag = 2;
            return true;
        }
        return false;
    }
}

struct HeapShadow
{
    Shadow s;
    TValue key{};
    // the thread whose instruction made it T-sym (ThreadState::ordinal): its
    // T-sym cache, which symbolic.tsym_reset clears
    std::uint32_t writer = 0;
};

// ================================================================ rendering

std::string renderNumber(double n)
{
    if (n != n)
        return "0/0";
    if (std::isinf(n))
        return n > 0 ? "math.huge" : "-math.huge";
    char buffer[64];
    if (n == std::floor(n) && std::fabs(n) < 1e15)
    {
        std::snprintf(buffer, sizeof(buffer), "%.0f", n);
        return buffer;
    }
    for (int precision = 15; precision <= 17; ++precision)
    {
        std::snprintf(buffer, sizeof(buffer), "%.*g", precision, n);
        if (std::strtod(buffer, nullptr) == n)
            break;
    }
    return buffer;
}

// options({ rendermax = n }): how much of a string a rendered value keeps.
// Every output entry keeps its operands' renderings, and a non-printable byte
// renders as four characters: a program that grinds through binary strings
// (a decoder, a decompressor) fills memory with them long before maxoutput.
std::size_t gQuoteLimit = 4000;

std::string quote(const char* data, std::size_t length, std::size_t limit = gQuoteLimit)
{
    std::string out = "\"";
    const std::size_t shown = std::min(length, limit);
    for (std::size_t i = 0; i < shown; ++i)
    {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        switch (c)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 32 || c >= 127)
            {
                char escape[8];
                std::snprintf(escape, sizeof(escape), "\\%u", static_cast<unsigned>(c));
                out += escape;
            }
            else
            {
                out += static_cast<char>(c);
            }
        }
    }
    out += "\"";
    if (length > limit)
        out += "..";
    return out;
}

std::string address(const void* pointer)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%016llX",
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(pointer)));
    return buffer;
}

std::string renderValue(const TValue* v)
{
    switch (v->tt)
    {
    case LUA_TNIL:
        return "nil";
    case LUA_TBOOLEAN:
        return v->value.b ? "true" : "false";
    case LUA_TNUMBER:
        return renderNumber(v->value.n);
    case LUA_TINTEGER:
    {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(v->value.l));
        return buffer;
    }
    case LUA_TVECTOR:
        return "vector(...)";
    case LUA_TLIGHTUSERDATA:
        return "lightuserdata:" + address(v->value.p);
    case LUA_TSTRING:
    {
        const TString* ts = tsvalue(v);
        return quote(getstr(ts), ts->len);
    }
    case LUA_TTABLE:
        return "table:" + address(v->value.gc);
    case LUA_TFUNCTION:
    {
        const Closure* cl = clvalue(v);
        const char* name = cl->isC ? cl->c.debugname
                                   : (cl->l.p && cl->l.p->debugname ? getstr(cl->l.p->debugname) : nullptr);
        std::string out = cl->isC ? "builtin:" : "function:";
        out += name && *name ? name : "anonymous";
        return out + "@" + address(cl);
    }
    case LUA_TUSERDATA:
        return "userdata:" + address(v->value.gc);
    case LUA_TBUFFER:
        return "buffer:" + address(v->value.gc);
    case LUA_TTHREAD:
        return "thread:" + address(v->value.gc);
    default:
        return "value";
    }
}

// The key part of a vreg label: [3], .name or ["odd key"].
std::string renderKey(const TValue* key)
{
    if (key->tt == LUA_TSTRING)
    {
        const TString* ts = tsvalue(key);
        const char* text = getstr(ts);
        bool identifier = ts->len > 0 && (std::isalpha(static_cast<unsigned char>(text[0])) || text[0] == '_');
        for (unsigned i = 0; identifier && i < ts->len; ++i)
            identifier = std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '_';
        if (identifier)
            return std::string(".") + std::string(text, ts->len);
    }
    return "[" + renderValue(key) + "]";
}

const char* opcodeName(int opcode)
{
    static const char* const kNames[] = {"NOP", "BREAK", "LOADNIL", "LOADB", "LOADN", "LOADK", "MOVE", "GETGLOBAL",
        "SETGLOBAL", "GETUPVAL", "SETUPVAL", "CLOSEUPVALS", "GETIMPORT", "GETTABLE", "SETTABLE", "GETTABLEKS",
        "SETTABLEKS", "GETTABLEN", "SETTABLEN", "NEWCLOSURE", "NAMECALL", "CALL", "RETURN", "JUMP", "JUMPBACK",
        "JUMPIF", "JUMPIFNOT", "JUMPIFEQ", "JUMPIFLE", "JUMPIFLT", "JUMPIFNOTEQ", "JUMPIFNOTLE", "JUMPIFNOTLT", "ADD",
        "SUB", "MUL", "DIV", "MOD", "POW", "ADDK", "SUBK", "MULK", "DIVK", "MODK", "POWK", "AND", "OR", "ANDK", "ORK",
        "CONCAT", "NOT", "MINUS", "LENGTH", "NEWTABLE", "DUPTABLE", "SETLIST", "FORNPREP", "FORNLOOP", "FORGLOOP",
        "FORGPREP_INEXT", "FASTCALL3", "FORGPREP_NEXT", "NATIVECALL", "GETVARARGS", "DUPCLOSURE", "PREPVARARGS",
        "LOADKX", "JUMPX", "FASTCALL", "COVERAGE", "CAPTURE", "SUBRK", "DIVRK", "FASTCALL1", "FASTCALL2", "FASTCALL2K",
        "FORGPREP", "JUMPXEQKNIL", "JUMPXEQKB", "JUMPXEQKN", "JUMPXEQKS", "IDIV", "IDIVK", "GETUDATAKS", "SETUDATAKS",
        "NAMECALLUDATA", "NEWCLASSMEMBER", "CALLFB", "CMPPROTO"};
    constexpr int count = static_cast<int>(sizeof(kNames) / sizeof(kNames[0]));
    return opcode >= 0 && opcode < count ? kNames[opcode] : "?";
}

const char* arithSymbol(int opcode)
{
    switch (opcode)
    {
    case LOP_ADD: case LOP_ADDK: return "+";
    case LOP_SUB: case LOP_SUBK: case LOP_SUBRK: return "-";
    case LOP_MUL: case LOP_MULK: return "*";
    case LOP_DIV: case LOP_DIVK: case LOP_DIVRK: return "/";
    case LOP_MOD: case LOP_MODK: return "%";
    case LOP_POW: case LOP_POWK: return "^";
    case LOP_IDIV: case LOP_IDIVK: return "//";
    case LOP_AND: case LOP_ANDK: return "and";
    case LOP_OR: case LOP_ORK: return "or";
    case LOP_CONCAT: return "..";
    case LOP_NOT: return "not";
    case LOP_MINUS: return "-";
    case LOP_LENGTH: return "#";
    default: return nullptr;
    }
}

// ======================================================= per-thread tracking

struct WriteRec
{
    std::ptrdiff_t slot = 0;
    SymId sym = 0;
    std::uint16_t part = 0;
};

// *** INSTANCE TRACING: WHERE AN INSTANCE STANDS. *** (owner, 2026-10-16)
// Game: in `game` now, or it was when the program last changed it. Monitored:
// the program made it out of `game` (an SC-symbolic creation) and it has not
// reached `game`. Converted: made out of `game` by a C-symbolic event, or its
// SC creation was C-symbolized since -- still watched for `game`, but it came
// from a C-symbolic event. None: none of these (an instance the program never
// made and never changed while it was in `game`).
enum class InstState : std::uint8_t
{
    None,
    Game,
    Monitored,
    Converted,
};

// What an instruction does to an instance, decided once the step's handlers
// see it (Engine::instanceBefore) or once it has run (Engine::instanceAfter).
struct InstanceOp
{
    bool active = false;
    int what = 0; // 1 a C call, 2 a store into an Instance
    bool creation = false; // Instance.new
    bool registration = false; // hands a Lua function to the instance (Connect, BindAction, ...)
    bool effect = false; // fires, waits or sends (FireServer, WaitForChild, ...)
    bool decided = false; // its event was made before it ran
    std::weak_ptr<void> receiver;
    bool signal = false; // the receiver was a signal of the instance
    std::string member; // the method, or the property stored into
    std::string signalName;
    InstState before = InstState::None;
    std::uint64_t idMark = 0; // the next instance id when it began
    std::uint64_t logMark = 0; // where the model log stood when it began
    std::size_t probeFrom = static_cast<std::size_t>(-1); // the callback probes made for it
    std::vector<std::pair<int, TValue>> deferred; // functions handed to a Monitored instance (argument, value)
    SymId node = 0; // a store's own node
};

// What an instruction left to finish once the VM has executed it: the values
// it wrote are only known afterwards, so its register writes are committed at
// the next step taken at the same call depth.
struct Pending
{
    // Back to empty without giving its vectors' storage back: this runs on
    // every instruction.
    void reset()
    {
        valid = false;
        serial = 0;
        opcode = -1;
        writes.clear();
        foreignWrites.clear();
        foreignHistWrites.clear();
        noTsym = false;
        call = luaCallee = entered = false;
        callee = nullptr;
        funcSlot = -1;
        nresults = nargs = 0;
        callNode = 0;
        callSeq = 0;
        argSyms.clear();
        explicitResults = false;
        resultSyms.clear();
        protectedShift = 0;
        protectedTarget = nullptr;
        mmDest = -1;
        mmArgs.clear();
        jcc = false;
        jccNode = 0;
        jccSeq = 0;
        target = fallthrough = -1;
        closure = false;
        closureSlot = -1;
        captures.clear();
        rangeDest = -1;
        rangeCount = 0;
        freshTable = -1;
        transparentCall = false;
        tableResult = false;
        tableSyms.clear();
        histWrites.clear();
        histCall = 0;
        real = false;
        argHists.clear();
        mmHists.clear();
        captureHists.clear();
        sortTable = nullptr;
        sortArg = -1;
        sortReads.clear();
        sortValues.clear();
        if (inst.active || inst.node)
            inst = InstanceOp{};
    }

    // instance tracing: what it does to an instance
    InstanceOp inst;

    bool valid = false;
    std::uint64_t serial = 0;
    int opcode = -1;
    std::vector<WriteRec> writes;
    // A callback probe's thread writing a register of the thread that
    // registered it, through an upvalue open on that thread's stack: the
    // T-sym writes and the history writes, by the thread they land on.
    std::vector<std::pair<lua_State*, WriteRec>> foreignWrites;
    std::vector<std::pair<lua_State*, WriteRec>> foreignHistWrites;

    // calls
    bool call = false;
    bool luaCallee = false;
    bool entered = false;
    const Closure* callee = nullptr;
    std::ptrdiff_t funcSlot = -1;
    int nresults = 0;
    int nargs = 0;
    SymId callNode = 0;
    std::uint64_t callSeq = 0;
    std::vector<SymId> argSyms;
    bool explicitResults = false;
    std::vector<SymId> resultSyms;
    int protectedShift = 0;
    const Closure* protectedTarget = nullptr;

    // an op that may run a Lua metamethod: its return is the destination value
    std::ptrdiff_t mmDest = -1;
    std::vector<SymId> mmArgs;

    // conditional jumps
    bool jcc = false;
    SymId jccNode = 0;
    std::uint64_t jccSeq = 0;
    int target = -1;
    int fallthrough = -1;

    // NEWCLOSURE/DUPCLOSURE: values captured by value
    bool closure = false;
    std::ptrdiff_t closureSlot = -1;
    std::vector<std::pair<int, SymId>> captures;

    // FORGLOOP with a Lua generator
    std::ptrdiff_t rangeDest = -1;
    int rangeCount = 0;

    // NEWTABLE/DUPTABLE: the slot the new table lands in
    std::ptrdiff_t freshTable = -1;

    // A call into a Lua closure that a T-sym reached: not an event, its node
    // takes the callee's returns as inputs when it returns.
    bool transparentCall = false;
    // debug.getlocals/getupvalues: the symbol of each entry of the table the
    // call returns, with its name (getlocals keys values by name too).
    bool tableResult = false;
    std::vector<std::pair<std::string, SymId>> tableSyms;
    // symbolic.tsym_reset ran while this instruction was in flight: what it
    // writes carries its history, and no T-sym
    bool noTsym = false;

    // History: the writes of this instruction's registers that no T-sym
    // covers; the node a call's results come from; the history of a call's
    // arguments and of a metamethod's operands, for the callee's parameters;
    // and of the values a new closure captured.
    std::vector<WriteRec> histWrites;
    SymId histCall = 0;
    // made in real mode: its writes count, and link nothing
    bool real = false;
    std::vector<std::pair<SymId, std::uint16_t>> argHists;
    std::vector<std::pair<SymId, std::uint16_t>> mmHists;
    std::vector<std::tuple<int, SymId, std::uint16_t>> captureHists;

    // table.sort: the slots it permutes as they were before it ran (their
    // states and values), each linked to where its value lands once it has
    // returned.
    const LuaTable* sortTable = nullptr;
    std::ptrdiff_t sortArg = -1;
    std::vector<Operand> sortReads;
    std::vector<TValue> sortValues;
};

struct ReturnStash
{
    bool valid = false;
    int depth = -1;
    std::uint64_t serial = 0;
    std::vector<SymId> syms;
    std::vector<std::pair<SymId, std::uint16_t>> hists;
};

// The scope an instruction runs in: the symbolic jump whose outcome led to it.
struct JccContext
{
    std::uint64_t jcc = 0;    // the jump's entry
    std::uint8_t branch = 0;  // 1 taken, 2 fell through
    std::uint64_t first = 0;  // the first entry made in this scope
    int pc = -1;              // the jump's own instruction index
    int target = -1;          // where control went: the scope's first instruction
    int depth = -1;           // the level the jump ran at
    std::uint64_t frame = 0;  // and its activation
};

// *** EACH LEVEL HAS ITS OWN SCOPE. ***
//
// A callee starts in the scope of the instruction that reached it; its own
// symbolic jumps change only its own scope; returning gives the caller back the
// scope it had before the call, because the caller's record was never touched.
// (It used to be one scope per thread, so a jump inside a callee stayed the
// scope of everything its caller did after the return.)
struct FrameInfo
{
    std::uint64_t serial = 0;
    const void* closure = nullptr;
    std::ptrdiff_t base = -1;
    JccContext scope;
};

// *** NO REGISTER SAYS WHAT CALL DEPTH IT LIVES AT. *** It did (R3@2, entry
// `level`/`vlevel`, `; level N, virtual level V`) until 2026-10-11, when the
// owner withdrew it: inside a VM there is no depth -- a virtual call only moves
// the virtual pc -- so symbolic.decompile() rebuilds functions and loops from
// repeated blocks of the log instead. A frame serial only tells activations
// apart (R3/17 is register 3 of activation 17).

// A rule bound to a prototype: applies to every activation of it.
struct ProtoRule
{
    int what = 0; // 0 register holds a container, 1 upvalue holds a container, 2 register IS a vreg, 3 upvalue IS a vreg
    int index = 0;
    int id = 0;
    // A register rule named by a local applies only while that local is live:
    // its register holds something else before (a call's temporaries, a value
    // a previous frame left there) and after. -1: always.
    int startpc = -1;
    int endpc = -1;

    bool liveAt(int pc) const
    {
        return startpc < 0 || pc < 0 || (pc >= startpc && pc < endpc);
    }

    // A write: also the instruction that initializes the local, the one that
    // ends where its scope starts (`local a = x` writes a, then a is live).
    bool writableAt(int pc, int next) const
    {
        return liveAt(pc) || (startpc >= 0 && next == startpc);
    }
};

// The instruction this thread is stopped on, for the API a handler calls.
// A Lua function an instruction is about to hand to C, to be probed once
// the instruction's handlers have run.
struct CallbackProbe
{
    TValue function{};
    // the call's node, kept referenced until the probe decides whether the
    // call is output
    SymId callNode = 0;
    int argument = 0;
    // a deferred callback's function, held by the debugger until it is probed,
    // and the thread that registered it (whose output table the probe writes
    // into)
    int functionRef = LUA_NOREF;
    lua_State* home = nullptr;
};

struct Current
{
    void reset()
    {
        valid = false;
        depth = -1;
        baseOff = 0;
        pc = -1;
        proto = nullptr;
        closure = nullptr;
        opcode = -1;
        insn = aux = 0;
        line = -1;
        reads.clear();
        writes.clear();
        event = 0;
        symbolicJcc = false;
        exploreLimit = 0;
        autoJcc = false;
        callbackProbes.clear();
        vpcComputed = false;
        hasVpc = false;
        vpc = 0;
        vfunc = nullptr;
        vframe = 0;
        rules = nullptr;
        registerVregs = false;
    }

    // The proto rules of the running prototype, looked up once per step.
    const std::vector<ProtoRule>* rules = nullptr;
    bool registerVregs = false;
    bool valid = false;
    int depth = -1;
    std::ptrdiff_t baseOff = 0;
    int pc = -1;
    Proto* proto = nullptr;
    Closure* closure = nullptr;
    int opcode = -1;
    std::uint32_t insn = 0;
    std::uint32_t aux = 0;
    int line = -1;
    std::vector<int> reads;
    std::vector<int> writes;
    SymId event = 0;
    bool symbolicJcc = false;
    int exploreLimit = 0;
    // the exploration is the jcc handler's own (autojcc), not a handler's
    // symbolic.jcc: the jcc callback decides it
    bool autoJcc = false;
    std::vector<CallbackProbe> callbackProbes;
    bool vpcComputed = false;
    bool hasVpc = false;
    double vpc = 0;
    const void* vfunc = nullptr;
    std::uint64_t vframe = 0;
};

// symbolic.vip: what the VIP held when it was last looked at -- the write that
// put it there (its node and seq) and the value -- for one activation of the
// VIP's function (`frame`), or for a slot or buffer VIP the one place it is.
// `generation`: which symbolic.vip declaration it was taken for.
struct VipStamp
{
    bool set = false;
    std::uint32_t generation = 0;
    std::uint64_t frame = 0;
    std::uint32_t node = 0;
    std::uint64_t seq = 0;
    TValue value{};
};

struct ThreadState
{
    std::uint32_t ordinal = 0;
    // *** EACH THREAD HAS ITS OWN C-SYMBOLIC OUTPUT TABLE. *** (owner,
    // 2026-10-12) Its number among them: 1, 2, ... in the order the threads
    // first C-symbolized something; 0 until then. symbolic.decompile(LX)
    // returns one program per number.
    std::uint32_t outputThread = 0;
    // A callback probe's thread: the thread that handed the function to C
    // (an upvalue open on its stack is one of its registers), and the run's
    // thread at the bottom of that chain (whose output table the probe
    // writes into, and whose debugger session asks its callbacks).
    lua_State* registeredBy = nullptr;
    lua_State* home = nullptr;
    // The deepest depth that may hold a valid pending record.
    int pendingTop = -1;
    // The deepest depth whose frame record may still be a live frame.
    int frameTop = -1;
    std::vector<Shadow> stack;
    std::vector<Pending> pending;
    std::vector<FrameInfo> frames;
    ReturnStash ret;
    Current cur;
    // symbolic.vip: per depth, the VIP of the activation there (a register or
    // upvalue VIP). Here, so a path's snapshot puts it back with the rest.
    std::vector<VipStamp> vipStamps;
};

// ================================================================ the context

// A registered container or vreg, by id.
struct Container
{
    std::string label;
    int kind = 0; // 0 container, 1 table slot, 2 upvalue, 3 register, 4 buffer range, 5 global
    // The virtual function whose activation the container belongs to (set
    // when a proto rule promotes it), so a write reaching it from another
    // function -- a closure updating a captured variable -- says whose it is.
    const void* owner = nullptr;
    // Reached through an upvalue rule: one table every activation shares (the
    // virtual upvalues, the globals), not a register file of its own.
    bool shared = false;
    // A `code` descriptor: the VM's own instruction or operand array. What the
    // virtual program stores into it is a patch to the code, not data, so a
    // read of it is a constant -- no T-sym, no history behind it -- and a
    // patched opcode never makes the dispatcher symbolic.
    bool code = false;
    // A declared slot ({table, key}): its key, as Entry::keyKind has it.
    std::uint8_t keyKind = 0;
    double keyNumber = 0;
    std::string keyText;
};


struct VpcRule
{
    int what = 0; // 0 register, 1 upvalue
    int index = 0;
    int vfuncWhat = -1;
    int vfuncIndex = 0;
};

// A prototype named by its shape rather than its address, which changes every
// run. Every field left at -1 (or empty) matches anything.
struct Fingerprint
{
    int sizecode = -1, maxstack = -1, params = -1, vararg = -1, nups = -1, sizek = -1, sizep = -1;
    std::string name;

    bool matches(const Proto* p) const
    {
        return (sizecode < 0 || p->sizecode == sizecode) && (maxstack < 0 || p->maxstacksize == maxstack)
            && (params < 0 || p->numparams == params) && (vararg < 0 || (p->is_vararg != 0) == (vararg != 0))
            && (nups < 0 || p->nups == nups) && (sizek < 0 || p->sizek == sizek) && (sizep < 0 || p->sizep == sizep)
            && (name.empty() || (p->debugname && name == getstr(p->debugname)));
    }
};

// A rule waiting for a prototype that matches its fingerprint.
struct PendingRule
{
    Fingerprint fp;
    bool vpc = false;
    ProtoRule rule;
    VpcRule vpcRule;
    std::string localName;
    std::string vfuncLocal;
};

enum class Builtin : std::uint8_t
{
    None,
    Pure,
    Unpack,
    Select,
    Rawget,
    Rawset,
    Insert,
    Remove,
    Setmetatable,
    Assert,
    Pcall,
    Xpcall,
    MutateFirst,  // table.freeze: arg 1 changes
    Sort,         // table.sort: arg 1 is permuted
    Clear,        // table.clear: every slot of arg 1 becomes nil
    Move,         // table.move: the destination changes
    BufferWrite,  // buffer.write*/fill: arg 1 changes
    BufferCopy,   // buffer.copy: arg 1 changes
    // The executor's debug library: a way to read and write registers and
    // upvalues without an instruction that does it.
    DebugGetLocal,
    DebugGetLocals,
    DebugSetLocal,
    DebugGetStack,
    DebugSetStack,
    DebugGetUpvalue,
    DebugGetUpvalues,
    DebugSetUpvalue,
};

struct TableSnap
{
    std::uint8_t tmcache = 0, readonly = 0, safeenv = 0, lsizenode = 0, nodemask8 = 0;
    int sizearray = 0;
    int lastfree = 0;
    LuaTable* metatable = nullptr;
    bool dummy = false;
    std::vector<TValue> array;
    std::vector<LuaNode> node;
};

struct CiSnap
{
    CallInfo copy{};
    std::ptrdiff_t base = 0, func = 0, top = 0;
};

// Everything a speculative path can change, captured before it runs.
struct Snapshot
{
    int stackSize = 0;
    std::vector<TValue> stack;
    std::ptrdiff_t top = 0, base = 0;
    int ciIndex = 0;
    std::vector<CiSnap> cis;
    std::vector<UpVal*> open;
    std::vector<std::ptrdiff_t> openSlots; // the stack slot each of `open` refers to
    unsigned short nCcalls = 0, baseCcalls = 0;
    // the host's C calls and overflow marks (src/luau_patch/CustomLuauHost.h)
    void* userdata = nullptr;
    std::uint8_t status = 0;
    bool isactive = false;
    int cachedslot = 0;
    TString* namecall = nullptr;
    void (*interrupt)(lua_State*, int) = nullptr;
    ThreadState thread;
    std::unordered_map<const void*, UpHist> upvalHist;
    std::uint64_t upvalOrder = 0;
    // a slot or buffer VIP's stamp (symbolic.vip)
    VipStamp vipObjectStamp;
};

struct HeapJournal
{
    HeapKey key;
    bool had = false;
    HeapShadow old;
};

struct Exploration
{
    std::uint64_t id = 0;
    // 0 the other side of a conditional jump; 1 a callback handed to C; 2 a
    // write to the VIP, with the value symbolic.vip's callback gave
    // (jccSeq: its vjump entry)
    int kind = 0;
    // how deep it ran inside other probes (1 = from the real run)
    int level = 1;
    // the probe it ran inside (0 = the real run)
    std::uint64_t parent = 0;
    // a callback probe: the call that received it and which argument it was
    std::uint64_t callSeq = 0;
    int argument = 0;
    // the output table what it symbolized is in (its run's thread)
    std::uint32_t thread = 0;
    std::uint64_t jccSeq = 0;
    const Proto* proto = nullptr;
    int pc = -1;
    bool hasVpc = false;
    double vpc = 0;
    int direction = 0; // 1 explored the jump, 2 explored the fallthrough
    std::string ended;
    std::string error;
    int instructions = 0;
    std::size_t emitted = 0;
    // The instruction the path stopped on.
    const Proto* endProto = nullptr;
    int endPc = -1;
    int endLine = -1;
    std::string endOpcode;
    std::vector<std::string> trace;
};

// An entry as it is stored on disk: everything an output entry needs, and
// for each input the disk reference of the entry it came from.
struct SpilledOperand
{
    std::uint64_t link = 0;
    std::uint64_t linkSeq = 0;
    bool linkSym = false;
    // the input is an entry a register still holds, kept in memory (pinned)
    // until it goes to disk itself: found by its seq
    bool linkPinned = false;
    std::uint16_t part = 0;
    std::string text;
    std::int16_t reg = -1;
    std::int32_t version = -1;
    std::uint8_t role = 0;
};

struct Spilled
{
    std::uint64_t seq = 0;
    std::uint8_t kind = 0, flags = 0, branch = 0, opcode = 0, poison = 0;
    bool concrete = false;
    std::uint32_t insn = 0, aux = 0;
    std::uint64_t proto = 0, thread = 0, closure = 0, vfunc = 0, owner = 0, address = 0;
    std::int32_t pc = -1, line = -1, depth = 0;
    std::uint64_t frame = 0, vframe = 0;
    bool hasVpc = false;
    double vpc = 0;
    std::uint64_t jcc = 0, jccFirst = 0, jccFrame = 0, exploration = 0, calleeFrame = 0, destFrame = 0;
    std::int32_t jccPc = -1, scopePc = -1, jccDepth = -1, container = -1, taken = -1, target = -1, fallthrough = -1, argCount = -1;
    std::int16_t dest = -1;
    std::int32_t destVersion = -1;
    std::uint32_t object = 0;
    std::int32_t objectVersion = -1;
    std::string label, value, slot;
    std::uint8_t keyKind = 0;
    double keyNumber = 0;
    std::string keyText;
    std::vector<SpilledOperand> operands;
};

std::FILE* openFile(const std::string& path, const char* mode)
{
#ifdef _WIN32
    // shared: the segment being written is read back through another handle
    return _fsopen(path.c_str(), mode, _SH_DENYNO);
#else
    return std::fopen(path.c_str(), mode);
#endif
}

bool seekFile(std::FILE* file, std::uint64_t offset)
{
#ifdef _WIN32
    return _fseeki64(file, static_cast<long long>(offset), SEEK_SET) == 0;
#else
    return fseeko(file, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
}

struct ByteWriter
{
    std::string out;
    template<class T>
    void put(T v)
    {
        out.append(reinterpret_cast<const char*>(&v), sizeof(T));
    }
    void str(const std::string& text)
    {
        put<std::uint32_t>(static_cast<std::uint32_t>(text.size()));
        out.append(text);
    }
};

struct ByteReader
{
    const char* p = nullptr;
    const char* end = nullptr;
    bool ok = true;
    template<class T>
    T get()
    {
        T v{};
        if (end - p < static_cast<std::ptrdiff_t>(sizeof(T)))
        {
            ok = false;
            return v;
        }
        std::memcpy(&v, p, sizeof(T));
        p += sizeof(T);
        return v;
    }
    std::string str()
    {
        const std::uint32_t n = get<std::uint32_t>();
        if (!ok || end - p < static_cast<std::ptrdiff_t>(n))
        {
            ok = false;
            return {};
        }
        std::string text(p, n);
        p += n;
        return text;
    }
};

// A jump's two sides, from its instruction alone.
struct JumpShape
{
    bool conditional = false;
    int target = -1;
    int fallthrough = -1;
};


// *** A READ-IN REGION. *** What is read back from disk -- stored history,
// stored C-symbolic output -- is held here within `budget` bytes (100 MB), in
// chunks of 1 MB, the least recently used out. (Filled a whole 50 MB segment
// at a time, the region held one segment: a reader going between two of them
// read one back every time -- 64,206 times in one IronBrew run's decompile.)
class ReadIn
{
public:
    static constexpr std::uint64_t kChunk = 1ull << 20;
    std::uint64_t budget = 50ull << 20;

    // `n` bytes at `offset` of the file: a view good until the next call.
    const char* at(std::uint32_t segment, const std::string& path, std::uint64_t offset, std::uint64_t n)
    {
        const std::uint64_t first = offset / kChunk;
        if (n && (offset + n - 1) / kChunk != first)
        {
            // across two chunks: read on its own
            std::FILE* in = openFile(path, "rb");
            if (!in)
                return nullptr;
            scratch_.assign(static_cast<std::size_t>(n), '\0');
            const bool read = seek(in, offset) && std::fread(scratch_.data(), 1, scratch_.size(), in) == scratch_.size();
            std::fclose(in);
            return read ? scratch_.data() : nullptr;
        }
        const std::string* chunk = load(segment, path, first);
        const std::uint64_t within = offset - first * kChunk;
        if (!chunk || within + n > chunk->size())
            return nullptr;
        return chunk->data() + within;
    }

    // A segment written to from `offset` on: what was read of it there is old.
    void forget(std::uint32_t segment, std::uint64_t offset)
    {
        for (auto it = chunks_.begin(); it != chunks_.end();)
            if ((it->first >> 32) == segment && (it->first & 0xffffffffull) >= offset / kChunk)
            {
                bytes_ -= it->second.size();
                lru_.erase(std::remove(lru_.begin(), lru_.end(), it->first), lru_.end());
                it = chunks_.erase(it);
            }
            else
                ++it;
    }

    // `n` bytes at `offset` were rewritten in the file: in what was read of
    // it too (they do not cross a chunk)
    void patch(std::uint32_t segment, std::uint64_t offset, const void* data, std::size_t n)
    {
        const auto found = chunks_.find((static_cast<std::uint64_t>(segment) << 32) | (offset / kChunk));
        const std::uint64_t within = offset % kChunk;
        if (found != chunks_.end() && within + n <= found->second.size())
            std::memcpy(found->second.data() + within, data, n);
    }

    void clear()
    {
        chunks_.clear();
        lru_.clear();
        bytes_ = 0;
    }

    std::uint64_t bytes() const { return bytes_; }
    std::uint64_t loads() const { return loads_; }

private:
    static bool seek(std::FILE* file, std::uint64_t offset)
    {
#ifdef _WIN32
        return _fseeki64(file, static_cast<long long>(offset), SEEK_SET) == 0;
#else
        return fseeko(file, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
    }

    const std::string* load(std::uint32_t segment, const std::string& path, std::uint64_t index)
    {
        const std::uint64_t key = (static_cast<std::uint64_t>(segment) << 32) | index;
        if (const auto found = chunks_.find(key); found != chunks_.end())
        {
            if (lru_.back() != key)
            {
                lru_.erase(std::remove(lru_.begin(), lru_.end(), key), lru_.end());
                lru_.push_back(key);
            }
            return &found->second;
        }
        std::FILE* in = openFile(path, "rb");
        if (!in)
            return nullptr;
        std::string data(static_cast<std::size_t>(kChunk), '\0');
        std::size_t got = 0;
        if (seek(in, index * kChunk))
            got = std::fread(data.data(), 1, data.size(), in);
        std::fclose(in);
        data.resize(got);
        while (!lru_.empty() && bytes_ + data.size() > budget)
        {
            const auto oldest = chunks_.find(lru_.front());
            lru_.pop_front();
            if (oldest != chunks_.end())
            {
                bytes_ -= oldest->second.size();
                chunks_.erase(oldest);
            }
        }
        ++loads_;
        bytes_ += data.size();
        lru_.push_back(key);
        return &(chunks_[key] = std::move(data));
    }

    std::unordered_map<std::uint64_t, std::string> chunks_; // segment << 32 | chunk
    std::deque<std::uint64_t> lru_;
    std::uint64_t bytes_ = 0;
    std::uint64_t loads_ = 0;
    std::string scratch_;
};

JumpShape jumpShapeOf(std::uint32_t insn, int pcIndex)
{
    JumpShape shape;
    switch (LUAU_INSN_OP(insn))
    {
    case LOP_JUMPIF:
    case LOP_JUMPIFNOT:
    case LOP_FORNPREP:
    case LOP_FORNLOOP:
        shape.conditional = true;
        shape.target = pcIndex + 1 + LUAU_INSN_D(insn);
        shape.fallthrough = pcIndex + 1;
        break;
    case LOP_JUMPIFEQ:
    case LOP_JUMPIFLE:
    case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTEQ:
    case LOP_JUMPIFNOTLE:
    case LOP_JUMPIFNOTLT:
    case LOP_JUMPXEQKNIL:
    case LOP_JUMPXEQKB:
    case LOP_JUMPXEQKN:
    case LOP_JUMPXEQKS:
    case LOP_FORGLOOP:
    case LOP_CMPPROTO:
        shape.conditional = true;
        shape.target = pcIndex + 1 + LUAU_INSN_D(insn);
        shape.fallthrough = pcIndex + 2;
        break;
    default:
        break;
    }
    return shape;
}

// Bytes of one heap block holding `bytes` (the allocator's header and rounding).
std::uint64_t heapBlock(std::uint64_t bytes)
{
    return bytes ? ((bytes + 15) & ~std::uint64_t(15)) + 16 : 0;
}

std::uint64_t heapText(const std::string& s)
{
    return s.capacity() > 15 ? heapBlock(s.capacity() + 1) : 0;
}

// *** A C-SYMBOLIC ENTRY IS ITS INSTRUCTION'S BYTES AND ITS SYMBOL
// INFORMATION. *** (owner, 2026-10-11) Stored: the instruction as it ran (its
// word, and its aux word when it has one), where it ran, and the runtime facts
// the bytes cannot give -- which entry produced each input, the virtual
// register a read or write named and the value it moved, a jump's side, a
// call's callee. Nothing derived is stored: the opcode, a jump's targets and
// the disassembly text come from the bytes when a callback, symbolized() or
// the decompiler asks for the entry. Every field below is written only when
// the entry has it.
namespace record
{
enum : std::uint16_t
{
    kVpc = 1,
    kRoot = 2,
    kInverted = 4,
    kFrame = 8,
    kExploration = 16,
    kVfunc = 32,
    kCall = 64,
    kDest = 128,
    kContainer = 256,
    kObject = 512,
    kKey = 1024,
    kLabel = 2048,
    kValue = 4096,
    kThread = 8192,
};
enum : std::uint8_t
{
    kLink = 1,
    kPart = 2,
    kHistory = 4,
    kRegister = 8,
    kRole = 16,
    kText = 32,
};
} // namespace record

void putText(ByteWriter& w, const std::string& text)
{
    if (text.size() < 255)
        w.put<std::uint8_t>(static_cast<std::uint8_t>(text.size()));
    else
    {
        w.put<std::uint8_t>(255);
        w.put<std::uint32_t>(static_cast<std::uint32_t>(text.size()));
    }
    w.out.append(text);
}

std::string getText(ByteReader& in)
{
    std::uint32_t n = in.get<std::uint8_t>();
    if (n == 255)
        n = in.get<std::uint32_t>();
    if (!in.ok || in.end - in.p < static_cast<std::ptrdiff_t>(n))
    {
        in.ok = false;
        return {};
    }
    std::string text(in.p, n);
    in.p += n;
    return text;
}

bool twoWords(std::uint32_t insn)
{
    return Luau::getOpLength(static_cast<LuauOpcode>(LUAU_INSN_OP(insn))) == 2;
}

void writeEntry(ByteWriter& w, const Entry& n)
{
    using namespace record;
    std::uint16_t marks = 0;
    marks |= n.hasVpc ? kVpc : 0;
    marks |= n.root ? kRoot : 0;
    marks |= n.inverted ? kInverted : 0;
    marks |= n.frame ? kFrame : 0;
    marks |= n.exploration ? kExploration : 0;
    marks |= n.vfunc ? kVfunc : 0;
    marks |= n.calleeFrame || n.argCount >= 0 ? kCall : 0;
    marks |= n.dest >= 0 || n.destVersion >= 0 || n.destFrame ? kDest : 0;
    marks |= n.container >= 0 ? kContainer : 0;
    marks |= n.object ? kObject : 0;
    marks |= n.keyKind ? kKey : 0;
    marks |= !n.label.empty() ? kLabel : 0;
    marks |= !n.value.empty() ? kValue : 0;
    marks |= n.thread ? kThread : 0;
    w.put<std::uint64_t>(n.seq);
    w.put<std::uint8_t>(static_cast<std::uint8_t>(n.kind));
    w.put<std::uint8_t>(n.flags);
    w.put<std::uint16_t>(marks);
    w.put<std::int8_t>(static_cast<std::int8_t>(n.taken));
    w.put<std::uint32_t>(n.insn);
    if (twoWords(n.insn))
        w.put<std::uint32_t>(n.aux);
    w.put<std::uint64_t>(reinterpret_cast<std::uintptr_t>(n.proto));
    w.put<std::int32_t>(n.pc);
    w.put<std::uint64_t>(n.address);
    w.put<std::int32_t>(n.line);
    if (marks & kFrame)
        w.put<std::uint64_t>(n.frame);
    if (marks & kExploration)
        w.put<std::uint64_t>(n.exploration);
    if (marks & kVpc)
        w.put<double>(n.vpc);
    if (marks & kVfunc)
    {
        w.put<std::uint64_t>(reinterpret_cast<std::uintptr_t>(n.vfunc));
        w.put<std::uint64_t>(n.vframe);
    }
    if (marks & kCall)
    {
        w.put<std::uint64_t>(n.calleeFrame);
        w.put<std::int32_t>(n.argCount);
    }
    if (marks & kDest)
    {
        w.put<std::int16_t>(n.dest);
        w.put<std::int32_t>(n.destVersion);
        w.put<std::uint64_t>(n.destFrame);
    }
    if (marks & kContainer)
        w.put<std::int32_t>(n.container);
    if (marks & kObject)
    {
        w.put<std::uint32_t>(n.object);
        w.put<std::int32_t>(n.objectVersion);
        putText(w, n.slot);
    }
    if (marks & kKey)
    {
        w.put<std::uint8_t>(n.keyKind);
        if (n.keyKind == 3)
            putText(w, n.keyText);
        else
            w.put<double>(n.keyNumber);
    }
    if (marks & kLabel)
        putText(w, n.label);
    if (marks & kValue)
        putText(w, n.value);
    if (marks & kThread)
        w.put<std::uint32_t>(n.thread);
    w.put<std::uint16_t>(static_cast<std::uint16_t>(n.operands.size()));
    for (std::size_t i = 0; i < n.operands.size(); ++i)
    {
        const auto& [link, text] = n.operands[i];
        const std::uint16_t part = i < n.parts.size() ? n.parts[i] : 0;
        const Entry::HistRef ref = i < n.hist.size() ? n.hist[i] : Entry::HistRef{};
        std::uint8_t bits = 0;
        bits |= link ? kLink : 0;
        bits |= part ? kPart : 0;
        bits |= ref.seq ? kHistory : 0;
        bits |= ref.reg >= 0 || ref.version >= 0 ? kRegister : 0;
        bits |= ref.role ? kRole : 0;
        bits |= !text.empty() ? kText : 0;
        w.put<std::uint8_t>(bits);
        if (bits & kLink)
            w.put<std::uint64_t>(link);
        if (bits & kPart)
            w.put<std::uint16_t>(part);
        if (bits & kHistory)
            w.put<std::uint64_t>(ref.seq);
        if (bits & kRegister)
        {
            w.put<std::int16_t>(ref.reg);
            w.put<std::int32_t>(ref.version);
        }
        if (bits & kRole)
            w.put<std::uint8_t>(ref.role);
        if (bits & kText)
            putText(w, text);
    }
}

bool readEntry(ByteReader& in, Entry& n)
{
    using namespace record;
    n.seq = in.get<std::uint64_t>();
    n.kind = static_cast<Kind>(in.get<std::uint8_t>());
    n.flags = in.get<std::uint8_t>();
    const std::uint16_t marks = in.get<std::uint16_t>();
    n.taken = in.get<std::int8_t>();
    n.insn = in.get<std::uint32_t>();
    n.aux = twoWords(n.insn) ? in.get<std::uint32_t>() : 0;
    n.proto = reinterpret_cast<const Proto*>(static_cast<std::uintptr_t>(in.get<std::uint64_t>()));
    n.pc = in.get<std::int32_t>();
    n.address = in.get<std::uint64_t>();
    n.line = in.get<std::int32_t>();
    n.hasVpc = (marks & kVpc) != 0;
    n.root = (marks & kRoot) != 0;
    n.inverted = (marks & kInverted) != 0;
    if (marks & kFrame)
        n.frame = in.get<std::uint64_t>();
    if (marks & kExploration)
        n.exploration = in.get<std::uint64_t>();
    if (marks & kVpc)
        n.vpc = in.get<double>();
    if (marks & kVfunc)
    {
        n.vfunc = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(in.get<std::uint64_t>()));
        n.vframe = in.get<std::uint64_t>();
    }
    if (marks & kCall)
    {
        n.calleeFrame = in.get<std::uint64_t>();
        n.argCount = in.get<std::int32_t>();
    }
    if (marks & kDest)
    {
        n.dest = in.get<std::int16_t>();
        n.destVersion = in.get<std::int32_t>();
        n.destFrame = in.get<std::uint64_t>();
    }
    if (marks & kContainer)
        n.container = in.get<std::int32_t>();
    if (marks & kObject)
    {
        n.object = in.get<std::uint32_t>();
        n.objectVersion = in.get<std::int32_t>();
        n.slot = getText(in);
    }
    if (marks & kKey)
    {
        n.keyKind = in.get<std::uint8_t>();
        if (n.keyKind == 3)
            n.keyText = getText(in);
        else
            n.keyNumber = in.get<double>();
    }
    if (marks & kLabel)
        n.label = getText(in);
    if (marks & kValue)
        n.value = getText(in);
    if (marks & kThread)
        n.thread = in.get<std::uint32_t>();
    const std::uint16_t operands = in.get<std::uint16_t>();
    if (!in.ok)
        return false;
    n.operands.resize(operands);
    n.parts.assign(operands, 0);
    n.hist.assign(operands, Entry::HistRef{});
    for (std::size_t i = 0; i < operands; ++i)
    {
        const std::uint8_t bits = in.get<std::uint8_t>();
        if (bits & kLink)
            n.operands[i].first = in.get<std::uint64_t>();
        if (bits & kPart)
            n.parts[i] = in.get<std::uint16_t>();
        if (bits & kHistory)
            n.hist[i].seq = in.get<std::uint64_t>();
        if (bits & kRegister)
        {
            n.hist[i].reg = in.get<std::int16_t>();
            n.hist[i].version = in.get<std::int32_t>();
        }
        if (bits & kRole)
            n.hist[i].role = in.get<std::uint8_t>();
        if (bits & kText)
            n.operands[i].second = getText(in);
    }
    return in.ok;
}

// seq -> index of the output entry, open addressing: 12 bytes a slot instead
// of a node of a std::unordered_map (about 64).
class SeqIndex
{
public:
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    void assign(std::uint64_t seq, std::size_t index)
    {
        if ((used_ + 1) * 4 >= keys_.size() * 3)
            grow();
        std::size_t at = slot(seq + 1);
        if (!keys_[at])
        {
            keys_[at] = seq + 1;
            ++used_;
        }
        values_[at] = static_cast<std::uint32_t>(index);
    }

    std::size_t find(std::uint64_t seq) const
    {
        if (keys_.empty())
            return npos;
        const std::size_t at = slot(seq + 1);
        return keys_[at] ? values_[at] : npos;
    }

    void clear()
    {
        keys_.clear();
        keys_.shrink_to_fit();
        values_.clear();
        values_.shrink_to_fit();
        used_ = 0;
    }

    // emptied, its slots kept for the next pairs
    void reset()
    {
        std::fill(keys_.begin(), keys_.end(), 0);
        used_ = 0;
    }

    std::size_t size() const { return used_; }

    template<class F>
    void forEach(F&& f) const
    {
        for (std::size_t i = 0; i < keys_.size(); ++i)
            if (keys_[i])
                f(keys_[i] - 1, static_cast<std::size_t>(values_[i]));
    }

    std::uint64_t bytes() const { return heapBlock(keys_.capacity() * sizeof(std::uint64_t)) + heapBlock(values_.capacity() * sizeof(std::uint32_t)); }

private:
    // the slot holding `key`, or the empty one where it would go
    std::size_t slot(std::uint64_t key) const
    {
        std::uint64_t h = key;
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdull;
        h ^= h >> 33;
        const std::size_t mask = keys_.size() - 1;
        std::size_t at = static_cast<std::size_t>(h) & mask;
        while (keys_[at] && keys_[at] != key)
            at = (at + 1) & mask;
        return at;
    }

    void grow()
    {
        std::vector<std::uint64_t> keys = std::move(keys_);
        std::vector<std::uint32_t> values = std::move(values_);
        const std::size_t size = keys.empty() ? 1024 : keys.size() * 2;
        keys_.assign(size, 0);
        values_.assign(size, 0);
        for (std::size_t i = 0; i < keys.size(); ++i)
            if (keys[i])
            {
                const std::size_t at = slot(keys[i]);
                keys_[at] = keys[i];
                values_[at] = values[i];
            }
    }

    std::vector<std::uint64_t> keys_;
    std::vector<std::uint32_t> values_;
    std::size_t used_ = 0;
};

// *** THE OUTPUT'S INDEX GOES TO DISK TOO. *** (owner, 2026-10-12: the
// C-symbolic output is 1.5 GB in memory, its index with it -- at 37 bytes an
// entry, the index alone filled the budget at 40 M entries.) A column of the
// index -- where each entry's record is, its thread -- is held in pages of
// one read-in chunk (1 MB). Past the budget the full ones go to the
// column's file, oldest first (page p at p MB), and are read back through
// the output's read-in region.
template<class T>
class IndexColumn
{
public:
    static constexpr std::size_t kPage = static_cast<std::size_t>(ReadIn::kChunk / sizeof(T));

    IndexColumn(std::uint32_t key, const char* name)
        : key_(key)
        , name_(name)
    {
    }

    std::size_t size() const { return size_; }

    void push_back(T value)
    {
        if (size_ % kPage == 0)
        {
            pages_.emplace_back();
            pages_.back().reserve(kPage); // its whole size at once
            inMemory_ += pages_.back().capacity() * sizeof(T);
        }
        pages_.back().push_back(value);
        ++size_;
    }

    T get(std::size_t i, ReadIn& readIn) const
    {
        if (i / kPage >= stored_)
            return pages_[i / kPage][i % kPage];
        T value{};
        if (const char* at = readIn.at(key_, path_, offsetOf(i), sizeof(T)))
            std::memcpy(&value, at, sizeof(T));
        return value;
    }

    // false if the disk refused
    bool set(std::size_t i, T value, ReadIn& readIn)
    {
        if (i / kPage >= stored_)
        {
            pages_[i / kPage][i % kPage] = value;
            return true;
        }
        std::FILE* file = openFile(path_, "r+b");
        const bool written = file && seekFile(file, offsetOf(i)) && std::fwrite(&value, sizeof(T), 1, file) == 1;
        if (file)
            std::fclose(file);
        if (written)
            readIn.patch(key_, offsetOf(i), &value, sizeof(T));
        return written;
    }

    bool canStore() const { return stored_ + 1 < pages_.size(); }

    // Stores the oldest page in memory but the last; false if there is none
    // or the disk refused (then `refused`).
    bool storeOldest(const std::string& dir, bool& refused)
    {
        if (!canStore())
            return false;
        if (path_.empty())
            path_ = (std::filesystem::path(dir) / name_).string();
        std::vector<T>& page = pages_[stored_];
        std::FILE* file = openFile(path_, stored_ ? "r+b" : "wb");
        const bool written = file && seekFile(file, static_cast<std::uint64_t>(stored_) * ReadIn::kChunk)
                             && std::fwrite(page.data(), sizeof(T), page.size(), file) == page.size();
        if (file)
            std::fclose(file);
        if (!written)
        {
            refused = true;
            return false;
        }
        inMemory_ -= page.capacity() * sizeof(T);
        storedBytes_ += page.size() * sizeof(T);
        std::vector<T>().swap(page);
        ++stored_;
        return true;
    }

    std::uint64_t memory() const { return inMemory_ + heapBlock(pages_.capacity() * sizeof(std::vector<T>)); }
    std::uint64_t storedBytes() const { return storedBytes_; }

    void removeFile()
    {
        std::error_code error;
        if (!path_.empty())
            std::filesystem::remove(path_, error);
    }

    void clear()
    {
        removeFile();
        path_.clear();
        pages_.clear();
        pages_.shrink_to_fit();
        size_ = 0;
        stored_ = 0;
        inMemory_ = 0;
    }

private:
    static std::uint64_t offsetOf(std::size_t i)
    {
        return static_cast<std::uint64_t>(i / kPage) * ReadIn::kChunk + static_cast<std::uint64_t>(i % kPage) * sizeof(T);
    }

    std::vector<std::vector<T>> pages_;
    std::size_t size_ = 0;
    std::size_t stored_ = 0; // the pages before this one are on disk
    std::uint64_t inMemory_ = 0;
    std::uint64_t storedBytes_ = 0;
    std::string path_;
    std::uint32_t key_;
    const char* name_;
};

// The output's seq index, on disk past the budget the same way: the newest
// entries in a hash (SeqIndex); every 1 M (or once the hash is a sixteenth of
// the output's budget), they become a run of (seq, entry)
// pairs sorted by seq, kept in memory -- or, past the budget, in a file of its
// own, read back a chunk at a time, with each chunk's first seq kept to find
// the one to read. A seq is looked for in the hash, then in the runs, newest
// first, whose seqs span it.
class OutputSeqIndex
{
public:
    static constexpr std::size_t npos = SeqIndex::npos;

    void assign(std::uint64_t seq, std::size_t index, std::uint64_t budget)
    {
        recent_.assign(seq, index);
        // counted in pairs: the hash keeps its slots when it is emptied (up
        // to 32 bytes a pair, at a quarter to three quarters full)
        if (recent_.size() >= std::clamp<std::uint64_t>(budget / 16 / 32, 1024, kRun))
            freeze();
    }

    std::size_t find(std::uint64_t seq, ReadIn& readIn) const
    {
        if (const std::size_t at = recent_.find(seq); at != npos)
            return at;
        for (std::size_t r = runs_.size(); r-- > 0;)
        {
            const Run& run = runs_[r];
            if (seq < run.lo || seq > run.hi)
                continue;
            if (const std::size_t at = findIn(run, seq, readIn); at != npos)
                return at;
        }
        return npos;
    }

    bool canStore() const { return stored_ < runs_.size(); }

    // Stores the oldest run in memory; false if there is none or the disk
    // refused (then `refused`).
    bool storeOldest(const std::string& dir, bool& refused)
    {
        if (!canStore())
            return false;
        Run& run = runs_[stored_];
        run.path = (std::filesystem::path(dir) / ("outputseq" + std::to_string(stored_) + ".bin")).string();
        std::FILE* file = openFile(run.path, "wb");
        const bool written = file && std::fwrite(run.pairs.data(), sizeof(Pair), run.pairs.size(), file) == run.pairs.size();
        if (file)
            std::fclose(file);
        if (!written)
        {
            std::error_code error;
            std::filesystem::remove(run.path, error);
            run.path.clear();
            refused = true;
            return false;
        }
        inMemory_ -= run.pairs.capacity() * sizeof(Pair);
        storedBytes_ += run.pairs.size() * sizeof(Pair);
        std::vector<Pair>().swap(run.pairs);
        run.stored = true;
        ++stored_;
        return true;
    }

    std::uint64_t memory() const
    {
        return recent_.bytes() + inMemory_ + heapBlock(runs_.capacity() * sizeof(Run));
    }
    std::uint64_t storedBytes() const { return storedBytes_; }

    void removeFiles()
    {
        std::error_code error;
        for (const Run& run : runs_)
            if (!run.path.empty())
                std::filesystem::remove(run.path, error);
    }

    void clear()
    {
        removeFiles();
        recent_.clear();
        runs_.clear();
        runs_.shrink_to_fit();
        stored_ = 0;
        inMemory_ = 0;
    }

private:
    struct Pair
    {
        std::uint64_t seq;
        std::uint64_t index;
    };
    struct Run
    {
        std::vector<Pair> pairs; // empty once stored
        std::vector<std::uint64_t> fences; // each chunk's first seq
        std::size_t count = 0;
        std::uint64_t lo = 0, hi = 0;
        std::uint32_t key = 0; // its read-in key
        std::string path;
        bool stored = false;
    };
    static constexpr std::size_t kRun = std::size_t(1) << 20;
    static constexpr std::size_t kChunkPairs = static_cast<std::size_t>(ReadIn::kChunk / sizeof(Pair));
    // read-in keys: 0x80000000 on (the output's segments count up from 0)
    static constexpr std::uint32_t kFirstKey = 0x80000000u;

    void freeze()
    {
        Run run;
        run.pairs.reserve(recent_.size());
        recent_.forEach([&](std::uint64_t seq, std::size_t index) { run.pairs.push_back({seq, static_cast<std::uint64_t>(index)}); });
        std::sort(run.pairs.begin(), run.pairs.end(), [](const Pair& a, const Pair& b) { return a.seq < b.seq; });
        run.count = run.pairs.size();
        run.lo = run.pairs.front().seq;
        run.hi = run.pairs.back().seq;
        for (std::size_t c = 0; c < run.count; c += kChunkPairs)
            run.fences.push_back(run.pairs[c].seq);
        run.key = kFirstKey + static_cast<std::uint32_t>(runs_.size());
        inMemory_ += run.pairs.capacity() * sizeof(Pair) + run.fences.capacity() * sizeof(std::uint64_t);
        runs_.push_back(std::move(run));
        recent_.reset();
    }

    static std::size_t findIn(const Run& run, std::uint64_t seq, ReadIn& readIn)
    {
        if (!run.stored)
        {
            const auto it = std::lower_bound(run.pairs.begin(), run.pairs.end(), seq, [](const Pair& p, std::uint64_t s) { return p.seq < s; });
            return it != run.pairs.end() && it->seq == seq ? static_cast<std::size_t>(it->index) : npos;
        }
        // the chunk whose first seq is the last one not past it
        const auto fence = std::upper_bound(run.fences.begin(), run.fences.end(), seq);
        if (fence == run.fences.begin())
            return npos;
        const std::size_t c = static_cast<std::size_t>(fence - run.fences.begin()) - 1;
        const std::size_t n = std::min(kChunkPairs, run.count - c * kChunkPairs);
        const char* chunk = readIn.at(run.key, run.path, static_cast<std::uint64_t>(c) * ReadIn::kChunk, n * sizeof(Pair));
        if (!chunk)
            return npos;
        std::size_t lo = 0, hi = n;
        Pair p{};
        while (lo < hi)
        {
            const std::size_t mid = lo + (hi - lo) / 2;
            std::memcpy(&p, chunk + mid * sizeof(Pair), sizeof(Pair));
            if (p.seq < seq)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo == n)
            return npos;
        std::memcpy(&p, chunk + lo * sizeof(Pair), sizeof(Pair));
        return p.seq == seq ? static_cast<std::size_t>(p.index) : npos;
    }

    SeqIndex recent_;
    std::vector<Run> runs_;
    std::size_t stored_ = 0; // the runs before this one are on disk
    std::uint64_t inMemory_ = 0;
    std::uint64_t storedBytes_ = 0;
};

using EntryPtr = std::shared_ptr<const Entry>;

// *** THE C-SYMBOLIC OUTPUT IS HELD IN SEGMENTS, AND STORED TO DISK. ***
// (owner, 2026-10-12) Entries are appended, as records, to a segment of
// `segmentBytes` (50 MB); once the output in memory -- its segments and its
// index -- reaches `memoryBytes` (1.5 GB, as register history) the oldest
// segment is written to a file of its own and freed, and once only the
// segment being written is left, the oldest of the index (IndexColumn,
// OutputSeqIndex). What is stored is read back through the read-in region
// (`readInBytes`, 100 MB, in 1 MB chunks, the least recently used out), as
// register history is.
//
// An entry is handed out as a shared pointer to the entry rebuilt from its
// record, with what it derives filled in (`finish`): a reader holding one
// keeps it whole whatever happens to the segment it came from.
class EntryLog
{
public:
    static constexpr std::size_t npos = SeqIndex::npos;

    std::uint64_t memoryBytes = 1400ull << 20;
    std::uint64_t writeBufferBytes = 100ull << 20;
    std::uint64_t segmentBytes = 50ull << 20;
    std::uint64_t readInBytes = 100ull << 20;
    // the directory the segment files go in; empty: they cannot be stored
    std::function<std::string()> directory;
    // fills in what an entry derives from its instruction (opcode, a jump's
    // targets, the disassembly text)
    std::function<void(Entry&)> finish;

    std::size_t size() const { return where_.size(); }
    bool empty() const { return where_.size() == 0; }

    void push_back(const Entry& e)
    {
        const std::uint64_t at = append(e);
        seqs_.assign(e.seq, where_.size(), memoryBytes);
        where_.push_back(at);
        threads_.push_back(e.thread);
        keepToBudget();
    }

    // entry i's thread (its output table), without reading the entry back
    std::uint32_t threadOf(std::size_t i) const { return threads_.get(i, readIn()); }

    EntryPtr operator[](std::size_t i) const
    {
        if (const auto cached = cache_.find(i); cached != cache_.end())
            return cached->second;
        auto made = std::make_shared<Entry>();
        if (!read(where_.get(i, readIn()), *made))
            made->label = "(output entry " + std::to_string(i) + ": its segment could not be read back)";
        if (finish)
            finish(*made);
        remember(i, made);
        return made;
    }
    EntryPtr at(std::size_t i) const { return (*this)[i]; }
    EntryPtr back() const { return (*this)[where_.size() - 1]; }

    // Changes entry i: in place when its record is in memory and keeps its
    // size, else as a new record (the old one is left behind).
    template<class Change>
    void edit(std::size_t i, Change&& change)
    {
        Entry e = *(*this)[i];
        change(e);
        ByteWriter w;
        writeEntry(w, e);
        const std::uint64_t where = where_.get(i, readIn());
        const std::uint32_t segment = static_cast<std::uint32_t>(where >> 32);
        const std::uint64_t offset = where & 0xffffffffull;
        std::uint32_t length = 0;
        Segment& held = segments_[segment];
        if (!held.stored && offset + sizeof(length) <= held.bytes.size())
            std::memcpy(&length, held.bytes.data() + offset, sizeof(length));
        if (!held.stored && length == w.out.size() && offset + sizeof(length) + length <= held.bytes.size())
            std::memcpy(held.bytes.data() + offset + sizeof(length), w.out.data(), w.out.size());
        else
        {
            where_.set(i, appendBytes(w.out), readIn());
            keepToBudget();
        }
        cache_.erase(i);
    }

    std::size_t find(std::uint64_t seq) const { return seqs_.find(seq, readIn()); }
    bool contains(std::uint64_t seq) const { return seqs_.find(seq, readIn()) != npos; }

    void clear()
    {
        removeFiles();
        segments_.clear();
        firstInMemory_ = 0;
        inMemory_ = 0;
        where_.clear();
        threads_.clear();
        seqs_.clear();
        cache_.clear();
        cacheOrder_.clear();
        refused_ = false;
    }

    void removeFiles()
    {
        std::error_code error;
        for (Segment& segment : segments_)
            if (!segment.path.empty())
                std::filesystem::remove(segment.path, error);
        where_.removeFile();
        threads_.removeFile();
        seqs_.removeFiles();
        readIn_.clear();
    }

    // what the output holds in memory: its segments, its index, entries
    // rebuilt and kept a while, and what is read back
    std::uint64_t memory() const { return heldBytes() + readIn_.bytes(); }
    std::uint64_t inMemory() const { return inMemory_; }
    // the index's part of it
    std::uint64_t indexMemory() const { return where_.memory() + threads_.memory() + seqs_.memory(); }
    std::uint64_t readInMemory() const { return readIn_.bytes(); }
    std::size_t segments() const { return segments_.size(); }
    std::size_t storedSegments() const
    {
        std::size_t stored = 0;
        for (const Segment& segment : segments_)
            stored += segment.stored ? 1 : 0;
        return stored;
    }
    std::uint64_t storedBytes() const { return storedBytes_ + where_.storedBytes() + threads_.storedBytes() + seqs_.storedBytes(); }
    std::uint64_t loads() const { return readIn_.loads(); }
    bool refused() const { return refused_; }

private:
    struct Segment
    {
        std::string bytes; // empty once stored
        std::string path;
        std::uint64_t size = 0;
        bool stored = false;
    };

    std::uint64_t append(const Entry& e)
    {
        ByteWriter w;
        writeEntry(w, e);
        return appendBytes(w.out);
    }

    // a record (its length, then it) at the end of the segment being
    // written: segment << 32 | offset
    std::uint64_t appendBytes(const std::string& bytes)
    {
        if (segments_.empty() || (segments_.back().bytes.size() > 0 && segments_.back().bytes.size() + bytes.size() + 4 > segmentBytes))
        {
            // its whole size at once: grown by appending, a 50 MB segment
            // would take 75 MB and be copied on the way
            segments_.emplace_back();
            segments_.back().bytes.reserve(static_cast<std::size_t>(std::max<std::uint64_t>(segmentBytes, bytes.size() + 4)));
            inMemory_ += segments_.back().bytes.capacity();
        }
        Segment& current = segments_.back();
        const std::uint64_t offset = current.bytes.size();
        const std::uint32_t length = static_cast<std::uint32_t>(bytes.size());
        const std::uint64_t before = current.bytes.capacity();
        current.bytes.append(reinterpret_cast<const char*>(&length), sizeof(length));
        current.bytes.append(bytes);
        current.size = current.bytes.size();
        inMemory_ += current.bytes.capacity() - before;
        return (static_cast<std::uint64_t>(segments_.size() - 1) << 32) | offset;
    }

    // what the output holds in memory but the read-in region (its own budget)
    std::uint64_t heldBytes() const { return inMemory_ + indexMemory() + cacheOrder_.size() * 512; }

    // Past the budget, the oldest of what can go goes to disk: the segments
    // but the one being written first, then the index -- its runs of seqs,
    // then its pages of where each entry is and of its thread.
    // *** THE WRITE BUFFER. *** (owner, 2026-10-12) Segments past the budget
    // are not written one at a time as the budget is reached: they are held
    // until `writeBufferBytes` more (100 MB) have gathered, then written
    // together, down to the budget -- the disk sees large writes, seldom.
    void keepToBudget()
    {
        if (refused_ || heldBytes() < memoryBytes + writeBufferBytes)
            return;
        while (!refused_ && heldBytes() >= memoryBytes)
        {
            while (firstInMemory_ < segments_.size() && segments_[firstInMemory_].stored)
                ++firstInMemory_;
            if (firstInMemory_ + 1 < segments_.size())
            {
                store(firstInMemory_);
                continue;
            }
            if (!seqs_.canStore() && !where_.canStore() && !threads_.canStore())
                return; // nothing more can go
            const std::string dir = directory ? directory() : std::string();
            if (dir.empty())
            {
                refused_ = true;
                return;
            }
            if (!seqs_.storeOldest(dir, refused_) && !where_.storeOldest(dir, refused_) && !threads_.storeOldest(dir, refused_))
                return;
        }
    }

    void store(std::size_t s)
    {
        Segment& segment = segments_[s];
        const std::string dir = directory ? directory() : std::string();
        if (dir.empty())
        {
            refused_ = true;
            return;
        }
        const std::string path = (std::filesystem::path(dir) / ("output" + std::to_string(s) + ".bin")).string();
        std::FILE* out = openFile(path, "wb");
        const bool written = out && std::fwrite(segment.bytes.data(), 1, segment.bytes.size(), out) == segment.bytes.size();
        if (out)
            std::fclose(out);
        if (!written)
        {
            // the disk refused: everything stays in memory
            std::error_code error;
            std::filesystem::remove(path, error);
            refused_ = true;
            return;
        }
        segment.path = path;
        segment.stored = true;
        storedBytes_ += segment.bytes.size();
        inMemory_ -= segment.bytes.capacity();
        std::string().swap(segment.bytes);
    }

    bool read(std::uint64_t at, Entry& out) const
    {
        const std::uint32_t segment = static_cast<std::uint32_t>(at >> 32);
        const std::uint64_t offset = at & 0xffffffffull;
        if (segment >= segments_.size())
            return false;
        const Segment& held = segments_[segment];
        std::uint32_t length = 0;
        const char* body = nullptr;
        if (!held.stored)
        {
            if (offset + sizeof(length) > held.bytes.size())
                return false;
            std::memcpy(&length, held.bytes.data() + offset, sizeof(length));
            if (offset + sizeof(length) + length > held.bytes.size())
                return false;
            body = held.bytes.data() + offset + sizeof(length);
        }
        else
        {
            // a stored segment: through the read-in region
            const char* head = readIn().at(segment, held.path, offset, sizeof(length));
            if (!head)
                return false;
            std::memcpy(&length, head, sizeof(length));
            body = readIn_.at(segment, held.path, offset + sizeof(length), length);
            if (!body)
                return false;
        }
        ByteReader in;
        in.p = body;
        in.end = body + length;
        return readEntry(in, out);
    }

    // the read-in region, at its size
    ReadIn& readIn() const
    {
        readIn_.budget = readInBytes;
        return readIn_;
    }

    // entries rebuilt stay a while: a reader goes over the same ones again
    void remember(std::size_t i, EntryPtr entry) const
    {
        // 16384, or a sixteenth of the budget (counted at 512 bytes each)
        const std::size_t kept = static_cast<std::size_t>(std::clamp<std::uint64_t>(memoryBytes / 16 / 512, 64, 16384));
        if (cache_.emplace(i, std::move(entry)).second)
            cacheOrder_.push_back(i);
        while (cacheOrder_.size() > kept)
        {
            cache_.erase(cacheOrder_.front());
            cacheOrder_.pop_front();
        }
    }

    std::vector<Segment> segments_;
    std::size_t firstInMemory_ = 0; // the segments before this one are on disk
    std::uint64_t inMemory_ = 0;
    // per entry: segment << 32 | offset, and its thread (read-in keys past
    // OutputSeqIndex's)
    IndexColumn<std::uint64_t> where_{0xfffffff0u, "outputwhere.bin"};
    IndexColumn<std::uint32_t> threads_{0xfffffff1u, "outputthreads.bin"};
    OutputSeqIndex seqs_;
    std::uint64_t storedBytes_ = 0;
    bool refused_ = false;
    mutable ReadIn readIn_;
    mutable std::unordered_map<std::size_t, EntryPtr> cache_;
    mutable std::deque<std::size_t> cacheOrder_;
};

// *** EVERY INDEX OF A TABLE HAS ITS OWN HISTORY. *** The write that stored a
// table slot's current value, and its index in that slot's history: T3[13][2]
// is the third write of T3[13].
struct SlotWrite
{
    SymId node = 0;
    std::uint16_t part = 0;
    std::int32_t version = -1;
    std::uint64_t order = 0;
    TValue value{};
    // the object it is a slot of (its id): a slot history is kept by address,
    // and a new table at the address of a freed one has an id of its own
    std::uint32_t object = 0;
};

// *** EVERY WRITTEN BIT OF A BUFFER HAS A HISTORY, KEPT PER WRITE. *** A write
// is an entry of its slot -- the first bit it wrote, B4[96] -- and the bits it
// wrote remember it, as a run, until a later write covers them. A read links
// to every write whose bits it covers, at whatever offset it reads.
struct BitRun
{
    std::uint64_t end = 0; // one past the run's last bit
    SymId node = 0;
    std::uint16_t part = 0;
    std::uint64_t slot = 0; // the first bit its write wrote
    std::int32_t version = -1;
};

struct BufferHist
{
    std::map<std::uint64_t, BitRun> runs; // by first bit; runs never overlap
    std::unordered_map<std::uint64_t, std::int32_t> versions; // slot -> its last index
    std::uint64_t order = 0;
};

// A table or buffer as an object with a history: its name.
struct ObjectInfo
{
    std::uint32_t id = 0;
};

// *** A T-SYMBOL'S LIMITS. *** (owner, 2026-10-12) symbolic.options(LX,
// { tsym_transfers = n, tsym_csymlimit = n }) and symbolic.tsym_status. A
// T-symbol is the node a container holds; a C-symbolic read (a vread) makes a
// fresh one, with the options' limits. `transfers`: how many more times it may
// make a new T-symbol -- each operation that makes one from it takes one, and
// the new one starts with what it left. `csyms`: in how many more C-symbolic
// events it may take part; at zero it is a T-symbol no more, in every
// container holding it. kNoTsymLimit: no limit. A T-symbol with no entry has
// none at all. A value moved as it is -- MOVE, GETUPVAL, GETVARARGS (a Move
// node, with `moves` on), a store into or load from a table slot by a
// concrete table and key (kMoved) -- is the symbol it moved, limits and all,
// as it is with `moves` off and as a returned value is: moving a value is not
// an operation on it.
constexpr std::uint32_t kNoTsymLimit = 0xffffffffu;
struct TsymState
{
    std::uint32_t transfers = kNoTsymLimit;
    std::uint32_t csyms = kNoTsymLimit;
    // its first placement in a container (the transfer) is done
    bool placed = false;
    // its csyms ran out, or it was made from T-symbols with no transfers left
    bool off = false;
};

// *** A NESTING MAXIMUM: -1 NONE, 0 NO LIMIT, n LEVELS. *** (owner,
// 2026-10-14) Every xxx_nested_max the API takes or hands out -- symbolic.jcc's,
// symbolic.callbacks', symbolic.vip's, the jcc callback's, the options' -- reads
// that way. Inside the engine a budget is the levels left: 0 none, and "no
// limit" a count no path nests deep enough to use up. Instructions are never
// unlimited: a path always has a limit.
constexpr int kNestUnlimited = 1 << 24;
// However the maxima are set, a path does not start another past this many
// nested paths: each one is a luau_execute on the native stack, with a
// snapshot of the state under it.
constexpr int kMaxNestedPaths = 64;

int nestIn(lua_Integer value)
{
    if (value < 0)
        return 0;
    if (value == 0)
        return kNestUnlimited;
    return static_cast<int>(std::min<lua_Integer>(value, kNestUnlimited - 1));
}

int nestOut(int left)
{
    if (left <= 0)
        return -1;
    if (left >= kNestUnlimited / 2)
        return 0;
    return left;
}

struct Spec
{
    std::vector<std::string> trace;
    bool active = false;
    // how many jump probes, callback probes and VIP paths this one runs
    // inside, itself included
    int jccLevel = 0;
    int callbackLevel = 0;
    int vipLevel = 0;
    // *** WHAT IS EXPLORED INSIDE THIS PATH. *** A jump met on it is explored
    // while jccLeft > 0, a callback handed to C on it probed while cbLeft > 0,
    // a write to the VIP put to symbolic.vip's callback while vipLeft > 0,
    // each for innerLimit instructions, and that path gets one level less of
    // its own kind. The budget comes from what started the outermost path --
    // symbolic.jcc's (limit, cb_nested_max, jcc_nested_max, vip_nested_max)
    // for a jump of the run, symbolic.callbacks' for a callback the run
    // registered, symbolic.vip's for a write of the run -- or from the jcc
    // callback's {limit, cb_nested_max, jcc_nested_max, vip_nested_max}, which
    // hands it to everything inside that path. Held as levels left: 0 none,
    // kNestUnlimited no limit (see nestIn).
    int innerLimit = 0;
    int cbLeft = 0;
    int jccLeft = 0;
    int vipLeft = 0;
    // the thread the path runs on: the jump's own, or a callback probe's
    // thread of its own
    lua_State* L = nullptr;
    int depth = 0;
    int limit = 0;
    int count = 0;
    // what the engine and the Lua heap held when the path started
    // (options.pathmemory)
    std::uint64_t memoryAtStart = 0;
    std::uint64_t id = 0;
    std::vector<HeapJournal> journal;
    std::unordered_set<HeapKey, HeapKeyHash> journaled;
    std::unordered_map<LuaTable*, TableSnap> tables;
    std::unordered_map<Buffer*, std::vector<char>> buffers;
    std::unordered_map<UpVal*, TValue> upvals;
    // A value-captured upvalue debug.setupvalue wrote: the closure's own slot.
    std::unordered_map<TValue*, std::pair<Closure*, TValue>> uprefs;
    std::unordered_set<UpVal*> openAtStart;
    std::unordered_set<const void*> created;
    // Object histories a path changed, to put back.
    std::vector<std::pair<HeapKey, std::optional<SlotWrite>>> slotJournal;
    std::unordered_set<HeapKey, HeapKeyHash> slotJournaled;
    std::vector<std::pair<const void*, std::optional<ObjectInfo>>> objectJournal;
    std::unordered_set<const void*> objectJournaled;
    std::vector<std::pair<const void*, std::optional<BufferHist>>> bufferJournal;
    std::unordered_set<const void*> bufferJournaled;
    // T-symbol limits a path changed (Engine::tsymPut), to put back
    std::vector<std::pair<SymId, std::optional<TsymState>>> tsymJournal;
    std::unordered_set<SymId> tsymJournaled;
};

struct SpecAbort
{
    const char* reason;
};

struct WhereHash
{
    std::size_t operator()(const std::pair<const Proto*, int>& where) const
    {
        return std::hash<const void*>()(where.first) * 31 + static_cast<std::size_t>(where.second);
    }
};
using WhereCounts = std::unordered_map<std::pair<const Proto*, int>, std::uint64_t, WhereHash>;

struct TableProfile
{
    int id = 0;
    std::uint64_t reads = 0, writes = 0, numKeys = 0, strKeys = 0, otherKeys = 0;
    double minKey = 0, maxKey = 0;
    bool haveRange = false;
    WhereCounts holders;
    WhereCounts keyRegs;
    WhereCounts upvalues;
};

struct ProtoProfile
{
    std::uint64_t instructions = 0;
    std::uint64_t tableOps = 0;
};

struct Options
{
    bool moves = true;
    bool returns = true;
    // Which calls are concrete events: 0 "c" -- a call that reaches a C
    // closure with at least one T-sym register (the default); 1 "symbolic" --
    // any call with a T-sym register, Lua closures included; 2 "all" -- every
    // C call, and every symbolic Lua call.
    int callMode = 0;
    // symbolic.jcc(LX, limit, cb_nested_max, jcc_nested_max, vip_nested_max):
    // every symbolic jump of the run is explored for `autojcc` instructions;
    // on such a path the jumps met are explored `jccNest` levels deep, the
    // callbacks handed to C probed `jccCbNest` levels deep and the writes to
    // the VIP explored `jccVipNest` levels deep, each with the same limit.
    // Past it a path takes its jumps the way they go. The nest counts are
    // levels (0 none, kNestUnlimited no limit): the API's -1 / 0 / n are
    // translated by nestIn and nestOut.
    int autojcc = 0;
    int jccNest = 0;
    int jccCbNest = 0;
    int jccVipNest = 0;
    // symbolic.callbacks(LX, limit, cb_nested_max, jcc_nested_max,
    // vip_nested_max): a Lua function handed to a C function (Connect,
    // hookfunction, sethook, task.delay, ...) is run at once on a thread of
    // its own, as a probe of up to `callbackCount` instructions; inside it the
    // callbacks it registers are probed `callbackNest` levels deep, its jumps
    // explored `callbackJccNest` levels deep and its writes to the VIP
    // `callbackVipNest` levels deep, with the same limit.
    int callbackCount = 0;
    int callbackNest = 0;
    int callbackJccNest = 0;
    int callbackVipNest = 0;
    bool skipImpure = true;
    bool userdataReads = true;
    // options({ instances = false }): no instance tracing -- an operation on
    // an instance is an event by its T-symbols alone, and every function
    // handed to C is probed, as before 2026-10-16.
    bool instances = true;
    // options({ tsym_transfers = n, tsym_csymlimit = n }): the limits a fresh
    // T-symbol (a vread) starts with -- see TsymState. 0: no limit.
    std::uint32_t tsymTransfers = 0;
    std::uint32_t tsymCsyms = 0;
    // options({ maxoutput = n }): keep at most n entries, count the rest in
    // stats().dropped. 0 (the default): no limit -- it is only ever a choice.
    std::size_t maxOutput = 0;
    std::uint32_t maxHistory = 100000;
    // options({ pathmemory = bytes }): an explored path or callback probe
    // ends ("memory") once the engine's history and the Lua heap hold this much
    // more than when it started. 0: no limit. (O3, owner 2026-10-13)
    std::uint64_t pathMemory = 1024ull * 1024 * 1024;
    // Stop exploring after this many paths (0 = no cap).
    std::size_t maxExplorations = 0;
    // Record each explored path's instructions (pc, opcode, depth), up to this
    // many per path, in symbolic.explored()[i].trace.
    int tracePaths = 0;
    // *** HISTORY HAS A HORIZON. *** History older than this many nodes is
    // cut: a node that old keeps its own entry, but no longer its inputs. The
    // full history of every live value from the start of the run is the whole
    // execution -- a Luraph build had 12 million live nodes after 60 seconds,
    // and climbing -- so it cannot all be kept in memory. With `spill` (the
    // default) nothing is cut: the oldest history goes to disk instead and
    // comes back when a walk reaches it. Without it, history older than
    // `horizon` entries is cut. 0 (the default): no horizon.
    std::uint64_t horizon = 0;
    // *** HISTORY IS STORED TO DISK PAST A MEMORY BUDGET. *** At most `memory`
    // bytes of history are in memory (owner, 2026-10-12: 1.4 GB, with a 100 MB
    // write buffer, `writeBuffer`, and 100 MB of history read back, `readIn`;
    // 1.5 GB + 100 MB earlier that day; 1 GB + 50 MB on 2026-10-11, then no
    // limit): every entry slot, live or free, and what the live ones hold.
    // Near the budget the oldest entries go to disk, in segments of
    // `spillSegment` bytes, through a write buffer of `writeBuffer` bytes (the
    // segment file's own, flushed whole), read back through a ReadIn region.
    std::uint64_t memory = 1400ull << 20;
    bool spill = true;
    std::uint64_t spillSegment = 50ull << 20;
    std::uint64_t writeBuffer = 100ull << 20;
    // History read back from disk is held apart from `memory`, in a read-in
    // region of this many bytes (1 MB chunks, least recently used out).
    std::uint64_t readIn = 100ull << 20;
    // *** THE C-SYMBOLIC OUTPUT GOES TO DISK TOO. *** (owner, 2026-10-12) In
    // segments of `outputSegment` bytes: past `outputMemory` bytes in memory
    // (1.4 GB, as history: its segments and its indexes) and a write buffer of
    // `outputWriteBuffer` more (100 MB), the oldest segments are written out
    // together, down to the budget; read back through its own read-in region
    // of `outputReadIn` bytes (100 MB, 1 MB chunks).
    std::uint64_t outputMemory = 1400ull << 20;
    std::uint64_t outputWriteBuffer = 100ull << 20;
    std::uint64_t outputSegment = 50ull << 20;
    std::uint64_t outputReadIn = 100ull << 20;
    std::string spillDir;
};

constexpr const char* kApiRegistryKey = "CustomLuau.Debugger.Symbolic";

// *** INSTANCE TRACING: WHAT THE ENVIRONMENT ANSWERS AND WHAT IT SAW. ***
// (owner, 2026-10-16) The oracle answers questions about instances; the model
// log is every DataModel change since the oldest instruction that may still
// ask (bounded: past 65536 notes the older half goes, and a call that began
// before then sees only what is left); gAncestryNotes counts the parent
// changes, so a level knows to look at the instances it watches.
const InstanceOracle* gOracle = nullptr;
struct ModelNote
{
    int type = 0;
    std::weak_ptr<void> instance;
    std::weak_ptr<void> related;
};
std::deque<ModelNote> gModelLog;
std::uint64_t gModelLogBase = 0;
std::uint64_t gAncestryNotes = 0;
constexpr int kModelAncestryChanged = 6; // ModelEventType::AncestryChanged

// Methods that fire, wait or send rather than change an instance: C-symbolic
// on an instance in `game`, nothing on one out of it (an effect changes no
// instance state, so there is nothing for an SC event to hold back).
bool isEffectMember(const std::string& member)
{
    static const std::unordered_set<std::string> kEffects = {"FireServer", "FireClient", "FireAllClients", "InvokeServer",
        "InvokeClient", "Fire", "Invoke", "WaitForChild", "Wait", "wait", "Kick", "Teleport", "SetCore",
        "SetCoreGuiEnabled", "firesignal", "fireclickdetector", "fireproximityprompt", "firetouchinterest"};
    return kEffects.count(member) != 0;
}

// A marked range of one register's, slot's or buffer range's history indices
// (symbolic.history_void, symbolic.history_forget): writes `from`..`to` of it
// -- one index, as both take it -- and `mode` the mark (Node::poison).
struct Poison
{
    std::int32_t from = 0;
    std::int32_t to = 0;
    std::uint8_t mode = 1;
};

struct BufferPoison
{
    std::uint64_t first = 0; // the bits it covers
    std::uint64_t end = 0;
    Poison poison;
};

struct Engine;
void removeAllSpilled();

// *** ONE ENGINE PER VM LEVEL. ***
//
// A nested VM is a VM whose interpreter is itself virtualized by the VM
// around it. Level 1 is the outermost; symbolic.vregs/vcontext(LX, ...) with
// LX one past the deepest level makes the next. Every level is a whole engine:
// its own T-sym (a T-sym of L1 is not one of L2), its own events and C-sym
// output, explorations, real mode, options and decompile. History is native at
// every level -- the same Luau instructions, registers, table slots and buffer
// bits -- so each level keeps it the same way, from the moment the level is
// made. L1 still sees everything L2's interpreter does (it is L1's virtual
// code); L2 sees only what touches its own context.
struct Engine
{
    int vmLevel = 1;
    bool enabled = false;
    Options opt;

    // symbolic.csymcb(LX, cb): called once an instruction's C-sym walks at
    // this level are done -- before the history they used up is let go -- with
    // what they found. `delivered` is how much of the output it has had.
    int callbackRef = LUA_NOREF;
    std::size_t delivered = 0;
    std::size_t droppedDelivered = 0;
    // symbolic.jcc(LX, limit, cb_nested_max, jcc_nested_max, cb): asked before
    // the jcc handler explores a symbolic jump's other side (see Engine::after)
    int jccCallbackRef = LUA_NOREF;
    // symbolic.callbacks(LX, limit, cb_nested_max, jcc_nested_max, cb): asked
    // before a callback handed to C is probed, for the arguments to call it
    // with (see Engine::probeCallback)
    int callbacksCallbackRef = LUA_NOREF;

    // An exploration's limit and what may be explored inside it, as levels
    // left (0 none, kNestUnlimited no limit).
    struct Budget
    {
        int limit = 0;
        int cb = 0;  // levels of callbacks probed inside it
        int jcc = 0; // levels of jumps explored inside it
        int vip = 0; // levels of writes to the VIP explored inside it
    };
    // How many paths run now, one inside the other.
    int nestedPaths() const { return spec.active ? static_cast<int>(specStack.size()) + 1 : 0; }
    // A jump met where the engine is now: may it be explored, and with what.
    bool jccAllowedHere() const { return !spec.active || (spec.jccLeft > 0 && nestedPaths() < kMaxNestedPaths); }
    Budget jccBudgetHere() const
    {
        if (!spec.active)
            return {opt.autojcc, opt.jccCbNest, opt.jccNest, opt.jccVipNest};
        return {spec.innerLimit, spec.cbLeft, spec.jccLeft - 1, spec.vipLeft};
    }
    // A callback handed to C where the engine is now.
    bool callbackAllowedHere() const { return !spec.active || (spec.cbLeft > 0 && nestedPaths() < kMaxNestedPaths); }
    Budget callbackBudgetHere() const
    {
        if (!spec.active)
            return {opt.callbackCount, opt.callbackNest, opt.callbackJccNest, opt.callbackVipNest};
        return {spec.innerLimit, spec.cbLeft - 1, spec.jccLeft, spec.vipLeft};
    }
    // A write to the VIP where the engine is now (symbolic.vip).
    bool vipAllowedHere() const { return !spec.active || (spec.vipLeft > 0 && nestedPaths() < kMaxNestedPaths); }
    Budget vipBudgetHere() const
    {
        if (!spec.active)
            return {vip.limit, vip.cb, vip.jcc, vip.nest};
        return {spec.innerLimit, spec.cbLeft, spec.jccLeft, spec.vipLeft - 1};
    }

    // *** symbolic.vip: A VIRTUAL JUMP NO CONDITIONAL JUMP MAKES. *** (owner,
    // 2026-10-14) A VM can branch without a Luau conditional jump: compute the
    // condition with arithmetic on the registers involved, index a jump table
    // with it, and write what it reads to the virtual instruction pointer.
    // symbolic.jcc never sees that. symbolic.vip(LX, location, execute_limit,
    // jcc_nested_max, callback_nested_max, vip_nested_max, callback) names the
    // VIP; every write to it is a C-symbolic event whose output is
    // callback(context, symbolic_data, register_history) instead of the
    // C-symbolic output (Engine::askVip). "ignore_jcc" (or nothing): the run
    // goes on. {value, "condition"}: like a jcc's other side, the write is
    // explored with the VIP holding `value` instead, from the instruction after
    // it, for execute_limit instructions with those nesting maxima; the listing
    // shows it as `if not (condition) then <that path> end`.
    struct Vip
    {
        bool declared = false;
        int what = -1; // 0 a register, 1 an upvalue (of `proto`'s activations), 2 a table slot, 3 a buffer's bytes
        const Proto* proto = nullptr;
        int index = 0;
        // a register named by a local: only while it is that local
        int startpc = -1;
        int endpc = -1;
        HeapKey key;
        TValue keyValue{};
        TValue objectValue{};
        int objectRef = LUA_NOREF;
        int keyRef = LUA_NOREF;
        std::uint32_t offset = 0;
        std::uint32_t width = 1;
        int limit = 0;
        int jcc = 0;
        int cb = 0;
        int nest = 0;
        int callbackRef = LUA_NOREF;
        std::uint32_t generation = 0;
        // since it was declared: the writes seen, put to the callback, and
        // explored
        std::uint64_t writes = 0;
        std::uint64_t asked = 0;
        std::uint64_t explored = 0;
    };
    Vip vip;
    VipStamp vipObjectStamp;
    // A write found as the step began, put to the callback once its handlers
    // have run (Engine::after): the step it was found at, and the node held
    // (referenced) until then.
    struct VipWrite
    {
        lua_State* L = nullptr;
        std::uint64_t step = 0;
        SymId node = 0;
        std::uint64_t seq = 0;
        TValue value{};
        bool hadPrevious = false;
        TValue previous{};
        std::uint64_t previousSeq = 0;
        // where it is: a register's stack slot, an upvalue's closure
        std::ptrdiff_t slot = -1;
        Closure* closure = nullptr;
        int writerPc = -1;
    };
    VipWrite vipFound;

    // *** WHILE A LEVEL HAS A CALLBACK, EVERY C-SYM WALK IS RECORDED. *** Each
    // entry the walk went through, in walk order -- its place in the output,
    // or, when it is not there (voided by a poison, or past maxoutput), a
    // copy -- and the history it used up is let go only after the callback has
    // been handed the walk (flushUnlinks). The engine then goes on as ever.
    struct PathStep
    {
        std::size_t output = static_cast<std::size_t>(-1);
        std::uint64_t seq = 0;
        std::uint8_t status = 0; // 0 surfaced, 1 voided, 2 the voided write, 3 surfaced past maxoutput, 4 forgotten
        Entry entry;             // when it is not in the output
    };
    struct Walk
    {
        std::uint64_t root = 0;
        std::vector<PathStep> steps;
    };
    std::vector<Walk> walks;
    std::vector<std::pair<SymId, std::uint64_t>> deferredUnlink;
    // *** symbolic.vip: A C-SYMBOLIC EVENT WHOSE OUTPUT IS ITS CALLBACK. ***
    // (owner, 2026-10-14) While `vipCapture` is set, a C-sym walk (concretize)
    // runs exactly as it always does -- what it reaches is used, in the same
    // order, its pathway recorded -- except that its entries go here instead
    // of the output, and what it used up is let go once the VIP's callback has
    // seen them (flushCapture), not at the level's callback.
    struct Capture
    {
        std::vector<Entry> entries; // in the order they would have gone to the output
        Walk walk;                  // its pathway; a kept step's `output` indexes `entries`
        std::vector<std::pair<SymId, std::uint64_t>> unlink;
    };
    Capture* vipCapture = nullptr;
    // *** AN EVENT'S WALK, FOR THE CALLBACK THAT DECIDES ABOUT IT. *** (owner,
    // 2026-10-14) symbolic.jcc's callback and symbolic.callbacks' are handed
    // the walk of the event they decide about -- the jump, the call that
    // registers the function -- as symbolic.vip's is: its instructions and its
    // register history. A jump, and a call that is an event, go to the output
    // as ever; with eventMirror set the walk is also recorded here, by the
    // event's seq, until its callback has it (concretizeMirrored).
    Capture* eventMirror = nullptr;
    std::unordered_map<std::uint64_t, Capture> eventWalks;

    // *** SC-SYMBOLIC (SHADOW-CONCRETE) EVENTS. *** (owner, 2026-10-16) An
    // event that would be C-symbolic once something else holds: its walk runs
    // exactly as a C-symbolic event's -- traced, its history used up -- and
    // its entries go to the output, each marked with the SC event's id. Until
    // the event is C-symbolized they are a shadow: symbolic.decompile leaves
    // them out. It is C-symbolized when a C-symbolic walk reaches an entry it
    // made or used (a later event depends on what it did), or when the
    // instance it is about reaches `game`; one C-symbolized C-symbolizes the
    // SC events its own walk stopped at (its history line is whole).
    struct ScEvent
    {
        std::uint64_t root = 0;    // the event's own entry
        bool converted = false;
        std::uint64_t instance = 0; // the instance it is about
        std::vector<std::uint32_t> needs;
    };
    std::vector<ScEvent> scEvents; // SC id n is scEvents[n - 1]
    std::uint32_t scWalk = 0;      // the SC event the running walk is (0: C-symbolic)
    // entry seq -> the SC events that made it or whose walks stopped at it
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> scNodes;
    std::unordered_map<std::uint64_t, std::uint64_t> scStoredAt; // a stored entry an SC walk emitted: where -> its seq
    std::unordered_map<std::size_t, std::uint32_t> scByIndex;    // output index -> its SC event
    std::unordered_map<std::uint64_t, std::uint32_t> scBySeq;    // entry seq -> its SC event
    std::uint64_t scConvertedCount = 0;
    std::uint64_t instanceEvents = 0;

    // A function handed to an instance while it was Monitored: probed once
    // the instance becomes C-symbolic, if it is still connected, and its
    // registration C-symbolized then ("resurfaced").
    struct DeferredCallback
    {
        int functionRef = LUA_NOREF;
        int argument = 0;
        SymId node = 0; // the registration, held (referenced) until then
        std::uint32_t sc = 0;
        std::string member;
        bool signal = false;
        // the registration's walk, for the callbacks callback when it is
        // probed (as an event's: eventWalks)
        std::shared_ptr<Capture> walk;
        lua_State* thread = nullptr; // the thread that registered it
    };
    struct TracedInstance
    {
        std::weak_ptr<void> instance;
        bool gameKnown = false;
        std::uint32_t creation = 0; // its SC creation
        bool createdConcrete = false; // made out of `game` by a C-symbolic event
        std::vector<std::uint32_t> events; // the SC events about it
        std::vector<DeferredCallback> callbacks;
    };
    std::unordered_map<std::uint64_t, TracedInstance> traced; // by instance id
    std::uint64_t ancestrySeen = 0;
    std::vector<std::uint64_t> pendingRelease; // instances whose deferred callbacks are due
    std::vector<CallbackProbe> scReady;        // deferred callbacks to probe at this step
    // Entries a poison kept from the output, by seq, while they are in memory:
    // symbolic.history finds them from the entries that read them.
    std::unordered_map<std::uint64_t, SymId> voidedBySeq;

    // symbolic.tsym_remove(LX, {table, key}) on a slot of a declared
    // container, or (LX, {buffer, offset, width}) on bytes of one: those are
    // no longer virtual context here -- read and written like any other slot.
    std::unordered_set<HeapKey, HeapKeyHash> exemptSlots;
    std::unordered_map<const void*, std::vector<std::pair<std::uint32_t, std::uint32_t>>> exemptBytes;

    // symbolic.rh_poison: by (activation, register), (object id, slot) and
    // object id for a buffer's bits.
    std::map<std::pair<std::uint64_t, int>, std::vector<Poison>> regPoisons;
    std::map<std::pair<std::uint32_t, std::string>, std::vector<Poison>> slotPoisons;
    std::unordered_map<std::uint32_t, std::vector<BufferPoison>> bufferPoisons;
    bool anyPoison = false;

    // T-symbol limits, by node: only T-symbols that have one (a vread made
    // while a limit was set, one made from those, one tsym_status set).
    std::unordered_map<SymId, TsymState> tsymStates;
    std::vector<SymId> tsymScratch;

    TsymState freshTsym() const
    {
        TsymState s;
        s.transfers = opt.tsymTransfers ? opt.tsymTransfers : kNoTsymLimit;
        s.csyms = opt.tsymCsyms ? opt.tsymCsyms : kNoTsymLimit;
        return s;
    }

    // The symbol whose limits these are: a moved value's, the one it moved.
    SymId tsymOwner(SymId sym) const
    {
        for (int hops = 0; sym && hops < 256 && (nodes[sym].kind == Kind::Move || (nodes[sym].flags & kMoved)); ++hops)
        {
            SymId moved = 0;
            int inputs = 0;
            for (const Operand& op : nodes[sym].operands)
                if (op.sym)
                {
                    moved = op.sym;
                    ++inputs;
                }
            if (inputs != 1)
                break;
            sym = moved;
        }
        return sym;
    }

    TsymState tsymStateOf(SymId sym) const
    {
        if (const auto it = tsymStates.find(tsymOwner(sym)); it != tsymStates.end())
            return it->second;
        return TsymState{};
    }

    bool tsymOff(SymId sym) const
    {
        if (tsymStates.empty())
            return false;
        const auto it = tsymStates.find(tsymOwner(sym));
        return it != tsymStates.end() && it->second.off;
    }

    void tsymPut(SymId sym, const TsymState& state)
    {
        sym = tsymOwner(sym);
        if (spec.active && spec.tsymJournaled.insert(sym).second)
        {
            const auto it = tsymStates.find(sym);
            spec.tsymJournal.emplace_back(sym, it == tsymStates.end() ? std::nullopt : std::optional<TsymState>(it->second));
        }
        tsymStates[sym] = state;
    }

    // The T-symbols a node was made from: its operands' symbols (a moved one's
    // owner), once each.
    const std::vector<SymId>& tsymSources(SymId sym)
    {
        tsymScratch.clear();
        for (const Operand& op : nodes[sym].operands)
        {
            const SymId owner = op.sym ? tsymOwner(op.sym) : 0;
            if (owner && owner != sym && std::find(tsymScratch.begin(), tsymScratch.end(), owner) == tsymScratch.end())
                tsymScratch.push_back(owner);
        }
        return tsymScratch;
    }

    // *** A T-SYMBOL'S FIRST PLACEMENT IS ITS TRANSFER. *** A node made from
    // T-symbols becomes one when it is put in a container (a register, a table
    // slot, an upvalue): each T-symbol it was made from that has transfers
    // left gives one up, and the new one starts with the most any of them has
    // left, and the most C-symbolic events any has left. None with transfers
    // left: it is not a T-symbol (its history stays). A symbol already placed
    // (a value moved on as it is -- a store into a table, a return) carries
    // its limits unchanged; a vread starts fresh. Returns what to hold: the
    // symbol, or 0.
    SymId admitTsym(SymId sym)
    {
        if (!sym || (tsymStates.empty() && !opt.tsymTransfers && !opt.tsymCsyms))
            return sym;
        // moved as it is: the symbol it moved, which was placed already
        if (tsymOwner(sym) != sym)
            return tsymOff(sym) ? 0 : sym;
        if (const auto it = tsymStates.find(sym); it != tsymStates.end())
        {
            if (it->second.off)
                return 0;
            if (it->second.placed || nodes[sym].kind == Kind::VRead)
                return sym;
        }
        else if (nodes[sym].kind == Kind::VRead)
            return sym;
        const std::vector<SymId>& from = tsymSources(sym);
        bool limited = false;
        for (const SymId s : from)
            limited = limited || tsymStates.count(s) != 0;
        if (!limited)
            return sym; // made from T-symbols with no limits: it has none
        TsymState made;
        made.placed = true;
        made.transfers = 0;
        made.csyms = 0;
        bool transferred = false;
        for (const SymId s : from)
        {
            TsymState st = tsymStateOf(s);
            if (st.transfers != kNoTsymLimit)
            {
                if (st.transfers == 0)
                    continue;
                --st.transfers;
                tsymPut(s, st);
            }
            transferred = true;
            made.transfers = std::max(made.transfers, st.transfers);
            made.csyms = std::max(made.csyms, st.csyms);
        }
        made.off = !transferred || made.csyms == 0;
        tsymPut(sym, made);
        return made.off ? 0 : sym;
    }

    // A C-symbolic event: every T-symbol it read gives up one of its events;
    // one with none left is a T-symbol no more.
    void chargeEvent(SymId root)
    {
        if (!root || tsymStates.empty() || !nodes[root].live || nodes[root].concrete)
            return;
        for (const SymId s : tsymSources(root))
        {
            const auto it = tsymStates.find(s);
            if (it == tsymStates.end() || it->second.off || it->second.csyms == kNoTsymLimit)
                continue;
            TsymState st = it->second;
            if (st.csyms > 0)
                --st.csyms;
            st.off = st.csyms == 0;
            tsymPut(s, st);
        }
    }
    // entries a walk reached and consumed without surfacing them
    std::uint64_t voided = 0;

    // *** REAL MODE (symbolic.vmexit / vmenter). *** The VM has left virtual
    // operation and runs code of its own that is not virtualized. Every guest
    // instruction is then a concrete event the moment it runs, with the
    // history its inputs had; nothing it writes is linked into history -- a
    // register, table slot, buffer run or upvalue it writes moves on to its
    // next index (R3[n] -> R3[n+1], so the indices stay continuous) and leads
    // nowhere, so a walk that reaches it ends there. There is no T-sym in real
    // mode: no symbol is read, no vcontext is recognised, no event or probe
    // fires but the instruction itself.
    bool realMode = false;
    // commit() applying the writes of an instruction made in real mode
    bool committingReal = false;
    std::uint64_t realInstructions = 0;

    NodePool nodes;
    std::vector<SymId> freeNodes;
    // how many of the free slots have given their block back
    std::size_t givenBack = 0;
    std::uint64_t seq = 0;
    std::size_t sinceGc = 0;
    std::size_t liveAfterGc = 0;
    double gcSeconds = 0;
    std::uint64_t historyNodes = 0;
    // History on disk: the segment files, the one being written, the segments
    // loaded back (least recently used first), and the records already emitted.
    struct SpillStore
    {
        std::string dir;
        std::vector<std::string> segments;
        std::FILE* file = nullptr;
        std::uint64_t size = 0;
        ReadIn readIn; // what is read back
        std::unordered_set<std::uint64_t> emitted;
        std::uint64_t records = 0, bytes = 0;
        // Entries a stored record reads that are still in memory (something
        // current holds them), by seq; and where they went once stored.
        std::unordered_map<std::uint64_t, SymId> pinned;
        std::unordered_map<std::uint64_t, std::uint64_t> pinnedStored;
    } store;
    std::uint64_t liveBytes = 0;
    // the history estimate the next memory collection waits for (0: 90% of
    // the budget)
    std::uint64_t memoryCollectAt = 0;
    // what the free slots keep (operand buffers, strings) for their next entry
    std::uint64_t freeKept = 0;

    // Entries whose count reached zero, to free at the next safe point; and
    // those an instruction in flight still held last time (a suspended
    // coroutine's pending call can hold them for the rest of the run, so they
    // are looked at again at each reclaim but never make one happen).
    std::vector<SymId> zeroCount;
    std::vector<SymId> heldZero;
    std::uint32_t transientEpoch = 0;
    std::uint64_t rcFreed = 0;
    std::uint64_t reclaims = 0;
    std::size_t heldLast = 0;
    std::uint32_t epoch = 0;

    std::unordered_map<lua_State*, ThreadState> threads;
    lua_State* lastL = nullptr;
    ThreadState* lastTs = nullptr;
    std::uint32_t nextOrdinal = 0;

    std::unordered_map<HeapKey, HeapShadow, HeapKeyHash> heap;

    std::vector<Container> containers;
    LuaTable* weak = nullptr; // container/buffer identity -> id, weak keys
    int weakRef = 0;
    LuaTable* containerObjects = nullptr; // id + 1 -> the container, weak values
    int containerObjectsRef = 0;
    LuaTable* liveValues = nullptr; // seq -> the value a vread/vwrite moved (holdLive)
    int liveRef = 0;
    bool liveHeld = false;
    LuaTable* freshTable = nullptr; // table -> the vpc it was created at, weak keys
    int freshRef = 0;
    std::unordered_map<HeapKey, int, HeapKeyHash> slotVregs;
    std::unordered_map<HeapKey, int, HeapKeyHash> upvalVregs;
    // A global variable, by name: read and written by GETGLOBAL/SETGLOBAL,
    // GETIMPORT, an index of an environment table, or rawget/rawset on one.
    std::unordered_map<std::string, int> globalVregs;
    // Closed upvalues and captured values, by the address of their value.
    std::unordered_map<const void*, UpHist> upvalHist;
    std::uint64_t upvalOrder = 0;
    std::map<std::pair<const void*, std::uint32_t>, std::pair<std::uint32_t, int>> bufferVregs;
    std::unordered_map<const Proto*, std::vector<ProtoRule>> protoRules;
    std::unordered_map<const Proto*, VpcRule> vpcRules;
    std::unordered_map<std::string, const Proto*> knownProtos;
    // The name of every prototype an entry came from, taken while it ran: a
    // decompile can come after the prototype is collected.
    std::unordered_map<const Proto*, std::string> protoNames;
    std::vector<PendingRule> pendingRules;
    std::unordered_set<const Proto*> fingerprinted;

    static int localRegister(const Proto* p, const std::string& name, int* startpc = nullptr, int* endpc = nullptr)
    {
        for (int i = 0; i < p->sizelocvars; ++i)
            if (p->locvars[i].varname && name == getstr(p->locvars[i].varname))
            {
                if (startpc)
                    *startpc = p->locvars[i].startpc;
                if (endpc)
                    *endpc = p->locvars[i].endpc;
                return p->locvars[i].reg;
            }
        return -1;
    }

    // Install every pending rule whose fingerprint matches `p`.
    void applyPending(const Proto* p, const PendingRule& pending)
    {
        if (!pending.fp.matches(p))
            return;
        if (pending.vpc)
        {
            VpcRule rule = pending.vpcRule;
            if (!pending.localName.empty())
                rule.index = localRegister(p, pending.localName);
            if (!pending.vfuncLocal.empty())
                rule.vfuncIndex = localRegister(p, pending.vfuncLocal);
            if (rule.index >= 0)
                vpcRules[p] = rule;
            return;
        }
        ProtoRule rule = pending.rule;
        if (!pending.localName.empty())
        {
            rule.index = localRegister(p, pending.localName, &rule.startpc, &rule.endpc);
            if (rule.what == 1 || rule.what == 3)
                rule.startpc = rule.endpc = -1; // an upvalue has no range
        }
        if (rule.index >= 0)
            protoRules[p].push_back(rule);
    }

    void checkFingerprints(const Proto* p)
    {
        if (pendingRules.empty() || !fingerprinted.insert(p).second)
            return;
        for (const PendingRule& pending : pendingRules)
            applyPending(p, pending);
    }

    void addPending(PendingRule pending)
    {
        for (const Proto* p : fingerprinted)
            applyPending(p, pending);
        pendingRules.push_back(std::move(pending));
    }

    // options({ only = {...} }): when not empty, only activations of these
    // virtual functions (the values the vpc rule's vfunction location holds)
    // make events. The others are tracked like everything else -- T-sym,
    // history -- so an event that depends on them still reaches into them;
    // none of their own instructions is one. The values are held by onlyRef,
    // so an address in the set cannot be reused by another object.
    std::unordered_set<const void*> onlyVfuncs;
    int onlyRef = LUA_NOREF;

    EntryLog output;
    std::size_t dropped = 0;

    std::vector<Exploration> explorations;
    // *** PROBES NEST. *** `spec` is the innermost; the probes it runs inside
    // wait here, each journaling only its own writes, and the inner one is
    // rolled back before its parent continues. Nothing is explored once per
    // address: a VM dispatches every virtual instruction through the same few
    // Luau instructions, so an address says nothing about which one it ran.
    Spec spec;
    std::vector<Spec> specStack;
    // The snapshots of the paths running now, outermost first: what they will
    // put back is in use (forEachTransient, and markPathRoots for the host's
    // collector).
    std::vector<const Snapshot*> openSnapshots;
    // Values a callback probe holds to put back on its function (its upvalues
    // and constants as they were): roots of the host's collector too.
    std::vector<const std::vector<TValue>*> pinnedValues;
    std::uint64_t explorationIds = 0;

    void enterSpec()
    {
        if (spec.active)
            specStack.push_back(std::move(spec));
        spec = Spec{};
    }
    void leaveSpec()
    {
        if (!specStack.empty())
        {
            spec = std::move(specStack.back());
            specStack.pop_back();
        }
        else
            spec = Spec{};
    }

    std::unordered_map<lua_CFunction, Builtin> builtins;
    // buffer.read*/write*: the accessor's name (readu32, writef64, ...).
    std::unordered_map<lua_CFunction, std::string> bufferOps;
    // A library function by its library name (buffer.create, table.sort):
    // how history names a callee.
    std::unordered_map<lua_CFunction, std::string> libraryNames;
    bool builtinsBuilt = false;
    std::unordered_set<lua_CFunction> extraPure;
    // C functions that read, store or call at once a function they are handed
    // and never keep it to call later: no callback probe (O5).
    std::unordered_set<lua_CFunction> neverCalls;
    // hookfunction / replaceclosure (1) and hookmetamethod (2): a redirect
    // hook of a function the environment exports is a C-symbolic event
    std::unordered_map<lua_CFunction, int> hookFunctions;
    Closure* stub = nullptr;
    int stubRef = 0;
    LuaTable* sink = nullptr;
    int sinkRef = 0;

    std::uint64_t frameSerial = 0;
    std::uint64_t pendingSerial = 0;

    bool profiling = false;
    std::unordered_map<const void*, TableProfile> tableProfiles;
    std::unordered_map<const Proto*, ProtoProfile> protoProfiles;
    LuaTable* profileObjects = nullptr; // id -> table, weak values
    int profileRef = 0;
    int nextProfileId = 0;

    std::uint64_t instructions = 0;
    std::uint64_t nodesCreated = 0;
    // chains maxhistory cut (cutHistory)
    std::uint64_t historyCuts = 0;
    std::uint64_t emitted = 0;
    // The result index of the symbol the last slot/heap read returned.
    std::uint16_t lastPart = 0;
    std::uint16_t lastHistPart = 0;
    // *** EVERY TABLE INDEX AND BUFFER BIT HAS A WRITE HISTORY TOO. *** Per
    // object: its id (T3, B1); per table slot: the write its value came from;
    // per buffer: its runs of bits and the writes they came from.
    std::unordered_map<HeapKey, SlotWrite, HeapKeyHash> slotWrites;
    std::unordered_map<const void*, ObjectInfo> objects;
    using BufferHists = std::unordered_map<const void*, BufferHist>;
    BufferHists bufferHist;
    std::size_t bufferRuns = 0;
    // The buffers with a history, weak keys: a buffer freed and replaced by
    // another at its address is gone from here, so the new one starts afresh.
    LuaTable* liveBuffers = nullptr;
    int liveBuffersRef = 0;
    std::vector<std::uint8_t> objectKinds{0}; // by id: 1 table, 2 buffer
    std::unordered_map<std::uint32_t, std::string> objectLabels; // ids of declared context
    std::uint64_t slotOrder = 0;
    // seq when the current instruction began: what it made is newer
    std::uint64_t instructionSeq = 0;
    // recordHistory's scratch lists, reused on every instruction
    std::vector<Operand> histOps;
    std::vector<std::pair<int, int>> histDests;

    // ---------------------------------------------------------------- memory

    // Bytes of one heap block holding `bytes` (the CRT's header and rounding).
    static std::uint64_t block(std::uint64_t bytes) { return bytes ? ((bytes + 15) & ~std::uint64_t(15)) + 16 : 0; }
    static std::uint64_t textBytes(const std::string& s) { return s.capacity() > 15 ? block(s.capacity() + 1) : 0; }
    template<typename Map>
    static std::uint64_t mapBytes(const Map& m, std::uint64_t valueBytes)
    {
        return block(m.bucket_count() * 2 * sizeof(void*)) + m.size() * block(2 * sizeof(void*) + valueBytes);
    }

    std::uint64_t entryBytes(const Entry& n) const
    {
        std::uint64_t bytes = block(n.operands.capacity() * sizeof(n.operands[0])) + block(n.parts.capacity() * sizeof(std::uint16_t))
                              + block(n.hist.capacity() * sizeof(Entry::HistRef)) + textBytes(n.label) + textBytes(n.value) + textBytes(n.slot)
                              + textBytes(n.keyText) + textBytes(n.text);
        for (const auto& operand : n.operands)
            bytes += textBytes(operand.second);
        return bytes;
    }

    std::vector<std::pair<const char*, std::uint64_t>> memoryBreakdown() const
    {
        std::vector<std::pair<const char*, std::uint64_t>> out;
        std::uint64_t nodeBytesNow = heapBlock(freeNodes.capacity() * sizeof(SymId));
        for (std::size_t id = 0; id < nodes.size(); ++id)
        {
            if (!nodes.held(id))
                nodeBytesNow += sizeof(void*);
            else
                nodeBytesNow += nodes[id].live ? nodeBytes(nodes[id]) : kSlotBytes + keptBytes(nodes[id]);
        }
        out.emplace_back("nodes", nodeBytesNow);
        out.emplace_back("historyreadin", store.readIn.bytes());
        out.emplace_back("historystore", mapBytes(store.pinned, 16) + mapBytes(store.pinnedStored, 16)
                                             + block(store.emitted.bucket_count() * 2 * sizeof(void*)) + store.emitted.size() * block(24));
        out.emplace_back("output", output.memory());
        out.emplace_back("heapshadows", mapBytes(heap, sizeof(HeapKey) + sizeof(HeapShadow)));
        std::uint64_t threadBytes = mapBytes(threads, sizeof(ThreadState));
        for (const auto& [thread, ts] : threads)
            threadBytes += block(ts.stack.capacity() * sizeof(Shadow)) + block(ts.pending.capacity() * sizeof(Pending))
                           + block(ts.frames.capacity() * sizeof(FrameInfo));
        out.emplace_back("threads", threadBytes);
        out.emplace_back("slots", mapBytes(slotWrites, sizeof(HeapKey) + sizeof(SlotWrite)));
        std::uint64_t bufferBytes = mapBytes(bufferHist, sizeof(BufferHist));
        for (const auto& [buffer, hist] : bufferHist)
            bufferBytes += hist.runs.size() * block(4 * sizeof(void*) + sizeof(BitRun) + 8) + mapBytes(hist.versions, 12);
        out.emplace_back("buffers", bufferBytes);
        std::uint64_t explorationBytes = explorations.capacity() * sizeof(Exploration);
        for (const Exploration& x : explorations)
        {
            explorationBytes += textBytes(x.ended) + textBytes(x.error) + block(x.trace.capacity() * sizeof(std::string));
            for (const std::string& line : x.trace)
                explorationBytes += textBytes(line);
        }
        out.emplace_back("explorations", explorationBytes);
        out.emplace_back("voided", mapBytes(voidedBySeq, 16));
        out.emplace_back("objects", mapBytes(objects, 16) + objectKinds.capacity());
        std::uint64_t profileBytes = mapBytes(tableProfiles, sizeof(TableProfile)) + mapBytes(protoProfiles, sizeof(ProtoProfile));
        out.emplace_back("profile", profileBytes);
        std::uint64_t containerBytes = containers.capacity() * sizeof(Container);
        for (const Container& c : containers)
            containerBytes += textBytes(c.label);
        out.emplace_back("containers", containerBytes);
        return out;
    }

    // ---------------------------------------------------------------- nodes

    SymId allocate()
    {
        if (!freeNodes.empty())
        {
            const SymId id = freeNodes.back();
            freeNodes.pop_back();
            if (!nodes.held(id))
            {
                nodes.take(id);
                --givenBack;
                return id;
            }
            const std::uint64_t kept = keptBytes(nodes[id]);
            freeKept = freeKept > kept ? freeKept - kept : 0;
            return id;
        }
        if (nodes.empty())
            nodes.emplace_back(); // id 0 means "no symbol"
        nodes.emplace_back();
        return static_cast<SymId>(nodes.size() - 1);
    }

    Node& node(SymId id) { return nodes[id]; }

    // *** HISTORY IS REFERENCE-COUNTED. ***
    //
    // An entry is kept while something refers to it: a later entry that read
    // it, or a register, table slot, buffer slot or upvalue whose current
    // state it is. When a write replaces a state nothing else refers to, that
    // state is destroyed, the entries it read lose a reference, and so on back
    // until an entry that is still referenced or still current: a chain of
    // writes nothing used is gone the moment its last reference goes. What an
    // instruction in flight holds (a pending call's arguments, a return being
    // passed back) is not counted: a zero-count entry is freed at the next
    // safe point, unless one of those still holds it.
    void ref(SymId id)
    {
        if (id && id < nodes.size() && nodes[id].live && nodes[id].refs < 255)
            ++nodes[id].refs;
    }

    void unref(SymId id)
    {
        if (!id || id >= nodes.size())
            return;
        Node& n = nodes[id];
        if (!n.live || n.refs == 255 || n.refs == 0)
            return;
        if (--n.refs == 0)
            queueZero(id);
    }

    void queueZero(SymId id)
    {
        Node& n = nodes[id];
        if (!n.queued)
        {
            n.queued = true;
            zeroCount.push_back(id);
        }
    }

    // Frees an entry: what it read loses a reference.
    void release(SymId id)
    {
        Node& n = nodes[id];
        if (!voidedBySeq.empty())
            voidedBySeq.erase(n.seq);
        if (!tsymStates.empty())
            tsymStates.erase(id);
        n.live = false;
        n.queued = false;
        for (const Operand& operand : n.operands)
        {
            unref(operand.sym);
            unref(operand.hist);
        }
        n.operands.clear();
        if (n.operands.capacity() > 4)
            n.operands.shrink_to_fit();
        n.label.clear();
        n.value.clear();
        n.slot.clear();
        n.refs = 0;
        freeKept += keptBytes(n);
        freeNodes.push_back(id);
    }

    // The references an instruction in flight holds.
    template<class F>
    void forEachTransient(F&& f)
    {
        // A thread's in-flight state, the live one or a snapshot's copy of it:
        // an exploration's snapshot is put back when the path ends, and what it
        // holds must not be freed while the path runs (O3: reclaim runs there).
        const auto eachOf = [&](const ThreadState& ts) {
            for (const Pending& p : ts.pending)
            {
                if (!p.valid)
                    continue;
                for (const WriteRec& w : p.writes)
                    f(w.sym);
                f(p.callNode);
                f(p.jccNode);
                for (SymId s : p.argSyms)
                    f(s);
                for (SymId s : p.resultSyms)
                    f(s);
                for (SymId s : p.mmArgs)
                    f(s);
                for (const auto& capture : p.captures)
                    f(capture.second);
                for (const auto& entry : p.tableSyms)
                    f(entry.second);
                for (const WriteRec& w : p.histWrites)
                    f(w.sym);
                f(p.histCall);
                f(p.inst.node);
                for (const auto& h : p.argHists)
                    f(h.first);
                for (const auto& h : p.mmHists)
                    f(h.first);
                for (const auto& c : p.captureHists)
                    f(std::get<1>(c));
                for (const Operand& o : p.sortReads)
                    f(o.hist);
            }
            for (SymId s : ts.ret.syms)
                f(s);
            for (const auto& h : ts.ret.hists)
                f(h.first);
            f(ts.cur.event);
            for (const CallbackProbe& probe : ts.cur.callbackProbes)
                f(probe.callNode);
        };
        for (auto& [thread, ts] : threads)
        {
            (void)thread;
            eachOf(ts);
        }
        // registrations held for a deferred callback, and the probes due
        for (const auto& [id, t] : traced)
            for (const DeferredCallback& d : t.callbacks)
                f(d.node);
        for (const CallbackProbe& probe : scReady)
            f(probe.callNode);
        for (const Snapshot* snap : openSnapshots)
            eachOf(snap->thread);
        for (const Operand& o : histOps)
        {
            f(o.sym);
            f(o.hist);
        }
    }

    // The safe point: free what reached zero, in a cascade. On an explored
    // path too (O3, owner 2026-10-13): what the path's snapshot and journals
    // hold is counted (take, journal) or in flight (forEachTransient covers the
    // snapshot), so what reaches zero there is the path's own garbage -- kept
    // until the path ended, a path that ran long grew the process by gigabytes.
    void reclaim()
    {
        if (zeroCount.size() < 4096)
            return;
        ++transientEpoch;
        forEachTransient([&](SymId id) {
            if (id && id < nodes.size())
                nodes[id].tmark = transientEpoch;
        });
        static const bool check = [] {
            // SYMBOLIC_RCCHECK: verify every count-zero free against a full trace
            char* value = nullptr;
            std::size_t length = 0;
            const bool set = _dupenv_s(&value, &length, "SYMBOLIC_RCCHECK") == 0 && value;
            std::free(value);
            return set;
        }();
        if (check)
        {
            // Debug: every entry about to be freed must be unreachable.
            ++epoch;
            std::vector<SymId> work;
            markRoots(work, false);
            traverse(work, false);
        }
        std::vector<SymId> later;
        for (const SymId id : heldZero)
            if (!nodes[id].queued && nodes[id].live)
            {
                nodes[id].queued = true;
                zeroCount.push_back(id);
            }
        heldZero.clear();
        for (std::size_t i = 0; i < zeroCount.size(); ++i)
        {
            const SymId id = zeroCount[i];
            Node& n = nodes[id];
            if (!n.queued)
                continue;
            n.queued = false;
            if (!n.live || n.refs != 0)
                continue;
            if (n.tmark == transientEpoch)
            {
                later.push_back(id);
                continue;
            }
            if (check && n.mark == epoch)
            {
                std::fprintf(stderr, "symbolic: reference count bug: #%llu (%s %s) is reachable at count 0\n",
                    static_cast<unsigned long long>(n.seq), kindName(n.kind), n.label.c_str());
                continue;
            }
            release(id);
            ++rcFreed;
        }
        zeroCount.clear();
        heldZero = std::move(later);
        ++reclaims;
        heldLast = heldZero.size();
    }

    void computeVpc(lua_State* L, ThreadState& ts)
    {
        Current& cur = ts.cur;
        if (cur.vpcComputed)
            return;
        cur.vpcComputed = true;
        if (vpcRules.empty())
            return;
        for (CallInfo* ci = L->ci; ci > L->base_ci; --ci)
        {
            if (!ttisfunction(ci->func))
                continue;
            Closure* cl = clvalue(ci->func);
            if (cl->isC)
                continue;
            const auto rule = vpcRules.find(cl->l.p);
            if (rule == vpcRules.end())
                continue;
            const auto readLocation = [&](int what, int index) -> const TValue* {
                if (what == 0)
                {
                    StkId slot = ci->base + index;
                    return slot < L->stack + L->stacksize ? slot : nullptr;
                }
                if (index < 0 || index >= cl->nupvalues)
                    return nullptr;
                const TValue* ur = &cl->l.uprefs[index];
                return ttisupval(ur) ? upvalue(ur)->v : ur;
            };
            if (const TValue* v = readLocation(rule->second.what, rule->second.index))
            {
                if (ttisnumber(v))
                {
                    cur.hasVpc = true;
                    cur.vpc = nvalue(v);
                }
                else if (ttisinteger(v))
                {
                    cur.hasVpc = true;
                    cur.vpc = static_cast<double>(v->value.l);
                }
            }
            cur.vfunc = cl;
            {
                const std::size_t depth = static_cast<std::size_t>(ci - L->base_ci);
                // A vpc frame the engine has not seen run -- it was already
                // running when the engine was enabled, and is suspended in the
                // C call (a pcall) that runs its interpreter -- gets its record
                // here, so its activation has a serial of its own rather than 0.
                if (depth >= ts.frames.size())
                    ts.frames.resize(depth + 1);
                {
                    FrameInfo& fi = ts.frames[depth];
                    const std::ptrdiff_t frameBase = ci->base - L->stack;
                    if (fi.serial == 0 || fi.closure != cl || fi.base != frameBase)
                    {
                        fi.serial = ++frameSerial;
                        fi.closure = cl;
                        fi.base = frameBase;
                    }
                }
                cur.vframe = ts.frames[depth].serial;
            }
            if (rule->second.vfuncWhat >= 0)
                if (const TValue* v = readLocation(rule->second.vfuncWhat, rule->second.vfuncIndex))
                    if (iscollectable(v))
                        cur.vfunc = v->value.gc;
            return;
        }
    }

    SymId newNode(lua_State* L, ThreadState& ts, Kind kind, std::vector<Operand> operands)
    {
        for (Operand& operand : operands)
            if (operand.lazy)
            {
                // A history node leaves a register reference, or a value with
                // nothing to collect, unrendered: most are never emitted, and
                // rendering every instruction's operands would be most of the
                // cost. Anything collectable is rendered while it is alive.
                if (kind == Kind::History && (operand.hist || !iscollectable(&operand.value)))
                    continue;
                if (!operand.sym)
                    operand.text = renderConcrete(L, ts, &operand.value);
                operand.lazy = false;
            }
        const SymId id = allocate();
        Node& n = nodes[id];
        n = Node{};
        n.operands = std::move(operands);
        finishNode(L, ts, id, kind);
        // a C-symbolic read: a fresh T-symbol, with the options' limits
        if (kind == Kind::VRead && (opt.tsymTransfers || opt.tsymCsyms))
            tsymPut(id, freshTsym());
        return id;
    }

    // *** A HISTORY NODE IS MADE ON EVERY INSTRUCTION, SO IT ALLOCATES NOTHING. ***
    // It takes the scratch list's buffer, operands and all, and the scratch
    // list takes the (empty) buffer the node kept from its previous life; the
    // label is short enough to stay inline.
    SymId newHistoryNode(lua_State* L, ThreadState& ts, const char* label)
    {
        const SymId id = allocate();
        Node& n = nodes[id];
        std::vector<Operand> previous = std::move(n.operands);
        n = Node{};
        n.operands = std::move(histOps);
        histOps = std::move(previous);
        histOps.clear();
        n.label = label;
        for (Operand& operand : n.operands)
            if (operand.lazy && (!operand.hist || operand.role == 1) && iscollectable(&operand.value))
            {
                // rendered while it is alive; a register reference or a plain
                // value waits until the node is emitted, if it ever is
                operand.text = renderConcrete(L, ts, &operand.value);
                operand.lazy = false;
            }
        finishNode(L, ts, id, Kind::History);
        ++historyNodes;
        return id;
    }

    void finishNode(lua_State* L, ThreadState& ts, SymId id, Kind kind)
    {
        computeVpc(L, ts);
        if (ts.cur.line < 0 && ts.cur.proto)
            ts.cur.line = luaG_getline(ts.cur.proto, ts.cur.pc);
        Node& n = nodes[id];
        n.live = true;
        n.seq = ++seq;
        n.kind = kind;
        const Current& cur = ts.cur;
        n.opcode = static_cast<std::uint8_t>(cur.opcode < 0 ? 0 : cur.opcode);
        n.insn = cur.insn;
        n.aux = cur.aux;
        n.proto = cur.proto;
        n.pc = cur.pc;
        n.address = cur.proto && cur.pc >= 0 && cur.pc < cur.proto->sizecode
            ? static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(cur.proto->code + cur.pc)) : 0;
        n.line = cur.line;
        n.thread = L;
        n.depth = cur.depth;
        n.frame = cur.depth >= 0 && cur.depth < static_cast<int>(ts.frames.size()) ? ts.frames[cur.depth].serial : 0;
        n.closure = cur.closure;
        n.hasVpc = cur.hasVpc;
        n.vpc = cur.vpc;
        n.vfunc = cur.vfunc;
        n.vframe = cur.vframe;
        if (cur.depth >= 0 && cur.depth < static_cast<int>(ts.frames.size()))
        {
            JccContext& scope = ts.frames[cur.depth].scope;
            if (scope.jcc && !scope.first)
            {
                // The first entry of a scope is one entry, whichever level
                // makes it: share it with the level the jump ran at.
                JccContext* owner = nullptr;
                if (scope.depth >= 0 && scope.depth < static_cast<int>(ts.frames.size()) && scope.depth != cur.depth
                    && ts.frames[scope.depth].serial == scope.frame && ts.frames[scope.depth].scope.jcc == scope.jcc)
                    owner = &ts.frames[scope.depth].scope;
                if (owner && owner->first)
                    scope.first = owner->first;
                else
                {
                    scope.first = n.seq;
                    if (owner)
                        owner->first = n.seq;
                }
            }
            n.jcc = scope.jcc;
            n.branch = scope.branch;
            n.jccFirst = scope.first;
            n.jccPc = scope.pc;
            n.scopePc = scope.target;
            n.jccDepth = scope.depth;
            n.jccFrame = scope.frame;
        }
        if (spec.active)
        {
            n.flags |= kSpeculative;
            n.exploration = spec.id;
        }
        std::uint32_t history = 0;
        for (const Operand& operand : n.operands)
        {
            // What was emitted already ends a walk, so it adds no length.
            const SymId from = operand.sym ? operand.sym : operand.hist;
            if (from && nodes[from].live && !nodes[from].concrete)
                history = std::max(history, nodes[from].history);
        }
        n.history = history + 1;
        const bool cut = opt.maxHistory && n.history > opt.maxHistory;
        if (cut && spec.active)
        {
            // On a path the chain behind is the run's, which a path must not
            // change: this node becomes the origin (a path is short).
            for (Operand& operand : n.operands)
                cutOperand(operand);
            n.history = 1;
        }
        for (const Operand& operand : n.operands)
        {
            ref(operand.sym);
            ref(operand.hist);
        }
        if (cut && !spec.active)
            for (int round = 0; round < 8 && nodes[id].history > opt.maxHistory; ++round)
                cutHistory(id);
        // Nothing refers to it yet: kept only if something comes to.
        queueZero(id);
        ++sinceGc;
        ++nodesCreated;
    }

    // An input made an origin: named by its entry's seq, linked no more.
    void cutOperand(Operand& operand)
    {
        const SymId from = operand.sym ? operand.sym : operand.hist;
        if (!from)
            return;
        operand.text = "#" + std::to_string(nodes[from].seq);
        operand.sym = 0;
        operand.hist = 0;
        operand.lazy = false;
    }

    // *** A CHAIN TOO DEEP LOSES ITS TAIL, NOT ITS HEAD. *** (owner,
    // 2026-10-12; E2) The node just made used to become the origin, so all of
    // the chain behind it went: the listing of a 99,999-step accumulation was
    // one vwrite of one origin. Now the chain is cut half of maxhistory back
    // from its newest node: the nodes there become origins -- their inputs
    // named by seq, as an origin's are, and let go so what is behind them can
    // be freed -- and the depths from them to the newest are counted again. A
    // walk then sees between half of maxhistory and maxhistory of the newest
    // entries, and the next cut is half of maxhistory away, so each costs its
    // length once.
    //
    // *** EVERY CHAIN IS CUT, NOT ONLY THE DEEPEST. *** (owner, 2026-10-13;
    // E9) The cut used to follow the deepest input alone and count again only
    // that path. A node fed by two chains -- acc = acc + i * 3: the
    // accumulator and the loop index -- kept the other chain's depth, stale and
    // still past the limit, so every node made after it cut again: up to eight
    // walks of maxhistory/2 nodes per instruction (6,600 instructions a second
    // on unknown-obfuscated's repro, 5,009 cuts where 0.9 s ran it whole
    // without the limit). Now everything within maxhistory/2 of the newest node
    // is visited, newest first -- an input is always older than the node made
    // from it, so a node's longest distance from the newest is final when it
    // is reached -- a node that far back becomes an origin, and every node
    // visited is counted again. The newest is then at most maxhistory/2 deep,
    // whatever fed it. A graph so wide that this would visit more than
    // 8 * maxhistory/2 nodes is cut where the visit stops.
    void cutHistory(SymId head)
    {
        const std::uint32_t keep = std::max<std::uint32_t>(1, opt.maxHistory / 2);
        const std::size_t budget = static_cast<std::size_t>(keep) * 8;
        const auto inputOf = [&](const Operand& operand) -> SymId {
            const SymId from = operand.sym ? operand.sym : operand.hist;
            return from && from < nodes.size() && nodes[from].live && !nodes[from].concrete ? from : 0;
        };
        // the longest distance from the head, and the nodes still to visit,
        // newest (highest seq) first
        std::unordered_map<SymId, std::uint32_t> distance{{head, 0}};
        std::vector<std::pair<std::uint64_t, SymId>> queue{{nodes[head].seq, head}};
        std::vector<SymId> visited; // newest first
        std::vector<SymId> origins;
        bool full = false;
        while (!queue.empty())
        {
            std::pop_heap(queue.begin(), queue.end());
            const SymId at = queue.back().second;
            queue.pop_back();
            visited.push_back(at);
            const std::uint32_t d = distance[at];
            bool origin = full || d + 1 >= keep;
            if (!origin)
            {
                std::size_t fresh = 0;
                for (const Operand& operand : nodes[at].operands)
                    if (const SymId from = inputOf(operand); from && distance.find(from) == distance.end())
                        ++fresh;
                if (distance.size() + fresh > budget)
                    full = origin = true;
            }
            if (origin)
            {
                origins.push_back(at);
                continue;
            }
            for (const Operand& operand : nodes[at].operands)
            {
                const SymId from = inputOf(operand);
                if (!from)
                    continue;
                const auto [it, added] = distance.emplace(from, d + 1);
                if (added)
                {
                    queue.emplace_back(nodes[from].seq, from);
                    std::push_heap(queue.begin(), queue.end());
                }
                else if (it->second < d + 1)
                {
                    it->second = d + 1;
                }
            }
        }
        std::vector<SymId> released;
        for (const SymId at : origins)
        {
            for (Operand& operand : nodes[at].operands)
            {
                if (operand.sym)
                    released.push_back(operand.sym);
                if (operand.hist)
                    released.push_back(operand.hist);
                cutOperand(operand);
            }
            nodes[at].history = 1;
        }
        // oldest first: each node's depth from its inputs, as newNode counts
        // it; an expanded node's inputs were all visited, so none is stale,
        // and an origin has none left, so it counts 1
        for (std::size_t i = visited.size(); i-- > 0;)
        {
            const SymId at = visited[i];
            std::uint32_t history = 0;
            for (const Operand& operand : nodes[at].operands)
                if (const SymId from = inputOf(operand))
                    history = std::max(history, nodes[from].history);
            nodes[at].history = history + 1;
        }
        for (const SymId id : released)
            unref(id);
        ++historyCuts;
    }

    // Returns whether the entry was kept (not past maxoutput).
    bool emit(const Node& n)
    {
        if (vipCapture)
            return captureEntry(makeEntry(n));
        ++emitted;
        if (opt.maxOutput && output.size() >= opt.maxOutput)
        {
            ++dropped;
            return false;
        }
        pushOutput(makeEntry(n));
        return true;
    }

    // symbolic.vip's capture: the entry as the output would have it
    bool captureEntry(Entry&& e)
    {
        e.thread = knownOutputThread(emitL);
        finishEntry(e);
        vipCapture->entries.push_back(std::move(e));
        return true;
    }

    // What a captured walk used up is let go, now its callback has seen it.
    void flushCapture(Capture& c)
    {
        for (const auto& [id, at] : c.unlink)
            if (id < nodes.size() && nodes[id].live && nodes[id].seq == at)
                for (Operand& operand : nodes[id].operands)
                {
                    unref(operand.hist);
                    operand.hist = 0;
                }
        c.unlink.clear();
    }

    // An event C-symbolized as ever, its walk recorded for the callback that
    // decides about it: the entries as the output has them, in walk order,
    // and its pathway indexing them (Capture's shape, symbolic.vip's).
    void concretizeMirrored(SymId id)
    {
        if (!id || !nodes[id].live)
            return;
        const std::uint64_t at = nodes[id].seq;
        Capture mirror;
        Capture* const outer = eventMirror;
        eventMirror = &mirror;
        concretize(id);
        eventMirror = outer;
        Capture c;
        c.walk = std::move(mirror.walk);
        for (PathStep& step : c.walk.steps)
        {
            // surfaced: as the output has it; past maxoutput: its copy
            if (step.status == 0 && step.output < output.size())
                if (const EntryPtr held = output.at(step.output); held && held->seq == step.seq)
                {
                    c.entries.push_back(*held);
                    step.output = c.entries.size() - 1;
                    continue;
                }
            if (step.status == 0 || step.status == 3)
            {
                c.entries.push_back(step.entry);
                step.output = c.entries.size() - 1;
                continue;
            }
            step.output = static_cast<std::size_t>(-1);
        }
        if (eventWalks.size() > 4096)
            eventWalks.clear(); // ones no callback came for
        eventWalks[at] = std::move(c);
    }

    // ------------------------------------------------- instance tracing

    bool scHidden(std::size_t index) const
    {
        if (scByIndex.empty())
            return false;
        const auto it = scByIndex.find(index);
        return it != scByIndex.end() && !scEvents[it->second - 1].converted;
    }

    // An entry the running SC walk emitted (kept: it is the output's last).
    void scMade(std::uint64_t entrySeq, bool kept)
    {
        scNodes[entrySeq].push_back(scWalk);
        scBySeq[entrySeq] = scWalk;
        if (kept && !vipCapture)
            scByIndex[output.size() - 1] = scWalk;
    }

    // A walk stopped at an entry already C-symbolized or emitted: a
    // C-symbolic walk C-symbolizes the SC events that made or used it; an SC
    // walk needs them, and uses it.
    void scMeet(std::uint64_t entrySeq)
    {
        if (scNodes.empty())
            return;
        const auto it = scNodes.find(entrySeq);
        if (it == scNodes.end())
            return;
        if (!scWalk)
        {
            const std::vector<std::uint32_t> list = it->second;
            for (const std::uint32_t sc : list)
                convertSc(sc);
            return;
        }
        bool mine = false;
        for (const std::uint32_t sc : it->second)
        {
            if (sc == scWalk)
                mine = true;
            else if (!scEvents[sc - 1].converted)
                scEvents[scWalk - 1].needs.push_back(sc);
        }
        if (!mine)
            it->second.push_back(scWalk);
    }

    void convertSc(std::uint32_t first)
    {
        if (!first || first > scEvents.size())
            return;
        std::vector<std::uint32_t> work{first};
        while (!work.empty())
        {
            const std::uint32_t s = work.back();
            work.pop_back();
            ScEvent& ev = scEvents[s - 1];
            if (ev.converted)
                continue;
            ev.converted = true;
            ++scConvertedCount;
            work.insert(work.end(), ev.needs.begin(), ev.needs.end());
            // its instance came from a C-symbolic event now: what was handed
            // to it waits no longer
            if (ev.instance)
                if (const auto t = traced.find(ev.instance); t != traced.end() && t->second.creation == s)
                    pendingRelease.push_back(ev.instance);
        }
    }

    // The instance an Instance userdata is, or a signal's.
    std::shared_ptr<void> instanceIn(const TValue* v, bool* signal = nullptr, std::string* signalName = nullptr) const
    {
        if (!gOracle || !v || !ttisuserdata(v))
            return {};
        Udata* u = uvalue(v);
        const void* mt = u->metatable;
        if (!mt)
            return {};
        if (mt == gOracle->instanceMetatable)
        {
            if (signal)
                *signal = false;
            return gOracle->instanceOf(u->data);
        }
        if (mt == gOracle->signalMetatable)
        {
            if (signal)
                *signal = true;
            std::string name;
            std::shared_ptr<void> owner = gOracle->signalOf(u->data, &name);
            if (signalName)
                *signalName = std::move(name);
            return owner;
        }
        return {};
    }

    InstState peekState(const std::shared_ptr<void>& inst) const
    {
        if (!inst)
            return InstState::None;
        if (gOracle->underGame(inst.get()))
            return InstState::Game;
        const auto it = traced.find(gOracle->idOf(inst.get()));
        if (it == traced.end())
            return InstState::None;
        const TracedInstance& t = it->second;
        if (t.gameKnown)
            return InstState::Game;
        if (t.createdConcrete || (t.creation && scEvents[t.creation - 1].converted))
            return InstState::Converted;
        return t.creation ? InstState::Monitored : InstState::None;
    }

    // As peekState; one the program made that is in `game` now has reached it.
    InstState stateOf(const std::shared_ptr<void>& inst)
    {
        const InstState state = peekState(inst);
        if (state == InstState::Game)
            if (const auto it = traced.find(gOracle->idOf(inst.get())); it != traced.end() && !it->second.gameKnown)
                reachedGame(it->first, it->second);
        return state;
    }

    // *** AN INSTANCE THAT REACHES `game` IS C-SYMBOLIC FROM THEN ON. *** Every
    // SC event about it is C-symbolized, and every function handed to it while
    // it waited is probed (releaseCallbacks).
    void reachedGame(std::uint64_t id, TracedInstance& t)
    {
        t.gameKnown = true;
        const std::vector<std::uint32_t> events = t.events;
        for (const std::uint32_t sc : events)
            convertSc(sc);
        pendingRelease.push_back(id);
    }

    // Every watched instance that reached `game` since the last look (a
    // parent changed); those that are gone are let go.
    void scanTraced(lua_State* L)
    {
        for (auto it = traced.begin(); it != traced.end();)
        {
            TracedInstance& t = it->second;
            const std::shared_ptr<void> inst = t.instance.lock();
            if (!inst)
            {
                dropCallbacks(L, t);
                it = traced.erase(it);
                continue;
            }
            if (!t.gameKnown && gOracle->underGame(inst.get()))
                reachedGame(it->first, t);
            ++it;
        }
    }

    void dropCallbacks(lua_State* L, TracedInstance& t)
    {
        for (DeferredCallback& d : t.callbacks)
        {
            unref(d.node);
            if (d.functionRef != LUA_NOREF)
                debuggerUnref(L, d.functionRef);
        }
        t.callbacks.clear();
    }

    // *** A CALLBACK HANDED OVER WHILE ITS INSTANCE WAS SC-SYMBOLIC. *** Once
    // the instance is C-symbolic, each one still connected is probed as if it
    // had just been handed over, and its registration is C-symbolized: the
    // registration resurfaces where it was made, with what the probe found.
    void releaseCallbacks(lua_State* L, TracedInstance& t)
    {
        std::vector<DeferredCallback> list = std::move(t.callbacks);
        t.callbacks.clear();
        const std::shared_ptr<void> inst = t.instance.lock();
        for (DeferredCallback& d : list)
        {
            bool active = false;
            TValue function{};
            if (inst && d.functionRef != LUA_NOREF)
            {
                lua_checkstack(L, 1);
                debuggerGetRef(L, d.functionRef);
                function = *luaA_toobject(L, -1);
                active = ttisfunction(&function) && gOracle->connected(L, inst.get(), d.member, d.signal, lua_topointer(L, -1));
                lua_pop(L, 1);
            }
            if (!active)
            {
                unref(d.node);
                if (d.functionRef != LUA_NOREF)
                    debuggerUnref(L, d.functionRef);
                continue;
            }
            convertSc(d.sc);
            if (d.walk && d.node && nodes[d.node].live)
                eventWalks[nodes[d.node].seq] = *d.walk;
            CallbackProbe probe;
            probe.function = function;
            probe.callNode = d.node; // its reference goes with it
            probe.argument = d.argument;
            probe.functionRef = d.functionRef;
            if (d.thread && threads.count(d.thread))
                probe.home = d.thread;
            scReady.push_back(probe);
        }
    }

    // A call's history entry as the event it is: a call of the method by name
    // (a namecall's callee is ":Method" already) with its receiver and
    // arguments, each with its history.
    SymId eventCallNode(lua_State* L, ThreadState& ts, Pending& P, const std::string& member)
    {
        const SymId id = P.histCall;
        if (!id || id >= nodes.size() || !nodes[id].live || nodes[id].concrete)
            return 0;
        Node& n = nodes[id];
        if (n.kind == Kind::History)
        {
            n.kind = Kind::Call;
            n.argCount = static_cast<int>(n.operands.size()) - 1;
            n.label = member;
            if (historyNodes)
                --historyNodes;
            // what it was called with, as values: a history entry leaves its
            // register operands unrendered (most are never output), and an
            // event shows them (the values are still where the call put them)
            for (Operand& operand : n.operands)
                if (operand.lazy && operand.text.empty() && !operand.sym)
                {
                    operand.text = renderConcrete(L, ts, &operand.value);
                    operand.lazy = false;
                }
            if (P.inst.creation && !n.operands.empty() && !n.operands[0].sym)
                n.operands[0].text = "Instance.new";
        }
        return id;
    }

    // An instance event: C-symbolic, or SC-symbolic about `instance`.
    std::uint32_t emitInstanceEvent(SymId node, bool sc, std::uint64_t instance, bool mirrored)
    {
        ++instanceEvents;
        if (!sc)
        {
            if (mirrored)
                concretizeMirrored(node);
            else
                concretize(node);
            return 0;
        }
        scEvents.push_back(ScEvent{nodes[node].seq, false, instance, {}});
        const std::uint32_t id = static_cast<std::uint32_t>(scEvents.size());
        const std::uint32_t outer = scWalk;
        scWalk = id;
        if (mirrored)
            concretizeMirrored(node);
        else
            concretize(node);
        scWalk = outer;
        return id;
    }

    // Whether the DataModel changed under `inst` -- it, or something in it --
    // since `mark`.
    static bool changedWithin(const void* inst, std::uint64_t mark)
    {
        const std::uint64_t end = gModelLogBase + gModelLog.size();
        for (std::uint64_t at = std::max(mark, gModelLogBase); at < end; ++at)
        {
            const ModelNote& note = gModelLog[static_cast<std::size_t>(at - gModelLogBase)];
            if (const std::shared_ptr<void> changed = note.instance.lock(); changed && gOracle->within(changed.get(), inst))
                return true;
            if (const std::shared_ptr<void> related = note.related.lock(); related && related.get() == inst)
                return true;
        }
        return false;
    }

    bool tracingInstances() const { return gOracle && opt.instances && !realMode; }

    int instanceCall(Pending& P, const Closure* callee, bool namecall, const TValue* methodKey,
        const std::vector<const TValue*>& argValues);
    bool hookCall(lua_State* L, Pending& P, const Closure* callee, const std::vector<const TValue*>& argValues);
    bool attachProbes(ThreadState& ts, InstanceOp& op, SymId node);
    void deferCallbacks(lua_State* L, InstanceOp& op, std::uint64_t id, SymId node, std::uint32_t sc);
    void instanceStore(lua_State* L, ThreadState& ts, Pending& P, const TValue* t, const TValue* key, const TValue* v,
        const Operand& tableOp, const Operand& keyOp, const Operand& valueOp);
    void instanceBefore(lua_State* L, ThreadState& ts, Pending& P);
    void instanceAfter(lua_State* L, ThreadState& ts, Pending& P);
    void instanceStep(lua_State* L, ThreadState& ts, bool afterProcess);

    void pushOutput(Entry&& e)
    {
        e.thread = outputThreadOf(emitL);
        output.memoryBytes = opt.outputMemory;
        output.writeBufferBytes = opt.outputWriteBuffer;
        output.segmentBytes = opt.outputSegment;
        output.readInBytes = opt.outputReadIn;
        if (!output.directory)
        {
            output.directory = [this] { return spillDirectory(); };
            output.finish = [this](Entry& entry) { finishEntry(entry); };
        }
        output.push_back(e);
    }

    // A node as an output entry, as it is now.
    Entry makeEntry(const Node& n)
    {
        if (n.proto && !protoNames.count(n.proto))
            protoNames.emplace(n.proto, n.proto->debugname ? getstr(n.proto->debugname) : "");
        Entry e;
        e.seq = n.seq;
        e.kind = n.kind;
        e.flags = n.flags;
        e.insn = n.insn;
        e.aux = n.aux;
        e.proto = n.proto;
        e.pc = n.pc;
        e.address = n.address;
        e.line = n.line;
        e.frame = n.frame;
        e.hasVpc = n.hasVpc;
        e.vpc = n.vpc;
        e.vfunc = n.vfunc;
        e.vframe = n.vframe;
        e.exploration = n.exploration;
        e.label = n.label;
        e.value = n.value;
        e.container = n.container;
        e.taken = n.taken;
        e.calleeFrame = n.calleeFrame;
        e.argCount = n.argCount;
        e.dest = n.dest;
        e.destVersion = n.destVersion;
        e.destFrame = n.destFrame;
        e.object = n.object;
        e.objectVersion = n.objectVersion;
        if (n.object)
            e.slot = slotText(n);
        if ((n.kind == Kind::VRead || n.kind == Kind::VWrite) && (n.slotKind == 1 || n.slotKind == 3 || n.slotKind == 4))
        {
            e.keyKind = n.slotKind;
            e.keyNumber = n.slotNumber;
            if (n.slotKind == 3)
                e.keyText = n.slot;
        }
        e.operands.reserve(n.operands.size());
        for (const Operand& operand : n.operands)
        {
            Entry::HistRef ref;
            ref.reg = operand.role == 1 ? -1 : operand.reg;
            ref.version = operand.version;
            ref.role = operand.role;
            if (!operand.sym && operand.hist && nodes[operand.hist].live)
                ref.seq = nodes[operand.hist].seq;
            std::uint64_t first = operand.sym && nodes[operand.sym].live ? nodes[operand.sym].seq : 0;
            if (operand.spilled)
            {
                if (operand.spilledSym)
                    first = operand.spilledSeq;
                else
                    ref.seq = operand.spilledSeq;
            }
            e.operands.emplace_back(first, operandText(operand));
            e.parts.push_back(operand.part);
            e.hist.push_back(ref);
        }
        return e;
    }

    // What an entry derives from its bytes and its symbol information.
    void finishEntry(Entry& e) const
    {
        e.opcode = static_cast<std::uint8_t>(LUAU_INSN_OP(e.insn));
        if (e.kind == Kind::Jcc)
        {
            const JumpShape shape = jumpShapeOf(e.insn, e.pc);
            e.target = shape.target;
            e.fallthrough = shape.fallthrough;
        }
        e.owner = e.container >= 0 && e.container < static_cast<int>(containers.size()) ? containers[static_cast<std::size_t>(e.container)].owner : nullptr;
        e.text = formatText(e);
    }

    // An input as text: its own text, a value rendered now, an object slot
    // (T3[13]) or a register state (R5[2]).
    std::string operandText(const Operand& operand)
    {
        std::string text = operand.text;
        if (operand.lazy && ((!operand.hist && !operand.spilled) || operand.role == 1))
            text = renderOperandValue(&operand.value);
        if (operand.role == 1)
            text = (operand.object ? objectName(operand.object) : std::string()) + "[" + text + "]";
        if (text.empty() && operand.reg >= 0)
            text = registerName(operand.reg, operand.version);
        return text;
    }

    static std::string registerName(int reg, int version)
    {
        std::string name = "R" + std::to_string(reg);
        if (version >= 0)
            name += "[" + std::to_string(version) + "]";
        return name;
    }

    static std::string operandRef(const std::pair<std::uint64_t, std::string>& operand)
    {
        if (operand.first)
            return "#" + std::to_string(operand.first);
        return operand.second.empty() ? "?" : operand.second;
    }

    static std::string formatText(const Entry& e)
    {
        std::string text = formatLuauAssemblyInstruction(e.insn, e.aux);
        std::string note;
        const auto joined = [&](std::size_t from) {
            std::string out;
            for (std::size_t i = from; i < e.operands.size(); ++i)
                out += (i == from ? "" : ", ") + operandRef(e.operands[i]);
            return out;
        };
        switch (e.kind)
        {
        case Kind::VRead:
            note = "read " + e.label + " = " + e.value;
            break;
        case Kind::VWrite:
            note = "write " + e.label + " := " + (e.operands.empty() ? "?" : operandRef(e.operands.back())) + " (" + e.value + ")";
            break;
        case Kind::Call:
            note = "call " + (e.operands.empty() ? std::string("?") : operandRef(e.operands[0])) + "(" + joined(1) + ")";
            if (!e.label.empty())
                note += " -> " + e.label;
            break;
        case Kind::Jcc:
            note = "if (" + joined(0) + ") " + (e.taken == 1 ? "jumps" : e.taken == 0 ? "falls through" : "?");
            break;
        case Kind::Return:
            note = "return " + joined(0);
            break;
        default:
            note = joined(0);
            if (!e.label.empty())
                note = e.label + " " + note;
            break;
        }
        return text + " ; " + note;
    }

    // A step of the walk being recorded: where the entry went, or a copy.
    void recordStep(Walk& walk, const Node& n, bool kept, std::uint8_t status)
    {
        PathStep step;
        step.seq = n.seq;
        if (kept)
            step.output = vipCapture ? vipCapture->entries.size() - 1 : output.size() - 1;
        else
        {
            step.entry = makeEntry(n);
            finishEntry(step.entry);
        }
        step.status = kept ? 0 : status == 0 ? 3 : status;
        walk.steps.push_back(std::move(step));
    }

    void recordStep(Walk& walk, const Spilled& r, bool kept, std::uint8_t status)
    {
        PathStep step;
        step.seq = r.seq;
        if (kept)
            step.output = vipCapture ? vipCapture->entries.size() - 1 : output.size() - 1;
        else
        {
            step.entry = makeEntry(r);
            finishEntry(step.entry);
        }
        step.status = kept ? 0 : status == 0 ? 3 : status;
        walk.steps.push_back(std::move(step));
    }

    // The walk is done: its event is marked, and a callback will have it.
    void finishWalk(Walk& walk, std::uint64_t rootSeq)
    {
        if (vipCapture)
        {
            walk.root = rootSeq;
            vipCapture->walk = std::move(walk);
            return;
        }
        if (eventMirror)
        {
            eventMirror->walk = walk;
            eventMirror->walk.root = rootSeq;
        }
        if (rootSeq)
            if (const std::size_t at = output.find(rootSeq); at != EntryLog::npos)
                output.edit(at, [](Entry& entry) { entry.root = true; });
        if (callbackRef != LUA_NOREF && !walk.steps.empty())
        {
            walk.root = rootSeq;
            walks.push_back(std::move(walk));
        }
    }

    // The history a walk used up, let go now its callback has seen it.
    void flushUnlinks()
    {
        for (const auto& [id, at] : deferredUnlink)
            if (id < nodes.size() && nodes[id].live && nodes[id].seq == at)
                for (Operand& operand : nodes[id].operands)
                {
                    unref(operand.hist);
                    operand.hist = 0;
                }
        deferredUnlink.clear();
    }

    void concretize(SymId root)
    {
        if (!onlyVfuncs.empty() && root)
        {
            const Node& r = nodes[root];
            if (r.vfunc && !onlyVfuncs.count(r.vfunc))
                return;
        }
        chargeEvent(root);
        if (anyPoison)
        {
            concretizePoisoned(root);
            return;
        }
        // a capture (symbolic.vip) records its walk too, and a mirror (an event
        // a callback decides about); only a capture and the level's callback
        // keep the history they used up until they have seen it -- a mirror's
        // callback is handed copies
        const bool recording = vipCapture || eventMirror || callbackRef != LUA_NOREF;
        const bool deferUnlink = vipCapture || callbackRef != LUA_NOREF;
        const std::uint64_t rootSeq = root && nodes[root].live && !nodes[root].concrete ? nodes[root].seq : 0;
        Walk walk;
        // *** HISTORY ON DISK IS WALKED WHERE IT IS MET. *** (owner,
        // 2026-10-14: "accesses can wait for it to be read back to ram") One
        // stack of what is left to walk -- an entry in memory, or where one is
        // on disk -- so the walk takes the same steps in the same order
        // wherever the history is. It used to walk what was in memory first
        // and the disk afterwards: the same entries, in another order.
        struct Step
        {
            SymId id = 0;
            std::uint64_t stored = 0;
        };
        std::vector<Step> work{{root, 0}};
        while (!work.empty())
        {
            const Step step = work.back();
            work.pop_back();
            if (step.stored)
            {
                const std::uint64_t at = step.stored;
                if (!store.emitted.insert(at).second)
                {
                    if (const auto sc = scStoredAt.find(at); sc != scStoredAt.end())
                        scMeet(sc->second);
                    continue;
                }
                Spilled record;
                const bool loaded = loadSpilled(at, record);
                if (!loaded || record.concrete || output.contains(record.seq))
                {
                    if (loaded)
                        scMeet(record.seq);
                    continue;
                }
                const bool kept = emitSpilled(record);
                if (scWalk)
                {
                    scMade(record.seq, kept);
                    scStoredAt[at] = record.seq;
                }
                if (recording)
                    recordStep(walk, record, kept, 0);
                for (const SpilledOperand& operand : record.operands)
                {
                    if (operand.link)
                        work.push_back({0, operand.link});
                    else if (operand.linkPinned)
                    {
                        const auto inMemory = store.pinned.find(operand.linkSeq);
                        if (inMemory != store.pinned.end() && nodes[inMemory->second].live && nodes[inMemory->second].seq == operand.linkSeq)
                            work.push_back({inMemory->second, 0});
                        else if (const auto onDisk = store.pinnedStored.find(operand.linkSeq); onDisk != store.pinnedStored.end())
                            work.push_back({0, onDisk->second});
                    }
                }
                continue;
            }
            const SymId id = step.id;
            if (!id)
                continue;
            Node& n = nodes[id];
            if (!n.live)
                continue;
            if (n.concrete)
            {
                scMeet(n.seq);
                continue;
            }
            n.concrete = true;
            const bool kept = emit(n);
            if (scWalk)
                scMade(n.seq, kept);
            if (recording)
                recordStep(walk, n, kept, 0);
            if (deferUnlink)
                (vipCapture ? vipCapture->unlink : deferredUnlink).emplace_back(id, n.seq);
            for (Operand& operand : n.operands)
            {
                // A T-sym operand's own node, or else the history of the
                // register it was read from: every value is followed back to
                // where it began, not only the virtual ones.
                if (operand.sym)
                    work.push_back({operand.sym, 0});
                else if (operand.hist)
                    work.push_back({operand.hist, 0});
                else if (operand.spilled)
                    work.push_back({0, operand.spilled});
                // *** C-SYMBOLIZED HISTORY IS NOT USED AGAIN. *** Its entries
                // are in the output now; a later walk that reaches this node
                // stops here, so the branch behind it is let go -- after the
                // level's callback has seen the walk, when it has one.
                if (!deferUnlink)
                {
                    unref(operand.hist);
                    operand.hist = 0;
                }
            }
        }
        finishWalk(walk, rootSeq);
    }

    // *** A VOIDED HISTORY INDEX SPLITS A WALK (symbolic.history_void). ***
    // (owner, 2026-10-12, replacing rh_poison)
    //
    // What the walk reaches without passing a voided write is its NEAR side --
    // the event and what was computed between the voided write and it; what it
    // reaches only past one is that write's FAR side -- the history before
    // that index. The walk still goes to the end of everything and uses all of
    // it up (a later walk stops there, as at anything C-symbolized), but only
    // this surfaces:
    //   mode 0  nothing of the walk;
    //   mode 1  the history before the voided write, without the event;
    //   mode 2  the same, with the event.
    // The voided write itself never surfaces, nor anything between it and the
    // event. Several met: a mode 0 anywhere voids the whole walk; a far side
    // surfaces unless another voided write lies behind it (then only the
    // farthest one's does); the event only when every voided write met is
    // mode 2.
    //
    // *** A FORGOTTEN INDEX ENDS ITS BRANCH (symbolic.history_forget). *** The
    // write is voided like any, and the walk goes no further back on that
    // branch: nothing behind it is walked, used up or surfaced by this walk,
    // and the history it held on to is let go.
    void concretizePoisoned(SymId root)
    {
        const bool recording = vipCapture || eventMirror || callbackRef != LUA_NOREF;
        const bool deferUnlink = vipCapture || callbackRef != LUA_NOREF;
        const std::uint64_t rootSeq = root && nodes[root].live && !nodes[root].concrete ? nodes[root].seq : 0;
        Walk walk;
        // what is left to walk: an entry in memory, or where one is on disk,
        // in one stack, so history on disk is walked where it is met (as in
        // concretize)
        struct Step
        {
            SymId id = 0;
            std::uint64_t stored = 0;
        };
        struct Region
        {
            bool allowed = true;  // the poison that opened it lets it surface
            bool blocked = false; // a poison it met voids it
            std::vector<Step> work;
        };
        struct Visit
        {
            SymId id = 0;               // in memory, or
            std::size_t record = 0;     // records[record - 1], on disk
            int region = -1;            // -1: a voided write, -2: a forgotten one
        };
        std::vector<Region> regions(1);
        regions[0].work.push_back({root, 0});
        bool voidAll = false;      // a mode 0 was met
        bool eventAllowed = true;  // every voided write met is mode 2
        std::vector<Visit> visits;
        std::vector<Spilled> records;
        std::vector<SymId> unlink;
        std::unordered_map<SymId, std::uint8_t> metNode;
        std::unordered_map<std::uint64_t, std::uint8_t> metStored;
        // (modes as stored: 1-3 are history_void's 0-2)
        const auto meet = [&](int r, std::uint8_t mode) {
            regions[static_cast<std::size_t>(r)].blocked = true; // the side in front of it never surfaces
            voidAll = voidAll || mode == 1;
            eventAllowed = eventAllowed && mode == 3;
        };
        const auto open = [&](std::uint8_t mode) {
            Region next;
            next.allowed = mode != 1;
            regions.push_back(std::move(next));
            return static_cast<int>(regions.size() - 1);
        };
        for (std::size_t r = 0; r < regions.size(); ++r)
        {
            while (!regions[r].work.empty())
            {
                const Step step = regions[r].work.back();
                regions[r].work.pop_back();
                if (step.stored)
                {
                    const std::uint64_t at = step.stored;
                    if (const auto met = metStored.find(at); met != metStored.end())
                    {
                        meet(static_cast<int>(r), met->second);
                        continue;
                    }
                    if (!store.emitted.insert(at).second)
                    {
                        if (const auto sc = scStoredAt.find(at); sc != scStoredAt.end())
                            scMeet(sc->second);
                        continue;
                    }
                    Spilled record;
                    const bool loaded = loadSpilled(at, record);
                    if (!loaded || record.concrete || output.contains(record.seq))
                    {
                        if (loaded)
                            scMeet(record.seq);
                        continue;
                    }
                    const std::uint8_t mode = poisonOf(record);
                    if (mode == kForget)
                    {
                        records.push_back(std::move(record));
                        visits.push_back({0, records.size(), -2});
                        continue;
                    }
                    int into = static_cast<int>(r);
                    if (mode)
                    {
                        metStored.emplace(at, mode);
                        meet(static_cast<int>(r), mode);
                        into = open(mode);
                    }
                    for (const SpilledOperand& operand : record.operands)
                    {
                        Region& target = regions[static_cast<std::size_t>(into)];
                        if (operand.link)
                            target.work.push_back({0, operand.link});
                        else if (operand.linkPinned)
                        {
                            const auto inMemory = store.pinned.find(operand.linkSeq);
                            if (inMemory != store.pinned.end() && nodes[inMemory->second].live && nodes[inMemory->second].seq == operand.linkSeq)
                                target.work.push_back({inMemory->second, 0});
                            else if (const auto onDisk = store.pinnedStored.find(operand.linkSeq); onDisk != store.pinnedStored.end())
                                target.work.push_back({0, onDisk->second});
                        }
                    }
                    records.push_back(std::move(record));
                    visits.push_back({0, records.size(), mode ? -1 : static_cast<int>(r)});
                    continue;
                }
                const SymId id = step.id;
                if (!id)
                    continue;
                Node& n = nodes[id];
                if (!n.live)
                    continue;
                if (n.concrete)
                {
                    if (const auto met = metNode.find(id); met != metNode.end())
                        meet(static_cast<int>(r), met->second);
                    else
                        scMeet(n.seq);
                    continue;
                }
                n.concrete = true;
                const std::uint8_t mode = poisonOf(n);
                if (mode == kForget)
                {
                    visits.push_back({id, 0, -2});
                    unlink.push_back(id);
                    continue;
                }
                int into = static_cast<int>(r);
                if (mode)
                {
                    metNode.emplace(id, mode);
                    meet(static_cast<int>(r), mode);
                    into = open(mode);
                }
                visits.push_back({id, 0, mode ? -1 : static_cast<int>(r)});
                Region& target = regions[static_cast<std::size_t>(into)];
                for (const Operand& operand : n.operands)
                {
                    if (operand.sym)
                        target.work.push_back({operand.sym, 0});
                    else if (operand.hist)
                        target.work.push_back({operand.hist, 0});
                    else if (operand.spilled)
                        target.work.push_back({0, operand.spilled});
                }
                unlink.push_back(id);
            }
        }
        for (const Visit& visit : visits)
        {
            bool surfaced = !voidAll && visit.region >= 0 && regions[static_cast<std::size_t>(visit.region)].allowed
                && !regions[static_cast<std::size_t>(visit.region)].blocked;
            // the event itself: with the near side, or by every voided write met
            if (!voidAll && visit.region == 0 && visit.id == root && eventAllowed)
                surfaced = true;
            const std::uint8_t status = visit.region == -2 ? 4 : visit.region < 0 ? 2 : 1;
            if (!surfaced)
            {
                ++voided;
                if (visit.id)
                {
                    nodes[visit.id].flags |= kVoided;
                    voidedBySeq[nodes[visit.id].seq] = visit.id;
                }
                if (recording)
                {
                    if (visit.id)
                        recordStep(walk, nodes[visit.id], false, status);
                    else
                        recordStep(walk, records[visit.record - 1], false, status);
                }
                continue;
            }
            const bool kept = visit.id ? emit(nodes[visit.id]) : emitSpilled(records[visit.record - 1]);
            if (scWalk)
                scMade(visit.id ? nodes[visit.id].seq : records[visit.record - 1].seq, kept);
            if (recording)
            {
                if (visit.id)
                    recordStep(walk, nodes[visit.id], kept, 0);
                else
                    recordStep(walk, records[visit.record - 1], kept, 0);
            }
        }
        // Used up, surfaced or not: the branches behind them are let go (only
        // now -- an entry's history references are read when it is emitted;
        // and with a callback, only once it has seen the walk).
        for (const SymId id : unlink)
        {
            if (deferUnlink)
            {
                (vipCapture ? vipCapture->unlink : deferredUnlink).emplace_back(id, nodes[id].seq);
                continue;
            }
            for (Operand& operand : nodes[id].operands)
            {
                unref(operand.hist);
                operand.hist = 0;
            }
        }
        finishWalk(walk, rootSeq);
    }

    // ---------------------------------------------------- graph collection

    void markSym(SymId id, std::vector<SymId>& work)
    {
        if (id && id < nodes.size() && nodes[id].live && nodes[id].mark != epoch)
        {
            nodes[id].mark = epoch;
            work.push_back(id);
        }
    }

    void collect()
    {
        const auto started = std::chrono::steady_clock::now();
        struct Timed
        {
            double& total;
            std::chrono::steady_clock::time_point started;
            ~Timed() { total += std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(); }
        } timed{gcSeconds, started};
        ++epoch;
        std::vector<SymId> work;
        markRoots(work, true);
        // what a register, slot or instruction in flight holds directly stays
        // in memory: those references are not rewritten
        for (const SymId id : work)
            nodes[id].rootMark = epoch;
        const bool storing = opt.spill && opt.memory;
        traverse(work, !storing);
        std::size_t live = 0;
        std::uint64_t bytes = 0;
        for (std::size_t id = 1; id < nodes.size(); ++id)
        {
            Node& n = nodes[id];
            if (!n.live)
                continue;
            if (n.mark == epoch)
            {
                ++live;
                bytes += nodeBytes(n);
                continue;
            }
            release(static_cast<SymId>(id));
        }
        liveAfterGc = live;
        liveBytes = bytes;
        sinceGc = 0;
        if (storing)
        {
            storeOldest();
            giveBackSlots(opt.memory / 5 * 4);
            // Still past nine tenths, it is all held (in registers, slots,
            // instructions in flight): not again until it grows a tenth more.
            // Measured after the free slots were given back -- counting them,
            // the trigger rose with every collection and never came down.
            const std::uint64_t now = historyBytes();
            memoryCollectAt = now >= opt.memory / 10 * 9 ? now + opt.memory / 10 : 0;
        }
    }

    // A slot: the deque holds each entry in a heap block of its own, and the
    // pointer to it.
    static constexpr std::uint64_t kSlotBytes = ((sizeof(Node) + 15) & ~std::size_t(15)) + 16 + sizeof(void*);

    // An entry's bytes: its slot and every heap block it holds.
    std::uint64_t nodeBytes(const Node& n) const
    {
        std::uint64_t bytes = kSlotBytes + heapBlock(n.operands.capacity() * sizeof(Operand)) + heapText(n.label) + heapText(n.value) + heapText(n.slot);
        for (const Operand& operand : n.operands)
            bytes += heapText(operand.text);
        return bytes;
    }

    // What a free slot keeps for the entry that will reuse it.
    static std::uint64_t keptBytes(const Node& n)
    {
        return heapBlock(n.operands.capacity() * sizeof(Operand)) + heapText(n.label) + heapText(n.value) + heapText(n.slot);
    }

    // What history holds in memory: the live entries, and the free slots
    // kept for the next ones with what they keep (a slot given back: its
    // pointer).
    std::uint64_t historyBytes() const
    {
        return liveBytes + (freeNodes.size() - givenBack) * kSlotBytes + givenBack * sizeof(void*) + freeKept
            + heapBlock(freeNodes.capacity() * sizeof(SymId));
    }

    // Free slots give their blocks back until history is at `target`: those
    // the free list reuses last (its front) first.
    void giveBackSlots(std::uint64_t target)
    {
        for (std::size_t i = 0; i < freeNodes.size() && historyBytes() > target; ++i)
        {
            const SymId id = freeNodes[i];
            if (!nodes.held(id))
                continue;
            const std::uint64_t kept = keptBytes(nodes[id]);
            freeKept = freeKept > kept ? freeKept - kept : 0;
            nodes.giveBack(id);
            ++givenBack;
        }
    }

    // *** THE OLDEST HISTORY GOES TO DISK. *** When history is past four
    // fifths of its memory, the oldest entries no register, slot or
    // instruction in flight holds directly are written out, oldest first,
    // until it is back to three fifths; the entries that read them now hold a
    // disk reference.
    void storeOldest()
    {
        const std::uint64_t target = opt.memory / 5 * 3;
        if (historyBytes() <= opt.memory / 5 * 4 || liveBytes <= target)
            return;
        const std::uint64_t excess = liveBytes - target;
        std::vector<SymId> candidates;
        for (std::size_t id = 1; id < nodes.size(); ++id)
        {
            const Node& n = nodes[id];
            if (n.live && n.mark == epoch && n.rootMark != epoch)
                candidates.push_back(static_cast<SymId>(id));
        }
        std::sort(candidates.begin(), candidates.end(), [&](SymId a, SymId b) { return nodes[a].seq < nodes[b].seq; });
        std::unordered_map<SymId, std::pair<std::uint64_t, std::uint64_t>> written;
        std::uint64_t freed = 0;
        for (const SymId id : candidates)
        {
            if (freed >= excess)
                break;
            const Node& n = nodes[id];
            // An input still in memory (a register's current state, say) is
            // pinned: the record names it by seq, and it is kept -- counted
            // as referenced -- until it goes to disk itself.
            for (const Operand& operand : n.operands)
                for (const SymId from : {operand.sym, operand.hist})
                    if (from && !written.count(from) && nodes[from].live && store.pinned.emplace(nodes[from].seq, from).second)
                        ref(from);
            const std::uint64_t at = writeSpilled(n, written);
            if (!at)
                break; // the disk refused: keep the rest in memory
            written.emplace(id, std::make_pair(at, n.seq));
            freed += nodeBytes(n);
            const auto wasPinned = store.pinned.find(n.seq);
            if (wasPinned != store.pinned.end())
            {
                store.pinned.erase(wasPinned);
                store.pinnedStored[n.seq] = at;
            }
        }
        if (written.empty())
            return;
        // Every entry still in memory that read one of them now holds where
        // it is on disk instead.
        for (std::size_t id = 1; id < nodes.size(); ++id)
        {
            Node& n = nodes[id];
            if (!n.live || written.count(static_cast<SymId>(id)))
                continue;
            for (Operand& operand : n.operands)
            {
                const auto viaSym = operand.sym ? written.find(operand.sym) : written.end();
                const auto viaHist = operand.hist ? written.find(operand.hist) : written.end();
                const auto it = viaSym != written.end() ? viaSym : viaHist;
                if (it == written.end())
                    continue;
                operand.spilled = it->second.first;
                operand.spilledSeq = it->second.second;
                operand.spilledSym = viaSym != written.end();
                operand.sym = 0;
                operand.hist = 0;
            }
        }
        for (const auto& [id, where] : written)
        {
            (void)where;
            Node& n = nodes[id];
            if (!voidedBySeq.empty())
                voidedBySeq.erase(n.seq);
            n.live = false;
            n.queued = false;
            n.refs = 0;
            n.operands.clear();
            if (n.operands.capacity() > 4)
                n.operands.shrink_to_fit();
            n.label.clear();
            n.value.clear();
            n.slot.clear();
            freeKept += keptBytes(n);
            freeNodes.push_back(id);
        }
        liveBytes = liveBytes > freed ? liveBytes - freed : 0;
        // what is left is fewer entries too: an entry's size (liveBytes /
        // liveAfterGc, what the next collection is timed by) is not halved
        liveAfterGc = liveAfterGc > written.size() ? liveAfterGc - written.size() : 0;
    }

    // Appends an entry to the segment being written; 0 if the disk refused.
    std::uint64_t writeSpilled(const Node& n, const std::unordered_map<SymId, std::pair<std::uint64_t, std::uint64_t>>& written)
    {
        ByteWriter w;
        w.put<std::uint64_t>(n.seq);
        w.put<std::uint8_t>(static_cast<std::uint8_t>(n.kind));
        w.put<std::uint8_t>(n.flags);
        w.put<std::uint8_t>(n.branch);
        w.put<std::uint8_t>(n.opcode);
        w.put<std::uint8_t>(n.concrete ? 1 : 0);
        w.put<std::uint8_t>(n.poison);
        w.put<std::uint32_t>(n.insn);
        w.put<std::uint32_t>(n.aux);
        w.put<std::uint64_t>(reinterpret_cast<std::uintptr_t>(n.proto));
        w.put<std::uint64_t>(reinterpret_cast<std::uintptr_t>(n.thread));
        w.put<std::uint64_t>(reinterpret_cast<std::uintptr_t>(n.closure));
        w.put<std::uint64_t>(reinterpret_cast<std::uintptr_t>(n.vfunc));
        w.put<std::uint64_t>(reinterpret_cast<std::uintptr_t>(
            n.container >= 0 && n.container < static_cast<int>(containers.size()) ? containers[n.container].owner : nullptr));
        w.put<std::uint64_t>(n.address);
        w.put<std::int32_t>(n.pc);
        w.put<std::int32_t>(n.line);
        w.put<std::int32_t>(n.depth);
        w.put<std::uint64_t>(n.frame);
        w.put<std::uint64_t>(n.vframe);
        w.put<std::uint8_t>(n.hasVpc ? 1 : 0);
        w.put<double>(n.vpc);
        w.put<std::uint64_t>(n.jcc);
        w.put<std::uint64_t>(n.jccFirst);
        w.put<std::uint64_t>(n.jccFrame);
        w.put<std::uint64_t>(n.exploration);
        w.put<std::uint64_t>(n.calleeFrame);
        w.put<std::uint64_t>(n.destFrame);
        w.put<std::int32_t>(n.jccPc);
        w.put<std::int32_t>(n.scopePc);
        w.put<std::int32_t>(n.jccDepth);
        w.put<std::int32_t>(n.container);
        w.put<std::int32_t>(n.taken);
        w.put<std::int32_t>(n.target);
        w.put<std::int32_t>(n.fallthrough);
        w.put<std::int32_t>(n.argCount);
        w.put<std::int16_t>(n.dest);
        w.put<std::int32_t>(n.destVersion);
        w.put<std::uint32_t>(n.object);
        w.put<std::int32_t>(n.objectVersion);
        w.str(n.object ? slotText(n) : std::string());
        w.put<std::uint8_t>(n.slotKind);
        w.put<double>(n.slotNumber);
        w.str(n.slotKind == 3 ? n.slot : std::string());
        w.str(n.label);
        w.str(n.value);
        w.put<std::uint16_t>(static_cast<std::uint16_t>(n.operands.size()));
        for (const Operand& operand : n.operands)
        {
            std::uint64_t link = operand.spilled;
            std::uint64_t linkSeq = operand.spilledSeq;
            bool linkSym = operand.spilledSym;
            bool linkPinned = false;
            for (const SymId from : {operand.sym, operand.hist})
                if (from)
                {
                    const auto it = written.find(from);
                    if (it != written.end())
                    {
                        link = it->second.first;
                        linkSeq = it->second.second;
                    }
                    else if (nodes[from].live)
                    {
                        link = 0;
                        linkSeq = nodes[from].seq;
                        linkPinned = true;
                    }
                    linkSym = from == operand.sym;
                    break;
                }
            w.put<std::uint64_t>(link);
            w.put<std::uint64_t>(linkSeq);
            w.put<std::uint8_t>(static_cast<std::uint8_t>((linkSym ? 1 : 0) | (linkPinned ? 2 : 0)));
            w.put<std::uint16_t>(operand.part);
            w.str(operandText(operand));
            w.put<std::int16_t>(operand.role == 1 ? std::int16_t(-1) : operand.reg);
            w.put<std::int32_t>(operand.version);
            w.put<std::uint8_t>(operand.role);
        }
        return appendSpilled(w.out);
    }

    std::uint64_t appendSpilled(const std::string& bytes)
    {
        if (store.file && store.size > 0 && store.size + bytes.size() > opt.spillSegment)
        {
            std::fclose(store.file);
            store.file = nullptr;
        }
        if (!store.file && !openSegment())
            return 0;
        const std::uint32_t segment = static_cast<std::uint32_t>(store.segments.size() - 1);
        const std::uint64_t offset = store.size;
        const std::uint32_t length = static_cast<std::uint32_t>(bytes.size());
        if (std::fwrite(&length, sizeof(length), 1, store.file) != 1 || std::fwrite(bytes.data(), 1, bytes.size(), store.file) != bytes.size())
            return 0;
        store.size += sizeof(length) + bytes.size();
        store.bytes += sizeof(length) + bytes.size();
        ++store.records;
        // what was read of it before this append is out of date
        store.readIn.forget(segment, offset);
        return (static_cast<std::uint64_t>(segment + 1) << 32) | offset;
    }

    // The level's directory for what it stores to disk (history and output
    // segments), made on first use; empty if it cannot be.
    std::string spillDirectory()
    {
        std::error_code error;
        if (store.dir.empty())
        {
            std::filesystem::path dir = opt.spillDir.empty() ? std::filesystem::temp_directory_path(error) : std::filesystem::path(opt.spillDir);
            if (error)
                return {};
#ifdef _WIN32
            const int pid = _getpid();
#else
            const int pid = static_cast<int>(getpid());
#endif
            // each level keeps its own history, so its own segments
            dir /= "custom-luau-history-" + std::to_string(pid) + (vmLevel > 1 ? "-L" + std::to_string(vmLevel) : std::string());
            std::filesystem::create_directories(dir, error);
            if (error)
                return {};
            store.dir = dir.string();
            // the files go with the process
            static bool registered = false;
            if (!registered)
            {
                registered = true;
                std::atexit(&removeAllSpilled);
            }
        }
        return store.dir;
    }

    bool openSegment()
    {
        if (spillDirectory().empty())
            return false;
        const std::string path = (std::filesystem::path(store.dir) / ("segment" + std::to_string(store.segments.size()) + ".bin")).string();
        store.file = openFile(path, "w+b");
        if (!store.file)
            return false;
        // the write buffer: records reach the disk in writes this large (a read
        // of this segment flushes it first, loadSpilled)
        std::setvbuf(store.file, nullptr, _IOFBF, static_cast<std::size_t>(std::clamp<std::uint64_t>(opt.writeBuffer, 4096, 1ull << 30)));
        store.segments.push_back(path);
        store.size = 0;
        return true;
    }

    // The files go with the process.
    void removeSpilled()
    {
        output.removeFiles();
        if (store.file)
        {
            std::fclose(store.file);
            store.file = nullptr;
        }
        std::error_code error;
        for (const std::string& path : store.segments)
            std::filesystem::remove(path, error);
        if (!store.dir.empty())
            std::filesystem::remove(store.dir, error);
    }

    bool loadSpilled(std::uint64_t at, Spilled& r)
    {
        if (!at)
            return false;
        const std::uint32_t segment = static_cast<std::uint32_t>((at >> 32) - 1);
        const std::uint64_t offset = at & 0xffffffffull;
        if (segment >= store.segments.size())
            return false;
        if (segment + 1 == store.segments.size() && store.file)
            std::fflush(store.file);
        // through the read-in region, apart from the history in memory
        store.readIn.budget = opt.readIn;
        std::uint32_t length = 0;
        const char* head = store.readIn.at(segment, store.segments[segment], offset, sizeof(length));
        if (!head)
            return false;
        std::memcpy(&length, head, sizeof(length));
        const char* body = store.readIn.at(segment, store.segments[segment], offset + sizeof(length), length);
        if (!body)
            return false;
        ByteReader in;
        in.p = body;
        in.end = body + length;
        r.seq = in.get<std::uint64_t>();
        r.kind = in.get<std::uint8_t>();
        r.flags = in.get<std::uint8_t>();
        r.branch = in.get<std::uint8_t>();
        r.opcode = in.get<std::uint8_t>();
        r.concrete = in.get<std::uint8_t>() != 0;
        r.poison = in.get<std::uint8_t>();
        r.insn = in.get<std::uint32_t>();
        r.aux = in.get<std::uint32_t>();
        r.proto = in.get<std::uint64_t>();
        r.thread = in.get<std::uint64_t>();
        r.closure = in.get<std::uint64_t>();
        r.vfunc = in.get<std::uint64_t>();
        r.owner = in.get<std::uint64_t>();
        r.address = in.get<std::uint64_t>();
        r.pc = in.get<std::int32_t>();
        r.line = in.get<std::int32_t>();
        r.depth = in.get<std::int32_t>();
        r.frame = in.get<std::uint64_t>();
        r.vframe = in.get<std::uint64_t>();
        r.hasVpc = in.get<std::uint8_t>() != 0;
        r.vpc = in.get<double>();
        r.jcc = in.get<std::uint64_t>();
        r.jccFirst = in.get<std::uint64_t>();
        r.jccFrame = in.get<std::uint64_t>();
        r.exploration = in.get<std::uint64_t>();
        r.calleeFrame = in.get<std::uint64_t>();
        r.destFrame = in.get<std::uint64_t>();
        r.jccPc = in.get<std::int32_t>();
        r.scopePc = in.get<std::int32_t>();
        r.jccDepth = in.get<std::int32_t>();
        r.container = in.get<std::int32_t>();
        r.taken = in.get<std::int32_t>();
        r.target = in.get<std::int32_t>();
        r.fallthrough = in.get<std::int32_t>();
        r.argCount = in.get<std::int32_t>();
        r.dest = in.get<std::int16_t>();
        r.destVersion = in.get<std::int32_t>();
        r.object = in.get<std::uint32_t>();
        r.objectVersion = in.get<std::int32_t>();
        r.slot = in.str();
        r.keyKind = in.get<std::uint8_t>();
        r.keyNumber = in.get<double>();
        r.keyText = in.str();
        r.label = in.str();
        r.value = in.str();
        const std::uint16_t count = in.get<std::uint16_t>();
        r.operands.resize(count);
        for (SpilledOperand& o : r.operands)
        {
            o.link = in.get<std::uint64_t>();
            o.linkSeq = in.get<std::uint64_t>();
            const std::uint8_t linkFlags = in.get<std::uint8_t>();
            o.linkSym = (linkFlags & 1) != 0;
            o.linkPinned = (linkFlags & 2) != 0;
            o.part = in.get<std::uint16_t>();
            o.text = in.str();
            o.reg = in.get<std::int16_t>();
            o.version = in.get<std::int32_t>();
            o.role = in.get<std::uint8_t>();
        }
        return in.ok;
    }

    bool emitSpilled(const Spilled& r)
    {
        if (vipCapture)
            return captureEntry(makeEntry(r));
        ++emitted;
        if (opt.maxOutput && output.size() >= opt.maxOutput)
        {
            ++dropped;
            return false;
        }
        Entry e = makeEntry(r);
        pushOutput(std::move(e));
        return true;
    }

    // A stored entry as an output entry.
    Entry makeEntry(const Spilled& r)
    {
        Entry e;
        e.seq = r.seq;
        e.kind = static_cast<Kind>(r.kind);
        e.flags = r.flags;
        e.insn = r.insn;
        e.aux = r.aux;
        e.proto = reinterpret_cast<const Proto*>(static_cast<std::uintptr_t>(r.proto));
        e.pc = r.pc;
        e.address = r.address;
        e.line = r.line;
        e.frame = r.frame;
        e.hasVpc = r.hasVpc;
        e.vpc = r.vpc;
        e.vfunc = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(r.vfunc));
        e.vframe = r.vframe;
        e.exploration = r.exploration;
        e.label = r.label;
        e.value = r.value;
        e.container = r.container;
        e.taken = r.taken;
        e.calleeFrame = r.calleeFrame;
        e.argCount = r.argCount;
        e.dest = r.dest;
        e.destVersion = r.destVersion;
        e.destFrame = r.destFrame;
        e.object = r.object;
        e.objectVersion = r.objectVersion;
        e.slot = r.slot;
        if (e.kind == Kind::VRead || e.kind == Kind::VWrite)
        {
            e.keyKind = r.keyKind == 1 || r.keyKind == 3 || r.keyKind == 4 ? r.keyKind : 0;
            e.keyNumber = r.keyNumber;
            e.keyText = r.keyText;
        }
        for (const SpilledOperand& o : r.operands)
        {
            Entry::HistRef ref;
            ref.reg = o.reg;
            ref.version = o.version;
            ref.role = o.role;
            if (!o.linkSym)
                ref.seq = o.linkSeq;
            e.operands.emplace_back(o.linkSym ? o.linkSeq : 0, o.text);
            e.parts.push_back(o.part);
            e.hist.push_back(ref);
        }
        return e;
    }

    // Everything that refers to an entry from outside the graph. With
    // `prune`, a dead register's state is let go and the very largest maps
    // lose their oldest half.
    void markRoots(std::vector<SymId>& work, bool prune)
    {
        for (auto& [thread, ts] : threads)
        {
            // Only the registers in use are roots. A slot above the thread's
            // top belongs to a frame that has returned: nothing will read it
            // before writing it, and its history is let go.
            const std::ptrdiff_t top = std::max(thread->top, thread->ci->top) - thread->stack;
            for (std::size_t slot = 0; slot < ts.stack.size(); ++slot)
            {
                Shadow& sh = ts.stack[slot];
                if (prune && static_cast<std::ptrdiff_t>(slot) >= top)
                {
                    unref(sh.sym);
                    unref(sh.hist);
                    sh.sym = 0;
                    sh.hist = 0;
                    continue;
                }
                markSym(sh.sym, work);
                markSym(sh.hist, work);
            }
        }
        forEachTransient([&](SymId id) { markSym(id, work); });
        for (const auto& [key, h] : heap)
        {
            (void)key;
            markSym(h.s.sym, work);
        }
        // What the paths running now will put back -- counted references, but
        // SYMBOLIC_RCCHECK traces: their snapshots and journals.
        for (const Snapshot* snap : openSnapshots)
        {
            for (const Shadow& sh : snap->thread.stack)
            {
                markSym(sh.sym, work);
                markSym(sh.hist, work);
            }
            for (const auto& [k, h] : snap->upvalHist)
                markSym(h.hist, work);
        }
        // A path collects and stores to disk too (owner, 2026-10-14): what each
        // running path will put back is a root, so none of it is freed or
        // moved -- the heap, slot and buffer histories as they were, and the
        // entries whose T-symbol limits it changed.
        const auto markJournals = [&](const Spec& sp) {
            for (const HeapJournal& j : sp.journal)
                if (j.had)
                    markSym(j.old.s.sym, work);
            for (const auto& [k, w] : sp.slotJournal)
                if (w)
                    markSym(w->node, work);
            for (const auto& [k, h] : sp.bufferJournal)
                if (h)
                    for (const auto& [first, run] : h->runs)
                        markSym(run.node, work);
            for (const auto& [id, state] : sp.tsymJournal)
                markSym(id, work);
        };
        // Closed upvalues' history is kept while it is current; the oldest
        // half goes when there are very many (an upvalue's address cannot be
        // checked once it is freed).
        if (prune && upvalHist.size() > (1u << 16))
        {
            std::vector<std::uint64_t> orders;
            orders.reserve(upvalHist.size());
            for (const auto& [k, h] : upvalHist)
                orders.push_back(h.order);
            std::nth_element(orders.begin(), orders.begin() + orders.size() / 2, orders.end());
            const std::uint64_t cutoff = orders[orders.size() / 2];
            for (auto it = upvalHist.begin(); it != upvalHist.end();)
            {
                if (it->second.order < cutoff)
                {
                    unref(it->second.hist);
                    it = upvalHist.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }
        for (const auto& [k, h] : upvalHist)
            markSym(h.hist, work);
        // An object slot's history is kept while the slot holds its value;
        // the oldest half goes when there are very many.
        if (prune && slotWrites.size() > (1u << 16))
        {
            std::vector<std::uint64_t> orders;
            orders.reserve(slotWrites.size());
            for (const auto& [k, w] : slotWrites)
                orders.push_back(w.order);
            std::nth_element(orders.begin(), orders.begin() + orders.size() / 2, orders.end());
            const std::uint64_t oldest = orders[orders.size() / 2];
            for (auto it = slotWrites.begin(); it != slotWrites.end();)
            {
                if (it->second.order < oldest)
                {
                    // on a path: put back when it ends (a root below)
                    journalSlot(it->first);
                    unref(it->second.node);
                    it = slotWrites.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }
        for (const auto& [k, w] : slotWrites)
            markSym(w.node, work);
        // A buffer's runs are kept while the buffer lives; when there are very
        // many, the buffers written longest ago lose theirs.
        if (prune)
            pruneBuffers();
        for (const auto& [b, h] : bufferHist)
            for (const auto& [first, run] : h.runs)
                markSym(run.node, work);
        // last: the pruning above journals on a path what it drops
        if (spec.active)
            markJournals(spec);
        for (const Spec& sp : specStack)
            markJournals(sp);
    }

    // Marks what the roots reach. With `truncate`, an entry beyond the horizon
    // keeps itself but lets go of what it came from.
    void traverse(std::vector<SymId>& work, bool truncate)
    {
        const std::uint64_t cutoff = truncate && opt.horizon && seq > opt.horizon ? seq - opt.horizon : 0;
        while (!work.empty())
        {
            const SymId id = work.back();
            work.pop_back();
            Node& n = nodes[id];
            if (n.seq < cutoff)
            {
                // Beyond the horizon: this entry stays, what it came from goes.
                for (Operand& operand : n.operands)
                {
                    const SymId from = operand.sym ? operand.sym : operand.hist;
                    if (!from)
                        continue;
                    if (nodes[from].live)
                        operand.text = "#" + std::to_string(nodes[from].seq);
                    unref(operand.sym);
                    unref(operand.hist);
                    operand.sym = 0;
                    operand.hist = 0;
                    operand.lazy = false;
                }
                continue;
            }
            for (const Operand& operand : n.operands)
            {
                markSym(operand.sym, work);
                markSym(operand.hist, work);
            }
        }
    }

    // What a path's memory budget (options.pathmemory) measures: the Lua heap,
    // which a path cannot let the guest's collector free (it puts it back),
    // and -- only when history is not stored to disk -- the engine's live
    // history, at what an entry held at the last collection. With the disk
    // store history is bounded by options.memory on a path as on the run.
    std::uint64_t pathMemoryNow(const lua_State* L)
    {
        if (opt.spill && opt.memory)
            return L->global->totalbytes;
        const std::uint64_t live = nodes.size() - freeNodes.size();
        const std::uint64_t perEntry = liveAfterGc ? std::max<std::uint64_t>(kSlotBytes, liveBytes / liveAfterGc) : kSlotBytes * 2;
        return live * perEntry + L->global->totalbytes;
    }

    void maybeCollect()
    {
        // *** A PATH STORES ITS HISTORY TO DISK, AS THE RUN DOES. *** (owner,
        // 2026-10-14: "accesses can wait for it to be read back") What a
        // running path will put back -- its snapshots and journals -- is a
        // root of the trace, so it stays in memory as a register's state does;
        // past the memory budget the oldest history goes to disk and a walk
        // reads it back. A path used to free only what reached zero, so the
        // history it kept live -- a counter's chain, the tables it made --
        // grew until pathmemory ended it, with or without anything to explore.
        // Without a disk store (spill off) a path frees what reached zero only.
        reclaim();
        if (spec.active && !(opt.spill && opt.memory))
            return;
        // *** THE MEMORY LIMITS ARE HARD. *** History collects (and stores its
        // oldest to disk) before it reaches its budget, not after.
        if (opt.spill && opt.memory)
        {
            const std::size_t live = nodes.size() - freeNodes.size();
            const std::uint64_t perEntry = liveAfterGc ? std::max<std::uint64_t>(kSlotBytes, liveBytes / liveAfterGc) : kSlotBytes * 2;
            const std::uint64_t estimate
                = live * perEntry + (freeNodes.size() - givenBack) * kSlotBytes + givenBack * sizeof(void*) + freeKept;
            if (estimate >= std::max(memoryCollectAt, opt.memory / 10 * 9) && sinceGc >= 4096)
            {
                collect();
                return;
            }
        }
        // The backup trace: entries whose count saturated, the memory budget
        // (storing history to disk) or the horizon.
        const std::uint64_t perEntry = liveAfterGc ? std::max<std::uint64_t>(1, liveBytes / liveAfterGc) : 512;
        const std::size_t budgetEntries = opt.spill && opt.memory ? static_cast<std::size_t>(opt.memory / 2 / perEntry) : 1000000;
        if (sinceGc > std::max<std::size_t>(std::min<std::size_t>(1000000, std::max<std::size_t>(budgetEntries, 4096)), liveAfterGc * 2))
            collect();
    }

    // ----------------------------------------------------- thread state

    // *** A FREED THREAD TAKES ITS ENGINE WITH IT. ***
    //
    // Keyed by lua_State* and never dropped, a dead coroutine's state stayed
    // behind: a coroutine later allocated at its address inherited its shadows
    // (only a value check stood between them and a wrong symbol), and a sample
    // spawning thousands of coroutines kept a stack mirror for every one.
    void forgetThread(lua_State* L)
    {
        if (vipFound.L == L)
            forgetVipFound();
        const auto it = threads.find(L);
        if (it != threads.end())
            for (const Shadow& sh : it->second.stack)
            {
                unref(sh.sym);
                unref(sh.hist);
            }
        threads.erase(L);
        if (lastL == L)
        {
            lastL = nullptr;
            lastTs = nullptr;
        }
        if (emitL == L)
        {
            emitL = nullptr;
            emitOrdinal = 0;
        }
    }

    // *** symbolic.tsym_reset(LX): THE THREAD'S T-SYM CACHE GOES. ***
    // (owner, 2026-10-12) Every thread runs an engine of its own, so it is the
    // calling thread's alone: none of its registers is T-sym any more -- what
    // an instruction of it in flight is about to write included -- and none of
    // the table slots and upvalues it made T-sym, so nothing is transparently
    // symbolized on it until a declared container (vregs/vcontext, which stay
    // declared) is read again. Other threads keep theirs. History is native
    // and stays: every state keeps the write it came from, so the first
    // operations on the next vregs can still reach back through it to what
    // came before on this thread. Returns how many T-symbols were cleared.
    std::size_t resetTsyms(ThreadState& ts)
    {
        std::size_t cleared = 0;
        {
            for (Shadow& sh : ts.stack)
                if (sh.sym)
                {
                    unref(sh.sym);
                    sh.sym = 0;
                    sh.part = 0;
                    ++cleared;
                }
            // In flight: a T-sym write keeps its history and nothing else.
            for (Pending& P : ts.pending)
            {
                if (!P.valid)
                    continue;
                P.noTsym = true;
                for (WriteRec& w : P.writes)
                    if (w.sym)
                    {
                        P.histWrites.push_back(w);
                        w.sym = 0;
                        ++cleared;
                    }
                for (auto& [owner, w] : P.foreignWrites)
                    if (w.sym)
                    {
                        P.foreignHistWrites.push_back({owner, w});
                        w.sym = 0;
                        ++cleared;
                    }
                if (P.argHists.size() < P.argSyms.size())
                    P.argHists.resize(P.argSyms.size());
                for (std::size_t i = 0; i < P.argSyms.size(); ++i)
                    if (P.argSyms[i])
                    {
                        if (!P.argHists[i].first)
                            P.argHists[i] = {P.argSyms[i], 0};
                        P.argSyms[i] = 0;
                    }
                P.resultSyms.assign(P.resultSyms.size(), 0);
            }
            if (ts.ret.hists.size() < ts.ret.syms.size())
                ts.ret.hists.resize(ts.ret.syms.size());
            for (std::size_t i = 0; i < ts.ret.syms.size(); ++i)
                if (ts.ret.syms[i])
                {
                    if (!ts.ret.hists[i].first)
                        ts.ret.hists[i] = {ts.ret.syms[i], 0};
                    ts.ret.syms[i] = 0;
                }
        }
        // Table slots and upvalues this thread made T-sym.
        std::vector<HeapKey> keys;
        for (const auto& [key, shadow] : heap)
            if (shadow.s.sym && shadow.writer == ts.ordinal)
                keys.push_back(key);
        for (const HeapKey& key : keys)
            heapSet(key, 0, nullptr, nullptr);
        cleared += keys.size();
        return cleared;
    }

    ThreadState& threadState(lua_State* L)
    {
        if (L == lastL && lastTs)
            return *lastTs;
        auto [it, inserted] = threads.try_emplace(L);
        if (inserted)
            it->second.ordinal = ++nextOrdinal;
        lastL = L;
        lastTs = &it->second;
        return it->second;
    }

    // An upvalue open on a stack that is not L's. When L is a callback
    // probe's thread, the threads that registered it -- the callback was
    // made there, and its upvalues are their registers -- are looked at, in
    // turn; the thread whose stack holds `v`, with its state, or nullptr.
    lua_State* stackOwner(lua_State* L, const TValue* v, ThreadState*& owner)
    {
        const auto self = threads.find(L);
        lua_State* T = self == threads.end() ? nullptr : self->second.registeredBy;
        for (int guard = 0; T && guard < 64; ++guard)
        {
            const auto found = threads.find(T);
            if (found == threads.end())
                return nullptr;
            if (v >= T->stack && v < T->stack + T->stacksize)
            {
                owner = &found->second;
                return T;
            }
            T = found->second.registeredBy;
        }
        return nullptr;
    }

    // *** WHICH OUTPUT TABLE AN ENTRY GOES IN: its thread's. *** The thread
    // whose instruction the engine is working on (emitL) -- a callback
    // probe's thread writes into the table of the run's thread it came from.
    lua_State* emitL = nullptr;
    std::uint32_t emitOrdinal = 0; // and its ThreadState::ordinal
    void emitting(lua_State* L, const ThreadState& ts)
    {
        emitL = L;
        emitOrdinal = ts.ordinal;
    }
    std::uint32_t outputThreads = 0;
    std::uint32_t orphanThread = 0;
    std::uint32_t outputThreadOf(lua_State* L)
    {
        const auto it = L ? threads.find(L) : threads.end();
        if (it == threads.end())
        {
            if (!orphanThread)
                orphanThread = ++outputThreads;
            return orphanThread;
        }
        ThreadState* ts = &it->second;
        if (ts->home)
            if (const auto home = threads.find(ts->home); home != threads.end())
                ts = &home->second;
        if (!ts->outputThread)
            ts->outputThread = ++outputThreads;
        return ts->outputThread;
    }
    // The same without numbering a thread that has written nothing (0).
    std::uint32_t knownOutputThread(lua_State* L) const
    {
        const auto it = L ? threads.find(L) : threads.end();
        if (it == threads.end())
            return 0;
        const ThreadState* ts = &it->second;
        if (ts->home)
            if (const auto home = threads.find(ts->home); home != threads.end())
                ts = &home->second;
        return ts->outputThread;
    }

    static void ensureStack(ThreadState& ts, lua_State* L)
    {
        const std::size_t need = static_cast<std::size_t>(L->stacksize) + EXTRA_STACK;
        if (ts.stack.size() < need)
            ts.stack.resize(need);
    }

    SymId slotSym(ThreadState& ts, lua_State* L, std::ptrdiff_t slot)
    {
        if (realMode)
        {
            lastPart = 0;
            return 0;
        }
        if (slot < 0 || static_cast<std::size_t>(slot) >= ts.stack.size() || slot >= L->stacksize)
            return 0;
        Shadow& sh = ts.stack[slot];
        lastPart = 0;
        if (!sh.sym)
            return 0;
        if (!nodes[sh.sym].live || !sameValue(&sh.value, L->stack + slot) || tsymOff(sh.sym))
        {
            unref(sh.sym);
            sh.sym = 0;
            return 0;
        }
        lastPart = sh.part;
        return sh.sym;
    }

    void setSlot(ThreadState& ts, lua_State* L, std::ptrdiff_t slot, SymId sym, std::uint16_t part = 0)
    {
        if (slot < 0 || slot >= L->stacksize)
            return;
        sym = admitTsym(sym);
        ensureStack(ts, L);
        Shadow& sh = ts.stack[slot];
        if (sh.sym != sym)
        {
            ref(sym);
            unref(sh.sym);
        }
        sh.sym = sym;
        sh.part = part;
        if (sym)
            sh.value = L->stack[slot];
    }

    // The node that last wrote a slot, T-sym or not, while the slot still
    // holds what it wrote.
    SymId slotHist(ThreadState& ts, lua_State* L, std::ptrdiff_t slot)
    {
        lastHistPart = 0;
        if (slot < 0 || static_cast<std::size_t>(slot) >= ts.stack.size() || slot >= L->stacksize)
            return 0;
        Shadow& sh = ts.stack[slot];
        if (!sh.hist)
            return 0;
        if (!nodes[sh.hist].live || !sameValue(&sh.value, L->stack + slot))
        {
            unref(sh.hist);
            sh.hist = 0;
            return 0;
        }
        lastHistPart = sh.histPart;
        return sh.hist;
    }

    std::uint64_t frameAt(const ThreadState& ts, int depth) const
    {
        return depth >= 0 && depth < static_cast<int>(ts.frames.size()) ? ts.frames[depth].serial : 0;
    }

    // *** EACH REGISTER WRITE IS INDEXED. *** The slot's history moves on to
    // `hist`, and its index to the next one -- 0 for its first write in this
    // activation -- so R3[2] names one exact state of R3. One instruction's
    // writes of a slot (`stamp`) count once.
    void writeHist(ThreadState& ts, lua_State* L, std::ptrdiff_t slot, SymId hist, std::uint16_t part,
        std::uint64_t frame, std::uint64_t stamp)
    {
        if (slot < 0 || slot >= L->stacksize)
            return;
        if (committingReal)
            hist = 0; // real mode: the index moves on, the link goes nowhere
        ensureStack(ts, L);
        Shadow& sh = ts.stack[slot];
        if (sh.stamp != stamp || !stamp)
        {
            sh.version = sh.frame == frame && frame && sh.version >= 0 ? sh.version + 1 : 0;
            sh.frame = frame;
            sh.stamp = stamp;
        }
        if (sh.hist != hist)
        {
            ref(hist);
            unref(sh.hist);
        }
        sh.hist = hist;
        sh.histPart = part;
        sh.value = L->stack[slot];
        const std::ptrdiff_t reg = slot - (L->base - L->stack);
        if (hist && nodes[hist].live && nodes[hist].dest < 0 && reg >= 0 && reg < 256)
        {
            nodes[hist].dest = static_cast<std::int16_t>(reg);
            nodes[hist].destVersion = sh.version;
            nodes[hist].destFrame = frame;
        }
        if (anyPoison && hist && nodes[hist].live && reg >= 0 && reg < 256)
            if (const auto it = regPoisons.find({frame, static_cast<int>(reg)}); it != regPoisons.end())
                setPoison(nodes[hist], poisonAt(it->second, sh.version));
    }

    // ------------------------------------------------- poisoned history

    static std::uint8_t poisonAt(const std::vector<Poison>& list, std::int32_t version)
    {
        std::uint8_t mode = 0;
        for (const Poison& p : list)
            if (version >= p.from && version <= p.to)
                mode = p.mode; // the latest declaration wins
        return mode;
    }

    static void setPoison(Node& n, std::uint8_t mode)
    {
        if (mode)
            n.poison = mode;
    }

    // The poison of a write by what it wrote: its register state, its table
    // slot or its buffer bits. A write made after the poison was declared
    // carries it already; this finds the ones made before.
    std::uint8_t poisonOfWrite(std::uint8_t own, int dest, std::int32_t destVersion, std::uint64_t destFrame,
        std::uint32_t object, std::int32_t objectVersion, const std::string& slot, double firstBit, bool numberSlot) const
    {
        if (own)
            return own;
        if (!anyPoison)
            return 0;
        if (dest >= 0 && destVersion >= 0)
            if (const auto it = regPoisons.find({destFrame, dest}); it != regPoisons.end())
                if (const std::uint8_t mode = poisonAt(it->second, destVersion))
                    return mode;
        if (object && objectVersion >= 0)
        {
            if (object < objectKinds.size() && objectKinds[object] == 2)
            {
                if (const auto it = bufferPoisons.find(object); it != bufferPoisons.end() && numberSlot)
                    for (const BufferPoison& b : it->second)
                        if (firstBit >= static_cast<double>(b.first) && firstBit < static_cast<double>(b.end)
                            && objectVersion >= b.poison.from && objectVersion <= b.poison.to)
                            return b.poison.mode;
            }
            else if (const auto it = slotPoisons.find({object, slot}); it != slotPoisons.end())
            {
                return poisonAt(it->second, objectVersion);
            }
        }
        return 0;
    }

    std::uint8_t poisonOf(const Node& n) const
    {
        return poisonOfWrite(n.poison, n.dest, n.destVersion, n.destFrame, n.object, n.objectVersion,
            n.object ? slotText(n) : std::string(), n.slotKind == 1 ? n.slotNumber : -1, n.slotKind == 1);
    }

    std::uint8_t poisonOf(const Spilled& r) const
    {
        return poisonOfWrite(r.poison, r.dest, r.destVersion, r.destFrame, r.object, r.objectVersion, r.slot,
            r.keyKind == 1 ? r.keyNumber : -1, r.keyKind == 1);
    }

    // A slot's name in poison tables: the text a write of it records.
    std::string slotKeyText(const TValue* key)
    {
        return ttisnumber(key) ? renderNumber(nvalue(key)) : renderOperandValue(key);
    }

    ObjectInfo& objectFor(const TValue* object)
    {
        const void* key = object->value.gc;
        if (objects.size() > (1u << 20))
            objects.clear(); // ids restart; names of earlier ids stay valid
        auto [it, inserted] = objects.try_emplace(key);
        if (inserted)
        {
            if (spec.active && spec.objectJournaled.insert(key).second)
                spec.objectJournal.emplace_back(key, std::nullopt);
            it->second.id = static_cast<std::uint32_t>(objectKinds.size());
            objectKinds.push_back(ttisbuffer(object) ? 2 : 1);
            const int container = weakLookup(object);
            if (container >= 0)
                objectLabels[it->second.id] = containers[container].label;
        }
        return it->second;
    }

    // A new object at the address of one that was freed gets an id of its own.
    void forgetObject(const void* key)
    {
        const auto it = objects.find(key);
        if (it == objects.end())
            return;
        if (spec.active && spec.objectJournaled.insert(key).second)
            spec.objectJournal.emplace_back(key, it->second);
        objects.erase(it);
    }

    // A function's environment is named env#<id>: env#1["x"] is a global.
    void labelEnvironment(const TValue* env)
    {
        objectLabels.try_emplace(objectFor(env).id, "env");
    }

    std::string objectName(std::uint32_t id) const
    {
        if (!id || id >= objectKinds.size())
            return "?";
        const auto label = objectLabels.find(id);
        if (label != objectLabels.end())
            return label->second + "#" + std::to_string(id);
        return (objectKinds[id] == 2 ? "B" : "T") + std::to_string(id);
    }

    // The key a write's slot is named by: a number (an array index, a
    // buffer's bit offset) as it is, anything else rendered while it lives.
    void setSlotKey(Node& n, const TValue* key)
    {
        if (ttisnumber(key))
        {
            n.slotKind = 1;
            n.slotNumber = nvalue(key);
        }
        else
        {
            n.slotKind = 2;
            n.slot = renderOperandValue(key);
        }
    }

    static std::string slotText(const Node& n)
    {
        switch (n.slotKind)
        {
        case 1: return renderNumber(n.slotNumber);
        case 3: return quote(n.slot.data(), n.slot.size());
        case 4: return n.slotNumber != 0 ? "true" : "false";
        default: return n.slot;
        }
    }

    // A vread's or vwrite's key, as the value it was where it can be: a
    // number, a string or a boolean (a callback is handed the key itself).
    static void setEventKey(Node& n, const TValue* key)
    {
        if (!key)
            return;
        if (ttisnumber(key))
        {
            n.slotKind = 1;
            n.slotNumber = nvalue(key);
        }
        else if (ttisstring(key))
        {
            n.slotKind = 3;
            n.slot.assign(getstr(tsvalue(key)), tsvalue(key)->len);
        }
        else if (ttisboolean(key))
        {
            n.slotKind = 4;
            n.slotNumber = key->value.b ? 1 : 0;
        }
    }

    // A write of a table slot: the slot's history moves on to its next index
    // (T3[13]: load(R4[1])[0]->load(5)[1]). The key names the slot; it is not
    // an input.
    void objectWrite(const TValue* object, const TValue* key, SymId node, std::uint16_t part, const TValue* value)
    {
        if (!node || !key || !nodes[node].live || !ttistable(object))
            return;
        HeapKey k;
        if (!makeKey(object->value.gc, key, k))
            return;
        const std::uint32_t id = objectFor(object).id;
        journalSlot(k);
        SlotWrite& w = slotWrites[k];
        // *** A NEW TABLE'S SLOTS START AFRESH. *** The history kept at this
        // address was a freed table's: its first write here is index 0, not
        // the next of the old table's (found on an IronBrew run, where it
        // depended on where the allocator put the new table).
        if (w.object != id)
        {
            unref(w.node);
            w = SlotWrite{};
            w.object = id;
        }
        // real mode: the slot's index moves on, and leads nowhere
        const SymId link = realMode || committingReal ? 0 : node;
        if (w.node != link)
        {
            ref(link);
            unref(w.node);
        }
        w.node = link;
        w.part = part;
        ++w.version;
        w.order = ++slotOrder;
        if (value)
            w.value = *value;
        else
            setnilvalue(&w.value);
        Node& n = nodes[node];
        if (!n.object)
        {
            n.object = id;
            n.objectVersion = w.version;
            if (!n.slotKind)
                setSlotKey(n, key);
        }
        if (anyPoison && !slotPoisons.empty())
            if (const auto it = slotPoisons.find({id, slotKeyText(key)}); it != slotPoisons.end())
                setPoison(n, poisonAt(it->second, w.version));
    }

    // The write a table slot's value came from, while the slot still holds it.
    const SlotWrite* slotWrite(const TValue* object, const TValue* key, const TValue* current)
    {
        if (slotWrites.empty() || !key || !current)
            return nullptr;
        HeapKey k;
        if (!makeKey(object->value.gc, key, k))
            return nullptr;
        const auto it = slotWrites.find(k);
        if (it == slotWrites.end() || !nodes[it->second.node].live || !sameValue(&it->second.value, current))
            return nullptr;
        // a write of a freed table that lived at this address is not this
        // table's, whatever value it left
        const auto owner = objects.find(object->value.gc);
        if (owner == objects.end() || owner->second.id != it->second.object)
            return nullptr;
        return &it->second;
    }

    // An operand that names a table slot read: T1[12] at the index of the
    // write its value came from.
    Operand slotOperand(const TValue* object, const TValue* key, const TValue* current)
    {
        Operand op;
        op.role = 1;
        op.object = objectFor(object).id;
        if (key)
        {
            op.value = *key;
            op.lazy = true;
        }
        if (const SlotWrite* w = slotWrite(object, key, current))
        {
            op.hist = w->node;
            op.histPart = w->part;
            op.version = w->version;
        }
        return op;
    }

    // ------------------------------------------------------ buffer histories

    static TValue bufferKey(const void* b)
    {
        TValue key{};
        key.tt = LUA_TBUFFER;
        key.value.gc = reinterpret_cast<GCObject*>(const_cast<void*>(b));
        return key;
    }

    BufferHists::iterator dropBufferHist(BufferHists::iterator it)
    {
        for (const auto& [first, run] : it->second.runs)
            unref(run.node);
        bufferRuns -= std::min(bufferRuns, it->second.runs.size());
        return bufferHist.erase(it);
    }

    // On a path: a slot's history as it was, the first time the path changes
    // it, to put back when the path ends.
    void journalSlot(const HeapKey& k)
    {
        if (!spec.active || !spec.slotJournaled.insert(k).second)
            return;
        const auto old = slotWrites.find(k);
        spec.slotJournal.emplace_back(k, old == slotWrites.end() ? std::nullopt : std::optional<SlotWrite>(old->second));
        if (old != slotWrites.end())
            ref(old->second.node); // the journal's copy is a reference
    }

    void journalBuffer(const void* key)
    {
        if (!spec.active || !spec.bufferJournaled.insert(key).second)
            return;
        const auto it = bufferHist.find(key);
        if (it == bufferHist.end())
        {
            spec.bufferJournal.emplace_back(key, std::nullopt);
            return;
        }
        for (const auto& [first, run] : it->second.runs)
            ref(run.node); // the journal's copy is a reference
        spec.bufferJournal.emplace_back(key, it->second);
    }

    // A buffer's history. One this engine has not seen at this address is a
    // new buffer: what was kept there belonged to one that was freed.
    BufferHist* bufferHistFor(lua_State* L, const TValue* object, bool create)
    {
        const void* key = object->value.gc;
        auto it = bufferHist.find(key);
        const bool known = liveBuffers && !ttisnil(luaH_get(liveBuffers, object));
        if (!known)
        {
            if (it != bufferHist.end())
            {
                journalBuffer(key);
                dropBufferHist(it);
                it = bufferHist.end();
            }
            if (!create || !liveBuffers)
                return nullptr;
            forgetObject(key);
            TValue* slot = luaH_set(L, liveBuffers, object);
            setbvalue(slot, 1);
            luaC_barriert(L, liveBuffers, object);
        }
        if (it == bufferHist.end())
        {
            if (!create)
                return nullptr;
            journalBuffer(key);
            it = bufferHist.emplace(key, BufferHist{}).first;
        }
        return &it->second;
    }

    // A write of bits [first, first + bits): an entry of slot B[first], and
    // the runs it covers give those bits up -- a run it splits keeps both
    // ends, each still naming its own write.
    void bufferWrite(lua_State* L, const TValue* object, std::uint64_t first, std::uint64_t bits, SymId node)
    {
        if (!node || !nodes[node].live || !bits)
            return;
        BufferHist* h = bufferHistFor(L, object, true);
        if (!h)
            return;
        journalBuffer(object->value.gc);
        const std::uint32_t id = objectFor(object).id;
        const std::uint64_t end = first + bits;
        std::map<std::uint64_t, BitRun>& runs = h->runs;
        auto it = runs.lower_bound(first);
        if (it != runs.begin())
        {
            const auto before = std::prev(it);
            if (before->second.end > first)
            {
                const BitRun whole = before->second;
                before->second.end = first;
                if (whole.end > end)
                {
                    ref(whole.node);
                    runs.emplace(end, whole);
                    ++bufferRuns;
                }
            }
        }
        it = runs.lower_bound(first);
        while (it != runs.end() && it->first < end)
        {
            if (it->second.end > end)
            {
                const BitRun rest = it->second;
                runs.erase(it);
                runs.emplace(end, rest);
                break;
            }
            unref(it->second.node);
            it = runs.erase(it);
            --bufferRuns;
        }
        std::int32_t& version = h->versions.try_emplace(first, -1).first->second;
        ++version;
        BitRun run;
        run.end = end;
        // real mode: the bits' index moves on, and leads nowhere
        run.node = realMode || committingReal ? 0 : node;
        run.slot = first;
        run.version = version;
        ref(run.node);
        runs.emplace(first, run);
        ++bufferRuns;
        h->order = ++slotOrder;
        Node& n = nodes[node];
        if (!n.object)
        {
            n.object = id;
            n.objectVersion = version;
            n.slotKind = 1;
            n.slotNumber = static_cast<double>(first);
        }
        if (anyPoison)
            if (const auto poisoned = bufferPoisons.find(id); poisoned != bufferPoisons.end())
                for (const BufferPoison& b : poisoned->second)
                    if (first >= b.first && first < b.end && version >= b.poison.from && version <= b.poison.to)
                        setPoison(n, b.poison.mode);
    }

    // A read of bits [first, first + bits): a slot operand (B4[96][2]) for
    // every write whose bits it covers, in the order they lie.
    void bufferRead(lua_State* L, const TValue* object, std::uint64_t first, std::uint64_t bits, std::vector<Operand>& out)
    {
        if (!bits)
            return;
        BufferHist* h = bufferHistFor(L, object, false);
        if (!h || h->runs.empty())
            return;
        const std::uint32_t id = objectFor(object).id;
        const std::uint64_t end = first + bits;
        auto it = h->runs.upper_bound(first);
        if (it != h->runs.begin())
            --it;
        std::size_t added = 0;
        for (; it != h->runs.end() && it->first < end && added < 256; ++it)
        {
            const BitRun& run = it->second;
            if (run.end <= first || !nodes[run.node].live)
                continue;
            bool seen = false;
            for (std::size_t i = out.size() - added; i < out.size(); ++i)
                seen = seen || (out[i].hist == run.node && out[i].version == run.version);
            if (seen)
                continue;
            Operand op;
            op.role = 1;
            op.object = id;
            setnvalue(&op.value, static_cast<double>(run.slot));
            op.lazy = true;
            op.hist = run.node;
            op.histPart = run.part;
            op.version = run.version;
            out.push_back(std::move(op));
            ++added;
        }
    }

    void pruneBuffers()
    {
        for (auto it = bufferHist.begin(); it != bufferHist.end();)
        {
            const TValue key = bufferKey(it->first);
            if (!liveBuffers || ttisnil(luaH_get(liveBuffers, &key)))
            {
                journalBuffer(it->first); // on a path: put back when it ends
                it = dropBufferHist(it);
            }
            else
                ++it;
        }
        if (bufferRuns <= (1u << 16))
            return;
        std::vector<std::pair<std::uint64_t, const void*>> byAge;
        for (const auto& [b, h] : bufferHist)
            byAge.emplace_back(h.order, b);
        std::sort(byAge.begin(), byAge.end());
        for (const auto& [order, b] : byAge)
        {
            if (bufferRuns <= (1u << 15))
                break;
            journalBuffer(b);
            dropBufferHist(bufferHist.find(b));
        }
    }

    // How many of each entry's references come from what holds it as a
    // current state -- a register, a table slot, a buffer run, an upvalue, a
    // pin -- rather than from later entries that read it.
    void countRootRefs(std::unordered_map<SymId, int>& counts)
    {
        const auto tally = [&](SymId id) {
            if (!id)
                return;
            const auto it = counts.find(id);
            if (it != counts.end())
                ++it->second;
        };
        for (const auto& [thread, t] : threads)
            for (const Shadow& sh : t.stack)
            {
                tally(sh.sym);
                tally(sh.hist);
            }
        for (const auto& [k, w] : slotWrites)
            tally(w.node);
        for (const auto& [b, h] : bufferHist)
            for (const auto& [first, run] : h.runs)
                tally(run.node);
        for (const auto& [k, h] : upvalHist)
            tally(h.hist);
        for (const auto& [k, h] : heap)
            tally(h.s.sym);
        for (const auto& [pinnedSeq, id] : store.pinned)
            tally(id);
    }

    // *** HISTORY LIVES WHILE THE ENGINE IS ENABLED. *** Switched off, every
    // register, table slot, buffer and upvalue lets go of its history, the
    // segments on disk are deleted, and what nothing else holds is freed;
    // switched on again, history starts at the next instruction. (A T-sym a
    // register still holds keeps the history it was made from.)
    void clearHistory()
    {
        if (spec.active)
            return;
        for (auto& [thread, t] : threads)
        {
            (void)thread;
            for (Shadow& sh : t.stack)
            {
                unref(sh.hist);
                sh.hist = 0;
                sh.histPart = 0;
                sh.version = -1;
                sh.frame = 0;
                sh.stamp = 0;
            }
            for (Pending& pending : t.pending)
                pending.valid = false;
            t.ret.valid = false;
            t.vipStamps.clear();
        }
        forgetVipFound();
        vipObjectStamp = VipStamp{};
        for (const auto& [k, w] : slotWrites)
            unref(w.node);
        slotWrites.clear();
        for (auto it = bufferHist.begin(); it != bufferHist.end();)
            it = dropBufferHist(it);
        for (const auto& [k, h] : upvalHist)
            unref(h.hist);
        upvalHist.clear();
        for (const auto& [pinnedSeq, id] : store.pinned)
            unref(id);
        store.pinned.clear();
        store.pinnedStored.clear();
        store.readIn.clear();
        // segment numbers are not reused: a stored link names one for good
        removeSpilled();
        store.dir.clear();
        store.size = 0;
        collect();
    }

    // An entry made after its instruction (table.sort's writes, once it has
    // returned) carries that instruction: its place, level and scope.
    static void stampLike(Node& n, const Node& like)
    {
        // a mark is the write's own (Node::poison), not the instruction's
        n.flags = like.flags;
        n.branch = like.branch;
        n.opcode = like.opcode;
        n.insn = like.insn;
        n.aux = like.aux;
        n.proto = like.proto;
        n.pc = like.pc;
        n.address = like.address;
        n.line = like.line;
        n.thread = like.thread;
        n.depth = like.depth;
        n.frame = like.frame;
        n.closure = like.closure;
        n.hasVpc = like.hasVpc;
        n.vpc = like.vpc;
        n.vfunc = like.vfunc;
        n.vframe = like.vframe;
        n.jcc = like.jcc;
        n.jccFirst = like.jccFirst;
        n.jccPc = like.jccPc;
        n.scopePc = like.scopePc;
        n.jccDepth = like.jccDepth;
        n.jccFrame = like.jccFrame;
        n.exploration = like.exploration;
    }

    // table.sort's writes, now the order is known: slot i takes load(T3[j][v])
    // from the slot j that held the value i holds now -- equal values in the
    // order they were -- each an entry of the sort's own call, comparator or
    // not.
    void finishSort(lua_State* L, ThreadState& ts, Pending& P)
    {
        const std::ptrdiff_t at = P.sortArg;
        if (at < 0 || at >= L->stacksize || !ttistable(L->stack + at) || hvalue(L->stack + at) != P.sortTable)
            return;
        const TValue object = L->stack[at];
        LuaTable* t = hvalue(&object);
        const auto bitsOf = [](const TValue* v) {
            std::uint64_t bits = 0;
            if (ttisnumber(v))
                std::memcpy(&bits, &v->value.n, sizeof(double));
            else if (iscollectable(v))
                bits = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(v->value.gc));
            else if (ttisboolean(v))
                bits = v->value.b ? 1 : 0;
            return bits * 31 + static_cast<std::uint64_t>(v->tt);
        };
        std::unordered_map<std::uint64_t, std::vector<std::size_t>> before;
        for (std::size_t j = P.sortValues.size(); j-- > 0;)
            before[bitsOf(&P.sortValues[j])].push_back(j);
        const SymId call = P.histCall && nodes[P.histCall].live ? P.histCall : 0;
        std::vector<Operand> saved = std::move(histOps);
        std::vector<std::tuple<std::size_t, SymId, TValue>> made;
        for (std::size_t i = 0; i < P.sortReads.size(); ++i)
        {
            TValue key;
            setnvalue(&key, static_cast<double>(i + 1));
            const TValue now = *luaH_get(t, &key);
            const auto found = before.find(bitsOf(&now));
            if (found == before.end())
                continue;
            std::vector<std::size_t>& candidates = found->second;
            std::size_t from = P.sortReads.size();
            for (std::size_t c = candidates.size(); c-- > 0;)
                if (sameValue(&P.sortValues[candidates[c]], &now))
                {
                    from = candidates[c];
                    candidates.erase(candidates.begin() + static_cast<std::ptrdiff_t>(c));
                    break;
                }
            if (from == P.sortReads.size())
                continue;
            histOps.clear();
            histOps.push_back(P.sortReads[from]);
            const SymId node = newHistoryNode(L, ts, "load");
            if (call)
                stampLike(nodes[node], nodes[call]);
            made.emplace_back(i + 1, node, now);
        }
        for (const auto& [index, node, value] : made)
        {
            TValue key;
            setnvalue(&key, static_cast<double>(index));
            objectWrite(&object, &key, node, 0, &value);
        }
        histOps = std::move(saved);
    }

    // A parameter on entry: the history of the argument it was bound to, as
    // index 0 of the new activation's register.
    void bindHist(ThreadState& ts, lua_State* L, std::ptrdiff_t slot, SymId hist, std::uint16_t part, std::uint64_t frame)
    {
        if (slot < 0 || slot >= L->stacksize)
            return;
        ensureStack(ts, L);
        Shadow& sh = ts.stack[slot];
        const SymId bound = hist && nodes[hist].live ? hist : 0;
        if (sh.hist != bound)
        {
            ref(bound);
            unref(sh.hist);
        }
        sh.hist = bound;
        sh.histPart = part;
        sh.version = 0;
        sh.frame = frame;
        sh.stamp = 0;
        sh.value = L->stack[slot];
    }

    // --------------------------------------------------------- heap shadows

    void journal(const HeapKey& key)
    {
        if (!spec.active || !spec.journaled.insert(key).second)
            return;
        HeapJournal entry;
        entry.key = key;
        const auto it = heap.find(key);
        entry.had = it != heap.end();
        if (entry.had)
        {
            entry.old = it->second;
            ref(entry.old.s.sym); // the journal's copy is a reference
        }
        spec.journal.push_back(std::move(entry));
    }

    void heapSet(const HeapKey& key, SymId sym, const TValue* expected, const TValue* keyValue, std::uint16_t part = 0)
    {
        journal(key);
        sym = admitTsym(sym);
        if (!sym)
        {
            const auto it = heap.find(key);
            if (it != heap.end())
            {
                unref(it->second.s.sym);
                heap.erase(it);
            }
            return;
        }
        HeapShadow& h = heap[key];
        if (h.s.sym != sym)
        {
            ref(sym);
            unref(h.s.sym);
        }
        h.s.sym = sym;
        h.s.part = part;
        h.s.value = *expected;
        h.writer = emitOrdinal;
        if (keyValue)
            h.key = *keyValue;
    }

    SymId heapTableRead(LuaTable* t, const TValue* key)
    {
        lastPart = 0;
        if (heap.empty() || realMode)
            return 0;
        HeapKey k;
        if (!makeKey(t, key, k))
            return 0;
        const auto it = heap.find(k);
        if (it == heap.end())
            return 0;
        if (!nodes[it->second.s.sym].live || !sameValue(&it->second.s.value, luaH_get(t, key)) || tsymOff(it->second.s.sym))
            return 0;
        lastPart = it->second.s.part;
        return it->second.s.sym;
    }

    void heapTableWrite(LuaTable* t, const TValue* key, SymId sym, const TValue* value, std::uint16_t part = 0)
    {
        if (!sym)
            return;
        HeapKey k;
        if (!makeKey(t, key, k))
            return;
        heapSet(k, sym, value, key, part);
    }

    // Where an upvalue's value lives. An UpVal is keyed by itself; a value
    // captured by copy is keyed by the closure slot holding it.
    static HeapKey upvalueKey(Closure* cl, int index)
    {
        HeapKey key;
        TValue* ur = &cl->l.uprefs[index];
        if (ttisupval(ur))
        {
            key.obj = upvalue(ur);
            key.tag = 10;
        }
        else
        {
            key.obj = ur;
            key.tag = 11;
        }
        return key;
    }

    static const TValue* upvalueValue(Closure* cl, int index)
    {
        const TValue* ur = &cl->l.uprefs[index];
        return ttisupval(ur) ? upvalue(ur)->v : ur;
    }

    SymId upvalueSym(ThreadState& ts, lua_State* L, Closure* cl, int index)
    {
        if (realMode)
        {
            lastPart = 0;
            return 0;
        }
        TValue* ur = &cl->l.uprefs[index];
        if (ttisupval(ur))
        {
            UpVal* uv = upvalue(ur);
            if (uv->v != &uv->u.value)
            {
                const std::ptrdiff_t slot = uv->v - L->stack;
                if (slot >= 0 && slot < L->stacksize)
                    return slotSym(ts, L, slot);
                // open on another thread's stack: a callback probe's
                // registering thread is looked at; any other, not
                ThreadState* ots = nullptr;
                if (lua_State* owner = stackOwner(L, uv->v, ots))
                    return slotSym(*ots, owner, uv->v - owner->stack);
                return 0;
            }
        }
        const HeapKey key = upvalueKey(cl, index);
        const auto it = heap.find(key);
        if (it == heap.end() || !nodes[it->second.s.sym].live || !sameValue(&it->second.s.value, upvalueValue(cl, index))
            || tsymOff(it->second.s.sym))
            return 0;
        return it->second.s.sym;
    }

    // -------------------------------------------------- containers and vregs

    int weakLookup(const TValue* object)
    {
        if (!weak)
            return -1;
        const TValue* found = luaH_get(weak, object);
        if (!ttisnumber(found))
            return -1;
        return static_cast<int>(nvalue(found));
    }

    void weakInsert(lua_State* L, const TValue* object, int id)
    {
        if (!weak)
            return;
        TValue* slot = luaH_set(L, weak, object);
        setnvalue(slot, id);
        luaC_barriert(L, weak, object);
        holdContainer(L, id, object);
    }

    // id -> the container itself, held weakly: an entry of it names it.
    void holdContainer(lua_State* L, int id, const TValue* object)
    {
        if (!containerObjects || id < 0 || !iscollectable(object))
            return;
        TValue* slot = luaH_setnum(L, containerObjects, id + 1);
        setobj(L, slot, object);
        luaC_barriert(L, containerObjects, object);
    }

    // A vread's or vwrite's value, held until the callback of the instruction
    // that made it has run: what the callback is handed as `rawvalue`. Only
    // the real run's (a probe's objects die with it), and only while a callback
    // is set.
    void holdLive(lua_State* L, SymId id, const TValue* value)
    {
        if (callbackRef == LUA_NOREF || spec.active || !liveValues || !value || !id || !nodes[id].live)
            return;
        TValue key;
        setnvalue(&key, static_cast<double>(nodes[id].seq));
        TValue* slot = luaH_set(L, liveValues, &key);
        setobj(L, slot, value);
        luaC_barriert(L, liveValues, value);
        liveHeld = true;
    }

    void dropLive()
    {
        if (liveHeld && liveValues)
            luaH_clear(liveValues);
        liveHeld = false;
    }

    int newContainer(std::string label, int kind)
    {
        const int id = static_cast<int>(containers.size());
        if (label.empty())
            label = (kind == 0 ? "ctx" : "v") + std::to_string(id);
        containers.push_back({std::move(label), kind});
        return id;
    }

    // The container id of a table or buffer, or -1. A `code` table is not
    // virtual context: its reads are constants (isCode), so it is never one.
    int containerOf(lua_State* L, ThreadState& ts, const TValue* object)
    {
        const int id = containerOfAny(L, ts, object);
        return id >= 0 && containers[id].code ? -1 : id;
    }

    // symbolic.tsym_remove: a slot of a declared container that is no longer
    // virtual context at this level.
    bool exempt(const TValue* object, const TValue* key) const
    {
        if (exemptSlots.empty() || !key || !iscollectable(object))
            return false;
        HeapKey k;
        return makeKey(object->value.gc, key, k) && exemptSlots.count(k) != 0;
    }

    // ...and bytes of a declared buffer.
    bool exemptAt(const void* buffer, double offset) const
    {
        if (exemptBytes.empty())
            return false;
        const auto it = exemptBytes.find(buffer);
        if (it == exemptBytes.end())
            return false;
        for (const auto& [from, width] : it->second)
            if (offset >= from && offset < static_cast<double>(from) + width)
                return true;
        return false;
    }

    // The container a read or write of object[key] is virtual context of, or
    // -1 (not one, or that slot was taken out by tsym_remove).
    int slotContainer(lua_State* L, ThreadState& ts, const TValue* object, const TValue* key)
    {
        const int id = containerOf(L, ts, object);
        return id >= 0 && exempt(object, key) ? -1 : id;
    }

    // Whether `object` is a table declared with `{ "code", ... }`.
    bool isCode(lua_State* L, ThreadState& ts, const TValue* object)
    {
        if (!ttistable(object))
            return false;
        const int id = containerOfAny(L, ts, object);
        return id >= 0 && containers[id].code;
    }

    // The container id of a table or buffer, code included, or -1. Proto
    // rules are checked against the running frame; a match is promoted to an
    // identity entry so closures that reach the same table from another frame
    // see it too.
    int containerOfAny(lua_State* L, ThreadState& ts, const TValue* object)
    {
        if (realMode || (!ttistable(object) && !ttisbuffer(object)))
            return -1;
        const int known = weakLookup(object);
        if (known >= 0)
            return known;
        const Current& cur = ts.cur;
        if (!cur.proto || !cur.rules)
            return -1;
        for (const ProtoRule& rule : *cur.rules)
        {
            const TValue* held = nullptr;
            if (rule.what == 0 && !rule.liveAt(cur.pc))
                continue;
            if (rule.what == 0)
            {
                const std::ptrdiff_t slot = cur.baseOff + rule.index;
                if (slot >= 0 && slot < L->stacksize)
                    held = L->stack + slot;
            }
            else if (rule.what == 1 && cur.closure && rule.index < cur.closure->nupvalues)
            {
                held = upvalueValue(cur.closure, rule.index);
            }
            if (!held || held->tt != object->tt || held->value.gc != object->value.gc)
                continue;
            // A fresh id per activation, sharing the rule's label.
            const int id = newContainer(containers[rule.id].label, 0);
            // A per-activation register file says whose it is. A table every
            // activation shares (by default, one reached through an upvalue:
            // the globals, the virtual upvalues) has no owner.
            containers[id].shared = containers[rule.id].shared;
            containers[id].code = containers[rule.id].code;
            if (!containers[id].shared)
            {
                computeVpc(L, ts);
                containers[id].owner = ts.cur.vfunc;
            }
            weakInsert(L, object, id);
            return id;
        }
        return -1;
    }

    const std::vector<ProtoRule>* rulesFor(const Proto* p)
    {
        if (protoRules.empty())
            return nullptr;
        const auto it = protoRules.find(p);
        return it == protoRules.end() ? nullptr : &it->second;
    }

    int registerVreg(const Proto* p, int reg, int pc = -1, bool write = false)
    {
        if (realMode)
            return -1;
        const int next = write && pc >= 0 && pc < p->sizecode ? pc + Luau::getOpLength(static_cast<LuauOpcode>(LUAU_INSN_OP(p->code[pc]))) : -1;
        if (const auto* rules = rulesFor(p))
            for (const ProtoRule& rule : *rules)
                if (rule.what == 2 && rule.index == reg && (write ? rule.writableAt(pc, next) : rule.liveAt(pc)))
                    return rule.id;
        return -1;
    }

    int upvalueVreg(Closure* cl, int index)
    {
        if (realMode)
            return -1;
        if (const auto* rules = rulesFor(cl->l.p))
            for (const ProtoRule& rule : *rules)
                if (rule.what == 3 && rule.index == index)
                    return rule.id;
        if (upvalVregs.empty())
            return -1;
        const auto it = upvalVregs.find(upvalueKey(cl, index));
        return it == upvalVregs.end() ? -1 : it->second;
    }

    // Whether `t` is where the running code's globals live: its closure's
    // environment, the thread's globals, or a table either reaches through
    // __index (an executor environment keeps its globals behind one).
    bool isEnvironment(lua_State* L, const ThreadState& ts, const LuaTable* t) const
    {
        const LuaTable* roots[2] = {ts.cur.closure ? ts.cur.closure->env : nullptr,
            L->gt};
        for (const LuaTable* env : roots)
            for (int hop = 0; env && hop < 4; ++hop)
            {
                if (env == t)
                    return true;
                if (!env->metatable)
                    break;
                const TValue* index = luaH_getstr(env->metatable, L->global->tmname[TM_INDEX]);
                env = ttistable(index) ? hvalue(index) : nullptr;
            }
        return false;
    }

    int globalByName(const TValue* key) const
    {
        if (realMode || globalVregs.empty() || !key || !ttisstring(key))
            return -1;
        const auto it = globalVregs.find(std::string(getstr(tsvalue(key)), tsvalue(key)->len));
        return it == globalVregs.end() ? -1 : it->second;
    }

    // A declared global read or written by indexing a table: only when the
    // table is an environment of the running code.
    int globalVreg(lua_State* L, const ThreadState& ts, const TValue* table, const TValue* key) const
    {
        const int id = globalByName(key);
        return id >= 0 && ttistable(table) && isEnvironment(L, ts, hvalue(table)) ? id : -1;
    }

    // A global's value as code would read it: raw, then through __index tables.
    static const TValue* lookupGlobal(lua_State* L, const LuaTable* env, const TValue* key)
    {
        for (int hop = 0; env && hop < 4; ++hop)
        {
            const TValue* v = luaH_get(const_cast<LuaTable*>(env), key);
            if (!ttisnil(v) || !env->metatable)
                return v;
            const TValue* index = luaH_getstr(env->metatable, L->global->tmname[TM_INDEX]);
            env = ttistable(index) ? hvalue(index) : nullptr;
        }
        return nullptr;
    }

    int slotVreg(const TValue* table, const TValue* key)
    {
        if (realMode || slotVregs.empty() || !ttistable(table))
            return -1;
        HeapKey k;
        if (!makeKey(hvalue(table), key, k))
            return -1;
        const auto it = slotVregs.find(k);
        return it == slotVregs.end() ? -1 : it->second;
    }

    // ------------------------------------------------------------ builtins

    void buildBuiltins(lua_State* L);

    Builtin builtinOf(const Closure* cl) const
    {
        if (!cl || !cl->isC)
            return Builtin::None;
        const auto it = builtins.find(cl->c.f);
        if (it != builtins.end())
            return it->second;
        if (extraPure.count(cl->c.f))
            return Builtin::Pure;
        return Builtin::None;
    }

    // ------------------------------------------------------- speculation

    void snapshotTable(LuaTable* t)
    {
        if (!spec.active || spec.created.count(t) || spec.tables.count(t))
            return;
        TableSnap& s = spec.tables[t];
        s.tmcache = t->tmcache;
        s.readonly = t->readonly;
        s.safeenv = t->safeenv;
        s.lsizenode = t->lsizenode;
        s.nodemask8 = t->nodemask8;
        s.sizearray = t->sizearray;
        s.lastfree = t->lastfree;
        s.metatable = t->metatable;
        s.dummy = t->node == &luaH_dummynode;
        s.array.assign(t->array, t->array + t->sizearray);
        if (!s.dummy)
            s.node.assign(t->node, t->node + sizenode(t));
    }

    // A store to a key a table lacks goes through __newindex: when that is a
    // table the write lands THERE, so every table along the chain is saved. A
    // C __newindex could write anywhere; a Lua one runs as traced code.
    void snapshotStoreTarget(lua_State* L, LuaTable* h, const TValue* key)
    {
        for (int guard = 0; h && guard < 16; ++guard)
        {
            snapshotTable(h);
            if (!h->metatable || (key && !ttisnil(luaH_get(h, key))))
                return;
            const TValue* handler = luaH_getstr(h->metatable, L->global->tmname[TM_NEWINDEX]);
            if (ttistable(handler))
                h = hvalue(handler);
            else if (ttisfunction(handler) && clvalue(handler)->isC)
                throw SpecAbort{"c-newindex"};
            else
                return;
        }
    }

    void snapshotBuffer(Buffer* b)
    {
        if (!spec.active || spec.created.count(b) || spec.buffers.count(b))
            return;
        spec.buffers[b].assign(b->data, b->data + b->len);
    }

    void snapshotUpvalue(UpVal* uv)
    {
        if (!spec.active || spec.upvals.count(uv))
            return;
        spec.upvals[uv] = *uv->v;
    }

    void restoreTable(lua_State* L, LuaTable* t, TableSnap& s)
    {
        if (t->sizearray != s.sizearray)
        {
            luaM_reallocarray(L, t->array, t->sizearray, s.sizearray, TValue, t->memcat);
            t->sizearray = s.sizearray;
        }
        const bool currentDummy = t->node == &luaH_dummynode;
        if (s.dummy)
        {
            if (!currentDummy)
            {
                luaM_freearray(L, t->node, sizenode(t), LuaNode, t->memcat);
                t->node = const_cast<LuaNode*>(&luaH_dummynode);
            }
        }
        else if (currentDummy || t->lsizenode != s.lsizenode)
        {
            if (!currentDummy)
                luaM_freearray(L, t->node, sizenode(t), LuaNode, t->memcat);
            t->node = luaM_newarray(L, s.node.size(), LuaNode, t->memcat);
        }
        if (!s.array.empty())
            std::memcpy(t->array, s.array.data(), s.array.size() * sizeof(TValue));
        if (!s.dummy)
            std::memcpy(t->node, s.node.data(), s.node.size() * sizeof(LuaNode));
        t->tmcache = s.tmcache;
        t->readonly = s.readonly;
        t->safeenv = s.safeenv;
        t->lsizenode = s.lsizenode;
        t->nodemask8 = s.nodemask8;
        t->lastfree = s.lastfree;
        t->metatable = s.metatable;
        if (isblack(obj2gco(t)))
            luaC_barrierback(L, obj2gco(t), &t->gclist);
    }

    void take(lua_State* L, ThreadState& ts, Snapshot& snap)
    {
        snap.stackSize = L->stacksize;
        snap.stack.assign(L->stack, L->stack + L->stacksize);
        snap.top = L->top - L->stack;
        snap.base = L->base - L->stack;
        snap.ciIndex = static_cast<int>(L->ci - L->base_ci);
        snap.cis.resize(static_cast<std::size_t>(snap.ciIndex) + 1);
        for (int i = 0; i <= snap.ciIndex; ++i)
        {
            const CallInfo& ci = L->base_ci[i];
            snap.cis[i].copy = ci;
            snap.cis[i].base = ci.base - L->stack;
            snap.cis[i].func = ci.func - L->stack;
            snap.cis[i].top = ci.top - L->stack;
        }
        for (UpVal* uv = L->openupval; uv; uv = uv->u.open.threadnext)
        {
            snap.open.push_back(uv);
            snap.openSlots.push_back(uv->v - L->stack);
        }
        snap.nCcalls = L->nCcalls;
        snap.baseCcalls = L->baseCcalls;
        snap.userdata = L->userdata;
        snap.status = L->status;
        snap.isactive = L->isactive;
        snap.cachedslot = L->cachedslot;
        snap.namecall = L->namecall;
        snap.interrupt = L->global->cb.interrupt;
        snap.thread = ts;
        snap.upvalHist = upvalHist;
        snap.upvalOrder = upvalOrder;
        snap.vipObjectStamp = vipObjectStamp;
        // the snapshot's copies are references until it is restored
        for (const Shadow& sh : snap.thread.stack)
        {
            ref(sh.sym);
            ref(sh.hist);
        }
        for (const auto& [k, h] : snap.upvalHist)
            ref(h.hist);
        openSnapshots.push_back(&snap);
    }

    void restore(lua_State* L, ThreadState& ts, Snapshot& snap)
    {
        if (const auto it = std::find(openSnapshots.begin(), openSnapshots.end(), &snap); it != openSnapshots.end())
            openSnapshots.erase(it);
        std::unordered_set<UpVal*> before(snap.open.begin(), snap.open.end());

        // Values of upvalues that were closed when the path wrote them. One
        // that was open before the path is skipped: it is reopened below and
        // its value is the stack slot, restored with the stack.
        for (auto& [uv, value] : spec.upvals)
        {
            if (before.count(uv))
                continue;
            *uv->v = value;
            luaC_barrier(L, uv, &value);
        }

        // Upvalues the path opened are closed and unlinked.
        for (UpVal* uv = L->openupval; uv;)
        {
            UpVal* next = uv->u.open.threadnext;
            if (!before.count(uv))
                luaF_closeupval(L, uv, false);
            uv = next;
        }
        // Ones open before the path that it closed (a loop's CLOSEUPVALS, the
        // CLOSEUPVALS ahead of a return) are reopened: pointed back at their
        // slot and linked into the global open list. Open upvalues are never
        // black, and closing may have blackened one.
        global_State* g = L->global;
        for (std::size_t i = 0; i < snap.open.size(); ++i)
        {
            UpVal* uv = snap.open[i];
            if (uv->v != &uv->u.value)
                continue;
            uv->v = L->stack + snap.openSlots[i];
            uv->u.open.prev = &g->uvhead;
            uv->u.open.next = g->uvhead.u.open.next;
            uv->u.open.next->u.open.prev = uv;
            g->uvhead.u.open.next = uv;
            if (isblack(obj2gco(uv)))
                resetbit(obj2gco(uv)->gch.marked, BLACKBIT);
        }
        L->openupval = nullptr;
        for (auto it = snap.open.rbegin(); it != snap.open.rend(); ++it)
        {
            (*it)->u.open.threadnext = L->openupval;
            L->openupval = *it;
        }

        for (int i = 0; i < snap.stackSize && i < L->stacksize; ++i)
            L->stack[i] = snap.stack[static_cast<std::size_t>(i)];
        for (int i = 0; i <= snap.ciIndex; ++i)
        {
            CallInfo& ci = L->base_ci[i];
            ci = snap.cis[i].copy;
            ci.base = L->stack + snap.cis[i].base;
            ci.func = L->stack + snap.cis[i].func;
            ci.top = L->stack + snap.cis[i].top;
        }
        L->ci = L->base_ci + snap.ciIndex;
        L->top = L->stack + snap.top;
        L->base = L->stack + snap.base;
        L->nCcalls = snap.nCcalls;
        L->baseCcalls = snap.baseCcalls;
        L->userdata = snap.userdata;
        L->status = snap.status;
        L->isactive = snap.isactive;
        L->cachedslot = snap.cachedslot;
        L->namecall = snap.namecall;
        L->global->cb.interrupt = snap.interrupt;
        luaC_threadbarrier(L);

        for (auto& [t, s] : spec.tables)
            restoreTable(L, t, s);
        for (auto& [b, bytes] : spec.buffers)
            if (bytes.size() == b->len)
                std::memcpy(b->data, bytes.data(), bytes.size());
        for (auto& [slot, saved] : spec.uprefs)
        {
            *slot = saved.second;
            luaC_barrier(L, saved.first, &saved.second);
        }

        // Each journal holds its own counted copy; putting it back hands that
        // reference to the restored state, and what the path left goes.
        for (auto it = spec.journal.rbegin(); it != spec.journal.rend(); ++it)
        {
            const auto current = heap.find(it->key);
            if (current != heap.end())
                unref(current->second.s.sym);
            if (it->had)
                heap[it->key] = it->old;
            else
                heap.erase(it->key);
        }
        // what the path's transfers and events took from T-symbols
        for (auto it = spec.tsymJournal.rbegin(); it != spec.tsymJournal.rend(); ++it)
        {
            if (it->second)
                tsymStates[it->first] = *it->second;
            else
                tsymStates.erase(it->first);
        }
        for (const Shadow& sh : ts.stack)
        {
            unref(sh.sym);
            unref(sh.hist);
        }
        // which output table the thread writes and where it came from are
        // not part of what a path changed
        {
            const std::uint32_t number = ts.outputThread;
            lua_State* registeredBy = ts.registeredBy;
            lua_State* home = ts.home;
            ts = snap.thread;
            ts.outputThread = number;
            ts.registeredBy = registeredBy;
            ts.home = home;
        }
        for (const auto& [k, h] : upvalHist)
            unref(h.hist);
        upvalHist = std::move(snap.upvalHist);
        upvalOrder = snap.upvalOrder;
        vipObjectStamp = snap.vipObjectStamp;
        for (auto it = spec.slotJournal.rbegin(); it != spec.slotJournal.rend(); ++it)
        {
            const auto current = slotWrites.find(it->first);
            if (current != slotWrites.end())
                unref(current->second.node);
            if (it->second)
                slotWrites[it->first] = *it->second;
            else
                slotWrites.erase(it->first);
        }
        for (auto it = spec.objectJournal.rbegin(); it != spec.objectJournal.rend(); ++it)
        {
            if (it->second)
                objects[it->first] = *it->second;
            else
                objects.erase(it->first);
        }
        for (auto it = spec.bufferJournal.rbegin(); it != spec.bufferJournal.rend(); ++it)
        {
            const auto current = bufferHist.find(it->first);
            if (current != bufferHist.end())
                dropBufferHist(current);
            if (it->second)
            {
                bufferRuns += it->second->runs.size();
                bufferHist[it->first] = std::move(*it->second);
            }
        }
    }

    void explore(lua_State* L, ThreadState& ts, int limit);
    // `inner`: what is explored inside the path (see Spec::innerLimit)
    void explore(lua_State* L, ThreadState& ts, int limit, Budget inner);
    struct JccDecision
    {
        bool explore = true;
        // "!": the jump goes the other way, and neither side is explored
        bool invert = false;
        Budget budget;
    };
    JccDecision askJccCallback(lua_State* L, ThreadState& ts, Budget budget);
    void probeCallback(lua_State* L, ThreadState& ts, const CallbackProbe& probe);

    // symbolic.vip (see Engine::Vip)
    // What the VIP holds now: its stamp (whose it is), the write that put it
    // there and the value; a register's slot, an upvalue's closure.
    struct VipRead
    {
        VipStamp* stamp = nullptr;
        SymId node = 0;
        TValue value{};
        std::ptrdiff_t slot = -1;
        Closure* closure = nullptr;
        std::uint64_t frame = 0;
    };
    bool readVip(lua_State* L, ThreadState& ts, VipRead& out);
    void detectVip(lua_State* L, ThreadState& ts);
    void forgetVipFound();
    // The functions whose locals can be read (callbacks' data names registers
    // by them): those running on this thread and on a probe's registering
    // threads, and every function inside one -- protos are not tracked once
    // they could be freed.
    std::unordered_set<const Proto*> liveProtos(lua_State* L)
    {
        std::unordered_set<const Proto*> live;
        std::vector<const Proto*> work;
        const auto running = [&](lua_State* T) {
            for (CallInfo* ci = T->ci; ci > T->base_ci; --ci)
                if (ttisfunction(ci->func) && !clvalue(ci->func)->isC)
                    work.push_back(clvalue(ci->func)->l.p);
        };
        for (lua_State* T = L; T; T = threads.count(T) ? threads.at(T).registeredBy : nullptr)
        {
            running(T);
            if (work.size() > 4096)
                break;
        }
        while (!work.empty() && live.size() < 65536)
        {
            const Proto* p = work.back();
            work.pop_back();
            if (!live.insert(p).second)
                continue;
            for (int i = 0; i < p->sizep; ++i)
                work.push_back(p->p[i]);
        }
        return live;
    }
    void askVip(lua_State* L, ThreadState& ts);
    void exploreVip(lua_State* L, ThreadState& ts, const VipWrite& write, const TValue& value, const std::string& condition, Budget budget);
    void removeVip(lua_State* L);

    // ------------------------------------------------------------ the step

    void before(lua_State* L);
    // afterInstruction for this level: the jcc exploration and callback probes
    // its handlers or options asked for.
    void after(lua_State* L);
    void commit(lua_State* L, ThreadState& ts, int depth, int pcNow);
    void detectFrame(lua_State* L, ThreadState& ts, int depth, Closure* cl, Proto* p);
    void process(lua_State* L, ThreadState& ts, int depth, Closure* cl, Proto* p, const Instruction* pc);
    void recordHistory(lua_State* L, ThreadState& ts, Pending& P, Closure* cl, Proto* p, const Instruction* pc);
    void emitReal(lua_State* L, ThreadState& ts, Pending& P, Proto* p, const Instruction* pc, int depth);
    std::string historyText(lua_State* L, ThreadState& ts, int reg, int limit);
    std::string objectHistoryText(lua_State* L, ThreadState& ts, const TValue* object, const TValue* key, int limit);
    std::string historyWalk(const std::vector<SymId>& starts, std::uint64_t startFrame, int limit);
    void objectCall(lua_State* L, ThreadState& ts, Pending& P, const TValue* calleeValue, int firstArg);

    // per-instruction helpers
    SymId regSym(lua_State* L, ThreadState& ts, int reg)
    {
        Current& cur = ts.cur;
        cur.reads.push_back(reg);
        const int vreg = cur.rules ? registerVreg(cur.proto, reg, cur.pc) : -1;
        if (vreg >= 0)
        {
            const std::ptrdiff_t slot = cur.baseOff + reg;
            std::vector<Operand> none;
            const SymId id = newNode(L, ts, Kind::VRead, std::move(none));
            Node& n = nodes[id];
            n.container = vreg;
            n.label = containers[vreg].label;
            if (slot >= 0 && slot < L->stacksize)
                n.value = renderValue(L->stack + slot);
            return id;
        }
        return slotSym(ts, L, cur.baseOff + reg);
    }

    // Whether reading `reg` would produce a symbol: a live shadow, or a
    // register the running prototype declares to be a vreg. No side effects,
    // nothing allocated -- the precheck every concrete instruction takes.
    bool peek(lua_State* L, ThreadState& ts, int reg)
    {
        const Current& cur = ts.cur;
        if (cur.registerVregs && registerVreg(cur.proto, reg, cur.pc) >= 0)
            return true;
        const std::ptrdiff_t slot = cur.baseOff + reg;
        if (slot < 0 || static_cast<std::size_t>(slot) >= ts.stack.size() || slot >= L->stacksize)
            return false;
        const Shadow& sh = ts.stack[slot];
        return sh.sym && nodes[sh.sym].live && sameValue(&sh.value, L->stack + slot) && !tsymOff(sh.sym);
    }

    Operand regOperand(lua_State* L, ThreadState& ts, int reg)
    {
        Operand op;
        lastPart = 0;
        op.sym = regSym(L, ts, reg);
        op.part = op.sym ? lastPart : 0;
        if (!op.sym)
        {
            const std::ptrdiff_t slot = ts.cur.baseOff + reg;
            if (slot >= 0 && slot < L->stacksize)
            {
                op.value = L->stack[slot];
                op.lazy = true;
            }
            else
            {
                op.text = "?";
            }
        }
        op.reg = static_cast<std::int16_t>(reg);
        fillHistory(L, ts, op, ts.cur.baseOff + reg);
        return op;
    }

    // The register state an operand was read in: its history node and index.
    void fillHistory(lua_State* L, ThreadState& ts, Operand& op, std::ptrdiff_t slot)
    {
        if (op.sym)
        {
            op.hist = op.sym;
            op.histPart = op.part;
        }
        else
        {
            op.hist = slotHist(ts, L, slot);
            op.histPart = lastHistPart;
        }
        op.version = -1;
        op.regFrame = frameAt(ts, ts.cur.depth);
        if (slot >= 0 && static_cast<std::size_t>(slot) < ts.stack.size())
        {
            const Shadow& sh = ts.stack[slot];
            if (sh.frame == op.regFrame && op.regFrame)
                op.version = sh.version;
        }
    }

    // A register as an input of a history node: no vread is made and nothing
    // is recorded as read -- the T-sym handler has done that already.
    Operand histOperand(lua_State* L, ThreadState& ts, int reg)
    {
        Operand op;
        op.reg = static_cast<std::int16_t>(reg);
        const std::ptrdiff_t slot = ts.cur.baseOff + reg;
        if (slot >= 0 && slot < L->stacksize)
        {
            op.value = L->stack[slot];
            op.lazy = true;
        }
        else
        {
            op.text = "?";
        }
        const SymId s = slotSym(ts, L, slot);
        const std::uint16_t part = lastPart;
        fillHistory(L, ts, op, slot);
        if (s)
        {
            op.hist = s;
            op.histPart = part;
        }
        return op;
    }

    // An upvalue as an input: an open one is a register of the frame that
    // owns it; a closed or captured one has the history it was closed with.
    Operand upvalueOperand(lua_State* L, ThreadState& ts, Closure* cl, int index)
    {
        Operand op = textOperand("U" + std::to_string(index + 1));
        if (index < 0 || index >= cl->nupvalues)
            return op;
        const TValue* ur = &cl->l.uprefs[index];
        const TValue* value = ur;
        const void* key = ur;
        if (ttisupval(ur))
        {
            UpVal* uv = upvalue(ur);
            value = uv->v;
            key = uv;
            if (uv->v != &uv->u.value)
            {
                ThreadState* ots = &ts;
                lua_State* owner = L;
                if (!(uv->v >= L->stack && uv->v < L->stack + L->stacksize))
                    owner = stackOwner(L, uv->v, ots); // a probe's registering thread
                if (owner)
                {
                    const std::ptrdiff_t slot = uv->v - owner->stack;
                    const SymId s = slotSym(*ots, owner, slot);
                    op.hist = s ? s : slotHist(*ots, owner, slot);
                    op.histPart = s ? lastPart : lastHistPart;
                }
                return op; // open on another thread's stack: that thread's engine
            }
        }
        const auto it = upvalHist.find(key);
        if (it != upvalHist.end() && it->second.hist && nodes[it->second.hist].live && sameValue(&it->second.value, value))
        {
            op.hist = it->second.hist;
            op.histPart = it->second.part;
        }
        return op;
    }

    void closedWith(const void* key, SymId hist, std::uint16_t part, const TValue* value)
    {
        if (realMode || committingReal)
            hist = 0;
        if (!hist)
        {
            const auto it = upvalHist.find(key);
            if (it != upvalHist.end())
            {
                unref(it->second.hist);
                upvalHist.erase(it);
            }
            return;
        }
        UpHist& h = upvalHist[key];
        if (h.hist != hist)
        {
            ref(hist);
            unref(h.hist);
        }
        h.hist = hist;
        h.part = part;
        h.order = ++upvalOrder;
        h.value = *value;
    }

    // Open upvalues at or above `level` are about to close: they keep the
    // history of the register they were.
    void closingUpvalues(lua_State* L, ThreadState& ts, StkId level)
    {
        for (UpVal* uv = L->openupval; uv && uv->v >= level; uv = uv->u.open.threadnext)
        {
            const std::ptrdiff_t slot = uv->v - L->stack;
            const SymId s = slotSym(ts, L, slot);
            const std::uint16_t part = lastPart;
            const SymId h = s ? s : slotHist(ts, L, slot);
            closedWith(uv, h, s ? part : lastHistPart, uv->v);
        }
    }

    static Operand valueOperand(const TValue* v)
    {
        Operand op;
        if (v)
        {
            op.value = *v;
            op.lazy = true;
        }
        else
        {
            op.text = "?";
        }
        return op;
    }

    // A concrete operand as text: a container by its label, a table created
    // by this same virtual instruction as {}, anything else by
    // renderOperandValue.
    std::string renderConcrete(lua_State* L, ThreadState& ts, const TValue* v)
    {
        if (ttistable(v) || ttisbuffer(v))
        {
            const int id = weakLookup(v);
            if (id >= 0)
                return containers[id].label;
        }
        if (ttistable(v) && freshTable)
        {
            const TValue* createdAt = luaH_get(freshTable, v);
            if (ttisnumber(createdAt))
            {
                computeVpc(L, ts);
                if (nvalue(createdAt) == (ts.cur.hasVpc ? ts.cur.vpc : -1))
                    return "{}";
            }
        }
        return renderOperandValue(v);
    }

    // A concrete value as an operand: a registered container by its label, a
    // virtualized function by its virtual-function identity (compile() turns
    // that into F<n>), anything else by renderValue.
    std::string renderOperandValue(const TValue* v)
    {
        if (ttistable(v) || ttisbuffer(v))
        {
            const int id = weakLookup(v);
            if (id >= 0)
                return containers[id].label;
        }
        if (ttisfunction(v) && !clvalue(v)->isC)
        {
            Closure* cl = clvalue(v);
            const auto rule = vpcRules.find(cl->l.p);
            if (rule != vpcRules.end())
            {
                const void* identity = cl;
                if (rule->second.vfuncWhat == 1 && rule->second.vfuncIndex < cl->nupvalues)
                {
                    const TValue* up = upvalueValue(cl, rule->second.vfuncIndex);
                    identity = iscollectable(up) ? static_cast<const void*>(up->value.gc) : nullptr;
                }
                else if (rule->second.vfuncWhat == 0)
                {
                    identity = nullptr; // a register: only known while it runs
                }
                if (identity)
                    return "closure(vfunc:" + address(identity) + ")";
            }
        }
        return renderValue(v);
    }

    static Operand constOperand(const Proto* p, int index)
    {
        return valueOperand(index >= 0 && index < p->sizek ? &p->k[index] : nullptr);
    }

    static Operand textOperand(std::string text)
    {
        Operand op;
        op.text = std::move(text);
        return op;
    }

    static bool anySym(const std::vector<Operand>& operands)
    {
        for (const Operand& op : operands)
            if (op.sym)
                return true;
        return false;
    }

    void writeReg(lua_State* L, ThreadState& ts, Pending& P, int reg, SymId sym, std::uint16_t part = 0)
    {
        Current& cur = ts.cur;
        cur.writes.push_back(reg);
        const int vreg = cur.rules ? registerVreg(cur.proto, reg, cur.pc, true) : -1;
        if (vreg >= 0)
        {
            std::vector<Operand> ops;
            Operand value;
            value.sym = sym;
            if (!sym)
                value.text = "(computed)";
            ops.push_back(std::move(value));
            const SymId id = newNode(L, ts, Kind::VWrite, std::move(ops));
            nodes[id].container = vreg;
            nodes[id].label = containers[vreg].label;
            concretize(id);
        }
        const std::ptrdiff_t slot = cur.baseOff + reg;
        if (!sym && (slot < 0 || static_cast<std::size_t>(slot) >= ts.stack.size() || !ts.stack[slot].sym))
            return;
        P.writes.push_back({slot, sym, part});
    }

    SymId makeVRead(lua_State* L, ThreadState& ts, int container, const TValue* key, const TValue* value,
        std::vector<Operand> operands, const char* fallbackKey = nullptr)
    {
        const SymId id = newNode(L, ts, Kind::VRead, std::move(operands));
        Node& n = nodes[id];
        n.container = container;
        n.label = containers[container].label + (key ? renderKey(key) : (fallbackKey ? fallbackKey : ""));
        n.value = value ? renderValue(value) : "?";
        setEventKey(n, key);
        holdLive(L, id, value);
        return id;
    }

    SymId makeVWrite(lua_State* L, ThreadState& ts, int container, const TValue* key, const TValue* value,
        std::vector<Operand> operands)
    {
        const SymId id = newNode(L, ts, Kind::VWrite, std::move(operands));
        Node& n = nodes[id];
        n.container = container;
        n.label = containers[container].label + (key ? renderKey(key) : "");
        n.value = value ? renderValue(value) : "?";
        setEventKey(n, key);
        // the value about to be written: the store has not run yet
        holdLive(L, id, value);
        concretize(id);
        return id;
    }

    void profileTable(ThreadState& ts, const TValue* table, const TValue* key, bool write, int holderReg, int keyReg);

    // One instruction seen by the profiler alone: count it, and record the
    // table it touches.
    void profileStep(lua_State* L)
    {
        CallInfo* ci = L->ci;
        if (ci == L->base_ci || !ttisfunction(ci->func) || clvalue(ci->func)->isC)
            return;
        Closure* cl = clvalue(ci->func);
        Proto* p = cl->l.p;
        if (p->memcat == kDebuggerMemoryCategory || !ci->savedpc || ci->savedpc <= p->code)
            return;
        ThreadState& ts = threadState(L);
        ts.cur.reset();
        ts.cur.valid = true;
        ts.cur.proto = p;
        ts.cur.closure = cl;
        ts.cur.baseOff = L->base - L->stack;
        ts.cur.pc = static_cast<int>(ci->savedpc - 1 - p->code);
        ts.cur.depth = static_cast<int>(ci - L->base_ci);
        ++protoProfiles[p].instructions;
        const Instruction insn = ci->savedpc[-1];
        const int op = LUAU_INSN_OP(insn);
        const StkId base = L->base;
        const std::uint32_t aux = ts.cur.pc + 1 < p->sizecode ? ci->savedpc[0] : 0;
        switch (op)
        {
        case LOP_GETTABLE: profileTable(ts, base + LUAU_INSN_B(insn), base + LUAU_INSN_C(insn), false, LUAU_INSN_B(insn), LUAU_INSN_C(insn)); break;
        case LOP_SETTABLE: profileTable(ts, base + LUAU_INSN_B(insn), base + LUAU_INSN_C(insn), true, LUAU_INSN_B(insn), LUAU_INSN_C(insn)); break;
        case LOP_GETTABLEKS: profileTable(ts, base + LUAU_INSN_B(insn), &p->k[aux], false, LUAU_INSN_B(insn), -1); break;
        case LOP_SETTABLEKS: profileTable(ts, base + LUAU_INSN_B(insn), &p->k[aux], true, LUAU_INSN_B(insn), -1); break;
        case LOP_GETTABLEN:
        case LOP_SETTABLEN:
        {
            TValue key;
            setnvalue(&key, LUAU_INSN_C(insn) + 1);
            profileTable(ts, base + LUAU_INSN_B(insn), &key, op == LOP_SETTABLEN, LUAU_INSN_B(insn), -1);
            break;
        }
        default:
            break;
        }
    }

    void handleLoad(lua_State* L, ThreadState& ts, Pending& P, int dest, int tableReg, const TValue* key, int keyReg);
    void handleStore(lua_State* L, ThreadState& ts, Pending& P, int srcReg, int tableReg, const TValue* key, int keyReg);
    void handleCall(lua_State* L, ThreadState& ts, Pending& P, Closure* cl, Proto* p, int funcReg, int nargsField,
        int nresultsField, bool namecall, int objectReg, const TValue* methodKey);
    void handleJcc(lua_State* L, ThreadState& ts, Pending& P, Proto* p, const Instruction* pc, std::vector<Operand> ops);
    void modelDebugAccess(lua_State* L, ThreadState& ts, Pending& P, Builtin kind, const std::vector<Operand>& args,
        const std::vector<const TValue*>& argValues);

    // The frame a debug.* level or function argument names, from the frame
    // making the call (level 1).
    static CallInfo* frameFor(lua_State* L, const TValue* where)
    {
        if (ttisnumber(where) || ttisinteger(where))
        {
            const int level = ttisnumber(where) ? static_cast<int>(nvalue(where)) : static_cast<int>(where->value.l);
            if (level < 1 || L->ci - (level - 1) <= L->base_ci)
                return nullptr;
            return L->ci - (level - 1);
        }
        if (ttisfunction(where))
        {
            const Closure* f = clvalue(where);
            for (CallInfo* ci = L->ci; ci > L->base_ci; --ci)
                if (ttisfunction(ci->func) && clvalue(ci->func) == f)
                    return ci;
        }
        return nullptr;
    }
    void speculativeCallPolicy(lua_State* L, ThreadState& ts, Closure* callee, const TValue* calleeValue, int funcReg,
        int objectReg, int nargs, bool namecall);
    bool specMayRun(lua_State* L, Builtin kind, const std::function<const TValue*(int)>& argAt, int argCount, int nest);
};

// The levels, L1 first. Like the single engine before them they live until the
// process ends: a level is never taken apart while its state is referenced.
std::vector<std::unique_ptr<Engine>>& levels()
{
    static auto* list = new std::vector<std::unique_ptr<Engine>>();
    return *list;
}

// L1, the outermost VM: always there.
Engine& engine()
{
    auto& list = levels();
    if (list.empty())
        list.push_back(std::make_unique<Engine>());
    return *list.front();
}

void removeAllSpilled()
{
    for (const auto& level : levels())
        level->removeSpilled();
}

// The level whose probe (a jcc exploration or a callback) is running, if any.
Engine* speculatingLevel()
{
    for (const auto& level : levels())
        if (level->spec.active)
            return level.get();
    return nullptr;
}

// ==================================================== jump decoding/predicting

JumpShape jumpShape(const Instruction* code, int pcIndex)
{
    return jumpShapeOf(code[pcIndex], pcIndex);
}

bool hasEqMetamethod(const TValue* v)
{
    LuaTable* mt = ttistable(v) ? hvalue(v)->metatable : ttisuserdata(v) ? uvalue(v)->metatable : nullptr;
    if (!mt)
        return false;
    TValue key;
    // "__eq" interned through the metatable lookup the VM itself uses.
    const TValue* found = nullptr;
    for (int i = 0; i < sizenode(mt) && mt->node != &luaH_dummynode; ++i)
    {
        const LuaNode* n = &mt->node[i];
        if (n->key.tt != LUA_TSTRING || ttisnil(&n->val))
            continue;
        const TString* name = reinterpret_cast<const TString*>(n->key.value.gc);
        if (name->len == 4 && std::memcmp(getstr(name), "__eq", 4) == 0)
        {
            found = &n->val;
            break;
        }
    }
    (void)key;
    return found != nullptr;
}

// -1 when the outcome depends on a metamethod or a generator call.
int compareEq(const TValue* a, const TValue* b)
{
    if (a->tt != b->tt)
        return 0;
    switch (a->tt)
    {
    case LUA_TNIL:
        return 1;
    case LUA_TBOOLEAN:
        return (a->value.b != 0) == (b->value.b != 0);
    case LUA_TNUMBER:
        return a->value.n == b->value.n;
    case LUA_TINTEGER:
        return a->value.l == b->value.l;
    case LUA_TLIGHTUSERDATA:
        return a->value.p == b->value.p;
    case LUA_TSTRING:
    case LUA_TFUNCTION:
    case LUA_TTHREAD:
    case LUA_TBUFFER:
        return a->value.gc == b->value.gc;
    case LUA_TTABLE:
    case LUA_TUSERDATA:
        if (a->value.gc == b->value.gc)
            return 1;
        return hasEqMetamethod(a) || hasEqMetamethod(b) ? -1 : 0;
    default:
        return -1;
    }
}

int compareLess(const TValue* a, const TValue* b, bool orEqual)
{
    if (ttisnumber(a) && ttisnumber(b))
        return orEqual ? nvalue(a) <= nvalue(b) : nvalue(a) < nvalue(b);
    if (ttisinteger(a) && ttisinteger(b))
        return orEqual ? a->value.l <= b->value.l : a->value.l < b->value.l;
    if (ttisstring(a) && ttisstring(b))
    {
        const int c = luaV_strcmp(tsvalue(a), tsvalue(b));
        return orEqual ? c <= 0 : c < 0;
    }
    return -1;
}

int predictJump(lua_State* L, const Proto* p, int pcIndex)
{
    const Instruction insn = p->code[pcIndex];
    const int op = LUAU_INSN_OP(insn);
    const StkId base = L->base;
    const TValue* ra = base + LUAU_INSN_A(insn);
    const std::uint32_t aux = pcIndex + 1 < p->sizecode ? p->code[pcIndex + 1] : 0;
    const auto reg = [&](std::uint32_t r) -> const TValue* { return base + r; };
    switch (op)
    {
    case LOP_JUMPIF:
        return l_isfalse(ra) ? 0 : 1;
    case LOP_JUMPIFNOT:
        return l_isfalse(ra) ? 1 : 0;
    case LOP_JUMPIFEQ:
    case LOP_JUMPIFNOTEQ:
    {
        const int eq = compareEq(ra, reg(aux));
        if (eq < 0)
            return -1;
        return op == LOP_JUMPIFEQ ? eq : !eq;
    }
    case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTLT:
    case LOP_JUMPIFLE:
    case LOP_JUMPIFNOTLE:
    {
        const bool orEqual = op == LOP_JUMPIFLE || op == LOP_JUMPIFNOTLE;
        const int r = compareLess(ra, reg(aux), orEqual);
        if (r < 0)
            return -1;
        return (op == LOP_JUMPIFLT || op == LOP_JUMPIFLE) ? r : !r;
    }
    case LOP_JUMPXEQKNIL:
        return (ttisnil(ra) ? 1 : 0) != static_cast<int>(LUAU_INSN_AUX_NOT(aux));
    case LOP_JUMPXEQKB:
        return (ttisboolean(ra) && bvalue(ra) == static_cast<int>(LUAU_INSN_AUX_KB(aux)) ? 1 : 0)
            != static_cast<int>(LUAU_INSN_AUX_NOT(aux));
    case LOP_JUMPXEQKN:
    {
        const TValue* kv = &p->k[LUAU_INSN_AUX_KV(aux)];
        return (ttisnumber(ra) && nvalue(ra) == nvalue(kv) ? 1 : 0) != static_cast<int>(LUAU_INSN_AUX_NOT(aux));
    }
    case LOP_JUMPXEQKS:
    {
        const TValue* kv = &p->k[LUAU_INSN_AUX_KV(aux)];
        return (ttisstring(ra) && ra->value.gc == kv->value.gc ? 1 : 0) != static_cast<int>(LUAU_INSN_AUX_NOT(aux));
    }
    case LOP_FORNPREP:
    {
        if (!ttisnumber(ra) || !ttisnumber(ra + 1) || !ttisnumber(ra + 2))
            return -1;
        const double limit = nvalue(ra), step = nvalue(ra + 1), idx = nvalue(ra + 2);
        return (step > 0 ? idx <= limit : limit <= idx) ? 0 : 1;
    }
    case LOP_FORNLOOP:
    {
        if (!ttisnumber(ra) || !ttisnumber(ra + 1) || !ttisnumber(ra + 2))
            return -1;
        const double limit = nvalue(ra), step = nvalue(ra + 1), idx = nvalue(ra + 2) + step;
        return (step > 0 ? idx <= limit : limit <= idx) ? 1 : 0;
    }
    case LOP_CMPPROTO:
    {
        if (!ttisfunction(ra))
            return 1;
        const Closure* cl = clvalue(ra);
        return (cl->isC || cl->l.p->funid != aux) ? 1 : 0;
    }
    default:
        return -1;
    }
}

// =========================================================== builtin catalogue

void Engine::buildBuiltins(lua_State* L)
{
    if (builtinsBuilt)
        return;
    builtinsBuilt = true;

    struct Name
    {
        const char* lib;
        const char* name;
        Builtin kind;
    };
    static const Name kNames[] = {
        {nullptr, "unpack", Builtin::Unpack}, {"table", "unpack", Builtin::Unpack},
        {nullptr, "select", Builtin::Select}, {nullptr, "rawget", Builtin::Rawget},
        {nullptr, "rawset", Builtin::Rawset}, {"table", "insert", Builtin::Insert},
        {"table", "remove", Builtin::Remove}, {nullptr, "setmetatable", Builtin::Setmetatable},
        {nullptr, "assert", Builtin::Assert}, {nullptr, "pcall", Builtin::Pcall},
        {nullptr, "xpcall", Builtin::Xpcall}, {"table", "sort", Builtin::Sort},
        {"table", "clear", Builtin::Clear}, {"table", "freeze", Builtin::MutateFirst},
        {"table", "move", Builtin::Move}, {"buffer", "copy", Builtin::BufferCopy},
        {"buffer", "fill", Builtin::BufferWrite},
        {nullptr, "type", Builtin::Pure}, {nullptr, "typeof", Builtin::Pure}, {nullptr, "tostring", Builtin::Pure},
        {nullptr, "tonumber", Builtin::Pure}, {nullptr, "rawequal", Builtin::Pure}, {nullptr, "rawlen", Builtin::Pure},
        {nullptr, "next", Builtin::Pure}, {nullptr, "ipairs", Builtin::Pure}, {nullptr, "pairs", Builtin::Pure},
        {nullptr, "getmetatable", Builtin::Pure}, {nullptr, "error", Builtin::Pure}, {nullptr, "getfenv", Builtin::Pure},
        {nullptr, "newproxy", Builtin::Pure},
        {"table", "concat", Builtin::Pure}, {"table", "pack", Builtin::Pure}, {"table", "find", Builtin::Pure},
        {"table", "create", Builtin::Pure}, {"table", "isfrozen", Builtin::Pure}, {"table", "clone", Builtin::Pure},
        {"table", "maxn", Builtin::Pure}, {"table", "getn", Builtin::Pure}, {"table", "foreach", Builtin::None},
        {"buffer", "create", Builtin::Pure}, {"buffer", "fromstring", Builtin::Pure}, {"buffer", "tostring", Builtin::Pure},
        {"buffer", "len", Builtin::Pure}, {"buffer", "readbits", Builtin::Pure}, {"buffer", "writebits", Builtin::BufferWrite},
        {"buffer", "writestring", Builtin::BufferWrite},
        {"debug", "getlocal", Builtin::DebugGetLocal}, {"debug", "getlocals", Builtin::DebugGetLocals},
        {"debug", "setlocal", Builtin::DebugSetLocal}, {"debug", "getstack", Builtin::DebugGetStack},
        {"debug", "setstack", Builtin::DebugSetStack}, {"debug", "getupvalue", Builtin::DebugGetUpvalue},
        {"debug", "getupvalues", Builtin::DebugGetUpvalues}, {"debug", "setupvalue", Builtin::DebugSetUpvalue},
    };

    // The guest's environment, walked the way the debugger captures it: the
    // thread's globals, then each __index table behind them.
    const int top = lua_gettop(L);
    std::vector<int> chain;
    lua_pushvalue(L, LUA_GLOBALSINDEX);
    for (int depth = 0; depth < 8 && lua_istable(L, -1); ++depth)
    {
        chain.push_back(lua_gettop(L));
        if (!lua_getmetatable(L, -1))
            break;
        lua_pushliteral(L, "__index");
        lua_rawget(L, -2);
        lua_remove(L, -2);
    }
    const auto lookup = [&](const char* lib, const char* name) -> lua_CFunction {
        for (int level : chain)
        {
            if (lib)
            {
                lua_pushstring(L, lib);
                lua_rawget(L, level);
                if (!lua_istable(L, -1))
                {
                    lua_pop(L, 1);
                    continue;
                }
                lua_pushstring(L, name);
                lua_rawget(L, -2);
                lua_remove(L, -2);
            }
            else
            {
                lua_pushstring(L, name);
                lua_rawget(L, level);
            }
            lua_CFunction f = lua_iscfunction(L, -1) ? lua_tocfunction(L, -1) : nullptr;
            lua_pop(L, 1);
            if (f)
                return f;
        }
        return nullptr;
    };
    for (const Name& entry : kNames)
        if (lua_CFunction f = lookup(entry.lib, entry.name))
        {
            if (entry.kind != Builtin::None)
                builtins.emplace(f, entry.kind);
            if (entry.lib)
                libraryNames.emplace(f, std::string(entry.lib) + "." + entry.name);
        }

    // *** A FUNCTION IS A CALLBACK ONLY IF IT IS KEPT TO BE CALLED LATER. ***
    // (O5, owner 2026-10-13) Connect, task.spawn, an OnInvoke: a C function
    // that keeps it. The builtins classified above never do, and neither do
    // these, which read a function (debug.info, getconstants), store it
    // (setfenv) or call it at once (table.foreach). On unknown-obfuscated every
    // closure Luraph made was probed as it went to setfenv -- before its
    // upvalues were filled, so most probes died in Luraph's own code.
    static const std::pair<const char*, const char*> kNeverCall[] = {
        {nullptr, "setfenv"}, {"table", "foreach"}, {"table", "foreachi"},
        {"debug", "info"}, {"debug", "getinfo"}, {"debug", "traceback"}, {"debug", "getconstants"},
        {"debug", "getconstant"}, {"debug", "setconstant"}, {"debug", "getprotos"}, {"debug", "getproto"},
        {nullptr, "getinfo"}, {nullptr, "getconstants"}, {nullptr, "getconstant"}, {nullptr, "setconstant"},
        {nullptr, "getupvalues"}, {nullptr, "getupvalue"}, {nullptr, "setupvalue"}, {nullptr, "getprotos"},
        {nullptr, "getproto"}, {nullptr, "islclosure"}, {nullptr, "iscclosure"}, {nullptr, "isexecutorclosure"},
        {nullptr, "isnewcclosure"}, {nullptr, "clonefunction"}, {nullptr, "getfunctionhash"}, {nullptr, "newcclosure"},
    };
    for (const auto& [lib, name] : kNeverCall)
        if (lua_CFunction f = lookup(lib, name))
            neverCalls.insert(f);
    for (const char* name : {"hookfunction", "replaceclosure"})
        if (lua_CFunction f = lookup(nullptr, name))
            hookFunctions.emplace(f, 1);
    if (lua_CFunction f = lookup(nullptr, "hookmetamethod"))
        hookFunctions.emplace(f, 2);

    // Whole libraries that are pure: every function in them.
    const auto addLibrary = [&](const char* lib, Builtin kind, std::initializer_list<const char*> except) {
        for (int level : chain)
        {
            lua_pushstring(L, lib);
            lua_rawget(L, level);
            if (!lua_istable(L, -1))
            {
                lua_pop(L, 1);
                continue;
            }
            const int t = lua_gettop(L);
            lua_pushnil(L);
            while (lua_next(L, t) != 0)
            {
                if (lua_type(L, -2) == LUA_TSTRING && lua_iscfunction(L, -1))
                {
                    const char* name = lua_tostring(L, -2);
                    bool skip = false;
                    for (const char* e : except)
                        skip = skip || std::strcmp(name, e) == 0;
                    if (!skip)
                        builtins.emplace(lua_tocfunction(L, -1), kind);
                    libraryNames.emplace(lua_tocfunction(L, -1), std::string(lib) + "." + name);
                }
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
            return;
        }
    };
    addLibrary("string", Builtin::Pure, {});
    addLibrary("math", Builtin::Pure, {"random", "randomseed"});
    addLibrary("bit32", Builtin::Pure, {});
    addLibrary("utf8", Builtin::Pure, {});
    addLibrary("vector", Builtin::Pure, {});
    // buffer reads are pure; every write mutates arg 1.
    for (int level : chain)
    {
        lua_pushliteral(L, "buffer");
        lua_rawget(L, level);
        if (!lua_istable(L, -1))
        {
            lua_pop(L, 1);
            continue;
        }
        const int t = lua_gettop(L);
        lua_pushnil(L);
        while (lua_next(L, t) != 0)
        {
            if (lua_type(L, -2) == LUA_TSTRING && lua_iscfunction(L, -1))
            {
                const char* name = lua_tostring(L, -2);
                libraryNames.emplace(lua_tocfunction(L, -1), std::string("buffer.") + name);
                if (std::strncmp(name, "write", 5) == 0)
                {
                    builtins[lua_tocfunction(L, -1)] = Builtin::BufferWrite;
                    bufferOps[lua_tocfunction(L, -1)] = name;
                }
                else if (std::strncmp(name, "read", 4) == 0)
                {
                    builtins.emplace(lua_tocfunction(L, -1), Builtin::Pure);
                    bufferOps[lua_tocfunction(L, -1)] = name;
                }
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        break;
    }
    lua_settop(L, top);
}

// =============================================================== the hot path

const char* historyOpName(int op)
{
    switch (op)
    {
    case LOP_ADD: case LOP_ADDK: return "add";
    case LOP_SUB: case LOP_SUBK: case LOP_SUBRK: return "sub";
    case LOP_MUL: case LOP_MULK: return "mul";
    case LOP_DIV: case LOP_DIVK: case LOP_DIVRK: return "div";
    case LOP_MOD: case LOP_MODK: return "mod";
    case LOP_POW: case LOP_POWK: return "pow";
    case LOP_IDIV: case LOP_IDIVK: return "idiv";
    case LOP_AND: case LOP_ANDK: return "and";
    case LOP_OR: case LOP_ORK: return "or";
    default: return "op";
    }
}

// A callee as a history entry names it: its own name, or its type.
std::string shortName(const TValue* v)
{
    if (ttisfunction(v))
    {
        const Closure* cl = clvalue(v);
        if (cl->isC)
            return cl->c.debugname ? cl->c.debugname : "function";
        return cl->l.p->debugname ? getstr(cl->l.p->debugname) : "function";
    }
    return luaT_typenames[ttype(v)];
}

void Engine::detectFrame(lua_State* L, ThreadState& ts, int depth, Closure* cl, Proto* p)
{
    if (static_cast<int>(ts.frames.size()) <= depth)
        ts.frames.resize(static_cast<std::size_t>(depth) + 1);
    if (static_cast<int>(ts.pending.size()) <= depth)
        ts.pending.resize(static_cast<std::size_t>(depth) + 1);
    FrameInfo& fi = ts.frames[depth];
    const std::ptrdiff_t baseOff = L->base - L->stack;

    Pending* caller = depth >= 1 && ts.pending[depth - 1].valid ? &ts.pending[depth - 1] : nullptr;
    const bool callEntry = caller && caller->call && caller->luaCallee && !caller->entered && caller->callee == cl;
    if (!callEntry && fi.closure == cl && fi.base == baseOff)
        return;

    fi.serial = ++frameSerial;
    fi.closure = cl;
    fi.base = baseOff;
    ts.pending[depth].valid = false;
    // A new level starts in the scope of the nearest live Lua frame below it:
    // the caller, or -- through pcall, a metamethod, a C iterator -- whatever
    // Lua code made the C call that reached it.
    fi.scope = JccContext{};
    for (int below = depth - 1; below >= 0; --below)
    {
        const CallInfo* ci = L->base_ci + below;
        if (!ttisfunction(ci->func) || clvalue(ci->func)->isC)
            continue;
        if (below < static_cast<int>(ts.frames.size()) && ts.frames[below].closure == clvalue(ci->func)
            && ts.frames[below].base == ci->base - L->stack)
            fi.scope = ts.frames[below].scope;
        break;
    }

    const int numparams = p->numparams;
    if (callEntry)
    {
        caller->entered = true;
        if (caller->callSeq)
        {
            if (const std::size_t at = output.find(caller->callSeq); at != EntryLog::npos)
                output.edit(at, [&](Entry& entry) { entry.calleeFrame = fi.serial; });
        }
        else if (caller->callNode && nodes[caller->callNode].live)
        {
            nodes[caller->callNode].calleeFrame = fi.serial;
        }
        const std::ptrdiff_t firstArg = caller->funcSlot + 1;
        if (!p->is_vararg)
        {
            for (int i = caller->nargs; i < numparams; ++i)
                setSlot(ts, L, firstArg + i, 0);
        }
        else
        {
            // PREPVARARGS (never stepped) moved the fixed parameters above the
            // varargs and cleared their old slots.
            for (int i = 0; i < numparams; ++i)
            {
                const SymId s = i < caller->nargs && i < static_cast<int>(caller->argSyms.size()) ? caller->argSyms[i] : 0;
                setSlot(ts, L, baseOff + i, s);
                setSlot(ts, L, firstArg + i, 0);
                bindHist(ts, L, firstArg + i, 0, 0, fi.serial);
            }
        }
        // Each parameter is index 0 of its register here, with the history of
        // the argument it was bound to: the walk goes on into the caller.
        for (int i = 0; i < numparams; ++i)
        {
            const bool passed = i < caller->nargs && i < static_cast<int>(caller->argHists.size());
            bindHist(ts, L, baseOff + i, passed ? caller->argHists[i].first : 0, passed ? caller->argHists[i].second : 0,
                fi.serial);
        }
        return;
    }

    // Entered from C. pcall/xpcall are mapped, so a protected virtual call
    // keeps its argument history; a metamethod gets its operands; anything
    // else starts concrete.
    Pending* protectedCaller = depth >= 2 && ts.pending[depth - 2].valid ? &ts.pending[depth - 2] : nullptr;
    if (protectedCaller && protectedCaller->call && protectedCaller->protectedShift && !protectedCaller->entered
        && protectedCaller->protectedTarget == cl)
    {
        protectedCaller->entered = true;
        for (int i = 0; i < numparams; ++i)
        {
            const std::size_t index = static_cast<std::size_t>(i + protectedCaller->protectedShift);
            setSlot(ts, L, baseOff + i, index < protectedCaller->argSyms.size() ? protectedCaller->argSyms[index] : 0);
            const bool passed = index < protectedCaller->argHists.size();
            bindHist(ts, L, baseOff + i, passed ? protectedCaller->argHists[index].first : 0,
                passed ? protectedCaller->argHists[index].second : 0, fi.serial);
        }
        return;
    }
    if (caller && (!caller->mmArgs.empty() || !caller->mmHists.empty()))
    {
        for (int i = 0; i < numparams; ++i)
        {
            setSlot(ts, L, baseOff + i, i < static_cast<int>(caller->mmArgs.size()) ? caller->mmArgs[i] : 0);
            const bool passed = i < static_cast<int>(caller->mmHists.size());
            bindHist(ts, L, baseOff + i, passed ? caller->mmHists[i].first : 0, passed ? caller->mmHists[i].second : 0,
                fi.serial);
        }
        return;
    }
    for (int i = 0; i < numparams; ++i)
    {
        setSlot(ts, L, baseOff + i, 0);
        bindHist(ts, L, baseOff + i, 0, 0, fi.serial);
    }
    if (p->is_vararg)
        for (std::ptrdiff_t slot = (L->ci->func - L->stack) + 1; slot < baseOff; ++slot)
            setSlot(ts, L, slot, 0);
}

void Engine::commit(lua_State* L, ThreadState& ts, int depth, int pcNow)
{
    Pending& P = ts.pending[depth];
    P.valid = false;
    struct RealCommit
    {
        bool& flag;
        bool saved;
        ~RealCommit() { flag = saved; }
    } realCommit{committingReal, committingReal};
    committingReal = P.real;
    const auto fresh = [&](int fromDepth) {
        return ts.ret.valid && ts.ret.depth == fromDepth && ts.ret.serial > P.serial;
    };
    const std::uint64_t activation = frameAt(ts, depth);

    if (P.call)
    {
        int count = P.nresults;
        if (count < 0)
            count = static_cast<int>((L->top - L->stack) - P.funcSlot);
        count = std::max(0, std::min(count, 1024));
        std::vector<SymId> results;
        bool fromNode = false;
        // A call that was a concrete event is the boundary: what it returns is
        // its result, not the callee's internals. Only a call that was not
        // emitted (plumbing) passes its callee's return symbols through.
        if (P.explicitResults)
            results = P.resultSyms;
        else if (P.callNode && P.transparentCall)
        {
            // A Lua call is not a boundary: what it returns flows on. Its node
            // stands for the result, with the callee's returns as its inputs,
            // so history taken from it reaches into the callee.
            Node& n = nodes[P.callNode];
            if (P.luaCallee && fresh(depth + 1) && n.live && !n.concrete)
                for (const SymId r : ts.ret.syms)
                    if (r)
                    {
                        Operand returned;
                        returned.sym = r;
                        n.operands.push_back(returned);
                        ref(r);
                    }
            fromNode = true;
        }
        else if (P.callNode)
            fromNode = true;
        else if (P.luaCallee && fresh(depth + 1))
            results = ts.ret.syms;
        else if (P.protectedShift && fresh(depth + 2))
        {
            results.push_back(0);
            results.insert(results.end(), ts.ret.syms.begin(), ts.ret.syms.end());
        }
        for (int i = 0; i < count; ++i)
        {
            // A transparent Lua call's node stands for what the callee returned
            // symbolic. A result it returned concrete -- a count, a constant,
            // a fresh table -- stays concrete, with the callee's history behind
            // it (below): a VM helper's `return select("#", ...), {...}` does
            // not make the interpreter's copy loop branch on a symbol.
            const bool concreteReturn = fromNode && P.transparentCall && P.luaCallee && fresh(depth + 1)
                && (static_cast<std::size_t>(i) >= ts.ret.syms.size() || !ts.ret.syms[static_cast<std::size_t>(i)]);
            const SymId s = concreteReturn ? 0 : fromNode ? P.callNode : (i < static_cast<int>(results.size()) ? results[i] : 0);
            setSlot(ts, L, P.funcSlot + i, P.noTsym ? 0 : s, fromNode && !concreteReturn ? static_cast<std::uint16_t>(i) : 0);
            // A result's history: its T-sym; else what a Lua callee returned
            // (the walk goes on into the callee); else the call itself, whose
            // inputs are the callee and every argument register.
            SymId h = s;
            std::uint16_t hp = fromNode && !concreteReturn ? static_cast<std::uint16_t>(i) : 0;
            if (!h)
            {
                const std::size_t r = static_cast<std::size_t>(i);
                if (P.luaCallee && fresh(depth + 1) && r < ts.ret.hists.size())
                {
                    h = ts.ret.hists[r].first;
                    hp = ts.ret.hists[r].second;
                }
                else if (P.protectedShift && fresh(depth + 2) && r > 0 && r - 1 < ts.ret.hists.size())
                {
                    h = ts.ret.hists[r - 1].first;
                    hp = ts.ret.hists[r - 1].second;
                }
                else if (P.histCall && nodes[P.histCall].live)
                {
                    h = P.histCall;
                    hp = static_cast<std::uint16_t>(i);
                }
            }
            writeHist(ts, L, P.funcSlot + i, h, hp, activation, P.serial);
        }
        if (P.callSeq && count > 0 && P.funcSlot < L->stacksize)
        {
            if (const std::size_t at = output.find(P.callSeq); at != EntryLog::npos)
                output.edit(at, [&, rendered = renderOperandValue(L->stack + P.funcSlot)](Entry& entry) { entry.value = rendered; });
        }
        else if (P.callNode && count > 0 && P.funcSlot < L->stacksize && nodes[P.callNode].live && !nodes[P.callNode].concrete)
        {
            nodes[P.callNode].value = renderOperandValue(L->stack + P.funcSlot);
        }
        // The entries of a debug.getlocals/getupvalues table carry the symbols
        // of the registers and upvalues they were read from.
        if (P.tableResult && !P.noTsym && P.funcSlot < L->stacksize && ttistable(L->stack + P.funcSlot))
        {
            LuaTable* t = hvalue(L->stack + P.funcSlot);
            for (std::size_t i = 0; i < P.tableSyms.size(); ++i)
            {
                const SymId sym = P.tableSyms[i].second;
                if (!sym)
                    continue;
                TValue key;
                setnvalue(&key, static_cast<double>(i + 1));
                heapTableWrite(t, &key, sym, luaH_get(t, &key));
                const std::string& name = P.tableSyms[i].first;
                if (!name.empty())
                {
                    TValue nameKey;
                    setsvalue(L, &nameKey, luaS_newlstr(L, name.data(), name.size()));
                    heapTableWrite(t, &nameKey, sym, luaH_get(t, &nameKey));
                }
            }
        }
        // table.sort has returned: each slot it sorted takes its value from
        // where that value was.
        if (!P.sortReads.empty())
            finishSort(L, ts, P);
    }
    for (const WriteRec& w : P.writes)
    {
        setSlot(ts, L, w.slot, w.sym, w.part);
        // A T-sym write is its own history.
        if (w.sym)
            writeHist(ts, L, w.slot, w.sym, w.part, activation, P.serial);
        // A read's value is what landed in the register: a raw lookup at
        // decode time cannot see through __index (a sandboxed environment
        // keeps every global behind one).
        if (w.sym && nodes[w.sym].live && !nodes[w.sym].concrete && w.slot < L->stacksize
            && (nodes[w.sym].kind == Kind::VRead || nodes[w.sym].kind == Kind::Load))
            nodes[w.sym].value = renderValue(L->stack + w.slot);
    }
    for (const WriteRec& w : P.histWrites)
        writeHist(ts, L, w.slot, w.sym, w.part, activation, P.serial);
    // A callback probe's thread wrote a register of the thread that
    // registered it: that register's state moves on, in its own activation.
    const auto foreign = [&](lua_State* owner, const WriteRec& w, bool tsym) {
        const auto found = threads.find(owner);
        if (found == threads.end() || w.slot < 0 || w.slot >= owner->stacksize)
            return;
        ThreadState& ots = found->second;
        ensureStack(ots, owner);
        const std::uint64_t frame = ots.stack[w.slot].frame;
        if (tsym)
            setSlot(ots, owner, w.slot, w.sym, w.part);
        if (!tsym || w.sym)
            writeHist(ots, owner, w.slot, w.sym, w.part, frame, P.serial);
    };
    for (const auto& [owner, w] : P.foreignWrites)
        foreign(owner, w, true);
    for (const auto& [owner, w] : P.foreignHistWrites)
        foreign(owner, w, false);
    if (P.mmDest >= 0 && !P.noTsym && fresh(depth + 1) && !ts.ret.syms.empty() && ts.ret.syms[0])
    {
        const std::ptrdiff_t slot = P.mmDest;
        if (slot >= 0 && slot < static_cast<std::ptrdiff_t>(ts.stack.size()) && !ts.stack[slot].sym)
            setSlot(ts, L, slot, ts.ret.syms[0]);
    }
    // A Lua metamethod's return is the value: its history replaces the
    // operation's (the same write, so the same index).
    if (P.mmDest >= 0 && fresh(depth + 1) && !ts.ret.hists.empty() && ts.ret.hists[0].first)
        writeHist(ts, L, P.mmDest, ts.ret.hists[0].first, ts.ret.hists[0].second, activation, P.serial);
    if (P.freshTable >= 0 && P.freshTable < L->stacksize && ttistable(L->stack + P.freshTable))
    {
        // a new table at a reused address starts a history of its own
        const void* created = hvalue(L->stack + P.freshTable);
        if (spec.active && spec.objectJournaled.insert(created).second)
        {
            const auto old = objects.find(created);
            spec.objectJournal.emplace_back(created, old == objects.end() ? std::nullopt : std::optional<ObjectInfo>(old->second));
        }
        objects.erase(created);
    }
    if (P.freshTable >= 0 && P.freshTable < L->stacksize && freshTable && ttistable(L->stack + P.freshTable))
    {
        computeVpc(L, ts);
        TValue* slot = luaH_set(L, freshTable, L->stack + P.freshTable);
        setnvalue(slot, ts.cur.hasVpc ? ts.cur.vpc : -1);
        luaC_barriert(L, freshTable, L->stack + P.freshTable);
    }
    if (P.rangeDest >= 0 && fresh(depth + 1))
        for (int i = 0; i < P.rangeCount; ++i)
        {
            setSlot(ts, L, P.rangeDest + i, i < static_cast<int>(ts.ret.syms.size()) ? ts.ret.syms[i] : 0);
            if (i < static_cast<int>(ts.ret.hists.size()) && ts.ret.hists[i].first)
                writeHist(ts, L, P.rangeDest + i, ts.ret.hists[i].first, ts.ret.hists[i].second, activation, P.serial);
        }
    if (P.closure && P.closureSlot >= 0 && P.closureSlot < L->stacksize)
    {
        const TValue* made = L->stack + P.closureSlot;
        if (ttisfunction(made) && !clvalue(made)->isC)
        {
            Closure* ncl = clvalue(made);
            for (const auto& [index, sym] : P.captures)
                if (index < ncl->nupvalues && !ttisupval(&ncl->l.uprefs[index]))
                {
                    HeapKey key;
                    key.obj = &ncl->l.uprefs[index];
                    key.tag = 11;
                    heapSet(key, sym, &ncl->l.uprefs[index], nullptr);
                }
            // A value captured by value keeps the history of its register.
            for (const auto& [index, hist, part] : P.captureHists)
                if (index < ncl->nupvalues && !ttisupval(&ncl->l.uprefs[index]))
                    closedWith(&ncl->l.uprefs[index], hist, part, &ncl->l.uprefs[index]);
        }
    }
    if (P.jcc)
    {
        const int taken = pcNow == P.target ? 1 : pcNow == P.fallthrough ? 0 : -1;
        const std::size_t at = output.find(P.jccSeq);
        int jccPc = -1;
        if (at != EntryLog::npos)
            output.edit(at, [&](Entry& entry) {
                entry.taken = taken;
                jccPc = entry.pc;
            });
        if (P.jccNode && nodes[P.jccNode].live)
        {
            nodes[P.jccNode].taken = taken;
            jccPc = nodes[P.jccNode].pc;
        }
        // The jump's own level enters the scope it chose.
        JccContext& scope = ts.frames[depth].scope;
        scope.jcc = P.jccSeq;
        scope.branch = static_cast<std::uint8_t>(taken == 1 ? 1 : taken == 0 ? 2 : 0);
        scope.first = 0;
        scope.pc = jccPc;
        scope.target = pcNow;
        scope.depth = depth;
        scope.frame = ts.frames[depth].serial;
    }
    // instance tracing: what the call made, or what it or the store changed
    if (P.inst.active && !spec.active)
        instanceAfter(L, ts, P);
    P.valid = false;
}

void Engine::profileTable(ThreadState& ts, const TValue* table, const TValue* key, bool write, int holderReg, int keyReg)
{
    if (!profiling || spec.active || !ttistable(table))
        return;
    const void* t = table->value.gc;
    TableProfile& prof = tableProfiles[t];
    if (prof.id == 0)
    {
        prof.id = ++nextProfileId;
        if (profileObjects && lastL)
        {
            TValue* slot = luaH_setnum(lastL, profileObjects, prof.id);
            setobj(lastL, slot, table);
            luaC_barriert(lastL, profileObjects, table);
        }
    }
    (write ? prof.writes : prof.reads)++;
    if (key)
    {
        if (ttisnumber(key))
        {
            ++prof.numKeys;
            const double n = nvalue(key);
            if (!prof.haveRange)
            {
                prof.minKey = prof.maxKey = n;
                prof.haveRange = true;
            }
            prof.minKey = std::min(prof.minKey, n);
            prof.maxKey = std::max(prof.maxKey, n);
        }
        else if (ttisstring(key))
        {
            ++prof.strKeys;
        }
        else
        {
            ++prof.otherKeys;
        }
    }
    if (ts.cur.proto)
    {
        if (holderReg >= 0)
            ++prof.holders[{ts.cur.proto, holderReg}];
        if (keyReg >= 0)
            ++prof.keyRegs[{ts.cur.proto, keyReg}];
        ++protoProfiles[ts.cur.proto].tableOps;
        // A table the frame reaches through an upvalue shows up only as a
        // temporary register; name the upvalue it came from instead.
        if (Closure* cl = ts.cur.closure)
            for (int i = 0; i < cl->nupvalues; ++i)
            {
                const TValue* v = upvalueValue(cl, i);
                if (ttistable(v) && v->value.gc == table->value.gc)
                {
                    ++prof.upvalues[{ts.cur.proto, i + 1}];
                    break;
                }
            }
    }
}

void Engine::handleLoad(lua_State* L, ThreadState& ts, Pending& P, int dest, int tableReg, const TValue* key, int keyReg)
{
    const TValue* t = L->base + tableReg;
    profileTable(ts, t, key, false, tableReg, keyReg);
    if (spec.active && ttisuserdata(t) && !opt.userdataReads)
        throw SpecAbort{"userdata"};

    // The VM's code (a `code` descriptor): what was stored there is a patch,
    // and the value read is a constant of the program, not a symbol.
    if (isCode(L, ts, t))
    {
        writeReg(L, ts, P, dest, 0);
        ts.cur.event = 0;
        return;
    }

    std::vector<Operand> ops;
    Operand tableOp = regOperand(L, ts, tableReg);
    Operand keyOp = keyReg >= 0 ? regOperand(L, ts, keyReg) : valueOperand(key);

    const int gid = key ? globalVreg(L, ts, t, key) : -1;
    const int cid = gid >= 0 ? -1 : slotContainer(L, ts, t, key);
    SymId result = 0;
    if (gid >= 0)
    {
        std::vector<Operand> none;
        result = makeVRead(L, ts, gid, nullptr, lookupGlobal(L, hvalue(t), key), std::move(none));
    }
    else if (cid >= 0)
    {
        // The key register is an input of the read: a T-sym key, or the
        // history of a concrete one (the VM's operand decoding).
        std::vector<Operand> keyOnly;
        if (keyOp.sym || keyOp.hist)
            keyOnly.push_back(keyOp);
        const TValue* current = ttistable(t) && key ? luaH_get(hvalue(t), key) : nullptr;
        result = makeVRead(L, ts, cid, key, current, std::move(keyOnly));
    }
    else if (key && slotVreg(t, key) >= 0)
    {
        const int vid = slotVreg(t, key);
        std::vector<Operand> none;
        result = makeVRead(L, ts, vid, nullptr, luaH_get(hvalue(t), key), std::move(none));
    }
    else
    {
        const SymId stored = ttistable(t) && key ? heapTableRead(hvalue(t), key) : 0;
        const std::uint16_t storedPart = stored ? lastPart : 0;
        if (tableOp.sym || keyOp.sym || stored)
        {
            ops.push_back(tableOp);
            ops.push_back(keyOp);
            if (stored)
            {
                Operand s;
                s.sym = stored;
                s.part = storedPart;
                ops.push_back(s);
            }
            // and the write the slot's value came from, T-sym or not: a table
            // that came out of a vreg is storage, and what was stored in it is
            // reached through the slot's history
            if (ttistable(t) && key)
            {
                Operand slot = slotOperand(t, key, luaH_get(hvalue(t), key));
                if (slot.hist && slot.hist != stored)
                    ops.push_back(std::move(slot));
            }
            result = newNode(L, ts, Kind::Load, std::move(ops));
            if (stored && !tableOp.sym && !keyOp.sym)
                nodes[result].flags |= kMoved;
            if (ttistable(t) && key)
                nodes[result].value = renderValue(luaH_get(hvalue(t), key));
        }
        // A Lua __index metamethod's return becomes the destination value.
        P.mmDest = ts.cur.baseOff + dest;
        if (!ttistable(t) || hvalue(t)->metatable)
        {
            P.mmArgs = {tableOp.sym, keyOp.sym};
            P.mmHists = {{tableOp.hist, tableOp.histPart}, {keyOp.hist, keyOp.histPart}};
        }
    }
    writeReg(L, ts, P, dest, result);
    ts.cur.event = result;
}

void Engine::handleStore(lua_State* L, ThreadState& ts, Pending& P, int srcReg, int tableReg, const TValue* key, int keyReg)
{
    const TValue* t = L->base + tableReg;
    const TValue* v = L->base + srcReg;
    profileTable(ts, t, key, true, tableReg, keyReg);
    if (spec.active)
    {
        if (ttistable(t))
            snapshotStoreTarget(L, hvalue(t), key);
        else if (ttisuserdata(t) || ttisvector(t) || ttisbuffer(t) || ttisstring(t))
            throw SpecAbort{"userdata-store"}; // a C __newindex could reach anything
        // nil, numbers, booleans, functions: the VM raises, ending the path
    }

    // A patch to the VM's code (a `code` descriptor): reads of it are
    // constants, so the value's symbol is not kept in the slot.
    if (isCode(L, ts, t))
        return;

    Operand valueOp = regOperand(L, ts, srcReg);
    Operand keyOp = keyReg >= 0 ? regOperand(L, ts, keyReg) : valueOperand(key);
    Operand tableOp = regOperand(L, ts, tableReg);
    // A Lua __newindex (a VM's upvalue proxy, say) gets these as parameters.
    if (!ttistable(t) || hvalue(t)->metatable)
    {
        P.mmArgs = {tableOp.sym, keyOp.sym, valueOp.sym};
        P.mmHists = {{tableOp.hist, tableOp.histPart}, {keyOp.hist, keyOp.histPart}, {valueOp.hist, valueOp.histPart}};
    }

    if (const int gid = key ? globalVreg(L, ts, t, key) : -1; gid >= 0)
    {
        std::vector<Operand> ops{valueOp};
        ts.cur.event = makeVWrite(L, ts, gid, nullptr, v, std::move(ops));
        return;
    }
    const int cid = slotContainer(L, ts, t, key);
    if (cid >= 0)
    {
        std::vector<Operand> ops;
        ops.push_back(keyOp);
        ops.push_back(valueOp);
        ts.cur.event = makeVWrite(L, ts, cid, key, v, std::move(ops));
        return;
    }
    if (key && slotVreg(t, key) >= 0)
    {
        std::vector<Operand> ops;
        ops.push_back(valueOp);
        ts.cur.event = makeVWrite(L, ts, slotVreg(t, key), nullptr, v, std::move(ops));
        return;
    }
    if (!ttistable(t))
    {
        // Not storage: a userdata (or a value with a type metatable) hands the
        // store to its __newindex. A C one is a native call, so the call rule
        // decides: an event when a register is T-sym. A Lua one is traced like
        // any Lua call; a table one stores into that table.
        const TValue* handler = luaT_gettmbyobj(L, t, TM_NEWINDEX);
        if ((tableOp.sym || valueOp.sym || keyOp.sym) && ttisfunction(handler) && clvalue(handler)->isC)
        {
            std::vector<Operand> ops{tableOp, keyOp, valueOp};
            const SymId id = newNode(L, ts, Kind::Store, std::move(ops));
            nodes[id].flags |= kHostStore;
            nodes[id].value = renderValue(v);
            concretize(id);
            ts.cur.event = id;
        }
        else if (tracingInstances() && !spec.active)
        {
            // a property of an instance: an event by what it does to the
            // instance (instanceAfter)
            instanceStore(L, ts, P, t, key, v, tableOp, keyOp, valueOp);
        }
        return;
    }
    // *** A STORE INTO A TABLE IS AN EVENT ONLY WHEN THE TABLE IS DECLARED. ***
    // (Above: a vcontext container, a vregs slot, a declared global.) Any
    // other table -- a scratch table, or one the virtual program made and
    // holds in a vreg -- is storage: the value's T-sym moves into the slot,
    // and the slot's history records the write.
    SymId shadow = 0;
    std::uint16_t shadowPart = 0;
    if (valueOp.sym || keyOp.sym)
    {
        if (opt.moves || keyOp.sym)
        {
            const bool moved = !tableOp.sym && !keyOp.sym;
            std::vector<Operand> ops{tableOp, keyOp, valueOp};
            shadow = newNode(L, ts, Kind::Store, std::move(ops));
            nodes[shadow].value = renderValue(v);
            // the value stored as it is (what `moves` off would hold): its
            // T-symbol's limits, not a transfer
            if (moved)
                nodes[shadow].flags |= kMoved;
        }
        else
        {
            shadow = valueOp.sym;
            shadowPart = valueOp.part;
        }
        ts.cur.event = shadow;
    }
    if (key)
        heapTableWrite(hvalue(t), key, shadow, v, shadowPart);
}

// ================================================================ instance tracing
//
// *** AN OPERATION ON AN INSTANCE IS AN EVENT BY WHAT IT DOES TO THE
// DATAMODEL. *** (owner, 2026-10-16) Instance identity and parentage are the
// last concrete information the engine did not symbolize. On an instance in
// `game` (InstState::Game), an operation that changes it -- a property store,
// a method that changes it or something in it, a registration that hands it a
// function -- or one that fires, waits or sends (isEffectMember) is a
// C-symbolic event, T-symbols or not; a query (FindFirstChild, Raycast) is
// not. Instance.new (or a method that makes an instance) is C-symbolic when
// what it makes is in `game`, and SC-symbolic otherwise: the instance is then
// watched (Monitored), and every change to it is SC-symbolic too, until it
// reaches `game` (reachedGame) or a C-symbolic walk depends on what they did
// (scMeet). An effect on an instance out of `game` is nothing: it changes no
// instance state.

// What a call does to an instance: P.inst, and whether the functions it hands
// over are probed now (0), not at all (1) or once the instance is C-symbolic
// (2).
int Engine::instanceCall(Pending& P, const Closure* callee, bool namecall, const TValue* methodKey,
    const std::vector<const TValue*>& argValues)
{
    const bool creation = callee && callee->isC && gOracle->instanceNew && callee->c.f == gOracle->instanceNew;
    bool signal = false;
    std::string signalName;
    const std::shared_ptr<void> receiver =
        creation || argValues.empty() ? std::shared_ptr<void>() : instanceIn(argValues[0], &signal, &signalName);
    if (!creation && !receiver)
        return 0;
    bool functions = false;
    for (std::size_t i = 1; i < argValues.size(); ++i)
        if (ttisfunction(argValues[i]) && !clvalue(argValues[i])->isC && clvalue(argValues[i])->l.p->memcat != kDebuggerMemoryCategory)
            functions = true;
    const InstState state = receiver ? peekState(receiver) : InstState::None;
    // *** A FUNCTION HANDED TO AN INSTANCE IS SIMULATED ONLY WHERE ITS
    // REGISTRATION IS C-SYMBOLIC. *** In `game`, or made by a C-symbolic event:
    // the registration is in the output, so its function is generated for it
    // now. Made by the program out of `game`: when the instance becomes
    // C-symbolic. Anything else: never.
    int gate = 0;
    if (functions)
        gate = state == InstState::Game || state == InstState::Converted ? 0 : state == InstState::Monitored ? 2 : 1;
    if (spec.active)
        return gate == 2 ? 1 : gate;
    InstanceOp& op = P.inst;
    op = InstanceOp{};
    op.active = true;
    op.what = 1;
    op.creation = creation;
    op.receiver = receiver;
    op.signal = signal;
    op.signalName = std::move(signalName);
    op.before = state;
    if (namecall && methodKey && ttisstring(methodKey))
        op.member = getstr(tsvalue(methodKey));
    else if (callee && callee->isC && callee->c.debugname)
        op.member = callee->c.debugname;
    op.registration = receiver && functions;
    op.effect = receiver && !functions && isEffectMember(op.member);
    op.idMark = gOracle->nextId();
    op.logMark = gModelLogBase + gModelLog.size();
    return gate;
}

// *** A REDIRECT HOOK OF AN EXPORTED FUNCTION IS C-SYMBOLIC. *** (owner,
// 2026-10-16) hookfunction(print, function() ... end) returns nothing a vwrite
// could hold, so its effect would never reach the output: hookfunction (and
// replaceclosure) of a C function the environment exports -- print, warn,
// table.sort, anything not the guest's own (a newcclosure wraps a guest
// function: that one is the guest's) -- and hookmetamethod of such a
// metamethod are C-symbolic events, and the hook is probed by every level's
// symbolic.callbacks, so every redirect is in plain sight.
bool Engine::hookCall(lua_State* L, Pending& P, const Closure* callee, const std::vector<const TValue*>& argValues)
{
    (void)L;
    if (!callee || !callee->isC || hookFunctions.empty())
        return false;
    const auto found = hookFunctions.find(callee->c.f);
    if (found == hookFunctions.end())
        return false;
    const TValue* target = nullptr;
    const TValue* hook = nullptr;
    TValue metamethod{};
    if (found->second == 1 && argValues.size() >= 2)
    {
        target = argValues[0];
        hook = argValues[1];
    }
    else if (found->second == 2 && argValues.size() >= 3 && ttisstring(argValues[1]))
    {
        LuaTable* mt = ttistable(argValues[0]) ? hvalue(argValues[0])->metatable
                       : ttisuserdata(argValues[0]) ? uvalue(argValues[0])->metatable
                                                     : L->global->mt[ttype(argValues[0])];
        if (mt)
        {
            metamethod = *luaH_getstr(mt, tsvalue(argValues[1]));
            target = &metamethod;
        }
        hook = argValues[2];
    }
    const bool exported = target && ttisfunction(target) && clvalue(target)->isC
        && !executorIsForwardedClosure(reinterpret_cast<const void*>(clvalue(target)->c.f));
    if (!exported || !hook || !ttisfunction(hook) || clvalue(hook)->isC)
        return false;
    InstanceOp& op = P.inst;
    op = InstanceOp{};
    op.active = true;
    op.what = 3;
    op.registration = true;
    op.member = callee->c.debugname ? callee->c.debugname : (found->second == 1 ? "hookfunction" : "hookmetamethod");
    return true;
}

// A store into an Instance: decided once it has run (instanceAfter), with a
// node of its own, `obj.Member = value`.
void Engine::instanceStore(lua_State* L, ThreadState& ts, Pending& P, const TValue* t, const TValue* key, const TValue* v,
    const Operand& tableOp, const Operand& keyOp, const Operand& valueOp)
{
    bool signal = false;
    const std::shared_ptr<void> inst = instanceIn(t, &signal);
    if (!inst || signal)
        return;
    InstanceOp& op = P.inst;
    op = InstanceOp{};
    op.active = true;
    op.what = 2;
    op.receiver = inst;
    op.before = peekState(inst);
    if (key && ttisstring(key))
        op.member = getstr(tsvalue(key));
    op.idMark = gOracle->nextId();
    op.logMark = gModelLogBase + gModelLog.size();
    std::vector<Operand> ops{tableOp, keyOp, valueOp};
    op.node = newNode(L, ts, Kind::Store, std::move(ops));
    nodes[op.node].flags |= kHostStore;
    nodes[op.node].value = renderValue(v);
}

// The probes made for this call take its event's node.
bool Engine::attachProbes(ThreadState& ts, InstanceOp& op, SymId node)
{
    bool attached = false;
    if (op.probeFrom == static_cast<std::size_t>(-1))
        return false;
    for (std::size_t i = op.probeFrom; i < ts.cur.callbackProbes.size(); ++i)
    {
        CallbackProbe& probe = ts.cur.callbackProbes[i];
        if (probe.callNode)
            continue;
        probe.callNode = node;
        ref(node);
        attached = true;
    }
    return attached;
}

// The functions handed to a Monitored instance, kept for when it is
// C-symbolic (releaseCallbacks).
void Engine::deferCallbacks(lua_State* L, InstanceOp& op, std::uint64_t id, SymId node, std::uint32_t sc)
{
    if (op.deferred.empty())
        return;
    TracedInstance& t = traced[id];
    // the registration's walk (recorded when it was made), kept for each
    std::shared_ptr<Capture> walk;
    if (node && nodes[node].live)
        if (const auto found = eventWalks.find(nodes[node].seq); found != eventWalks.end())
        {
            walk = std::make_shared<Capture>(std::move(found->second));
            eventWalks.erase(found);
        }
    DebuggerAllocationScope scope(L);
    for (const auto& [argument, function] : op.deferred)
    {
        DeferredCallback d;
        lua_checkstack(L, 1);
        luaA_pushvalue(L, &function);
        d.functionRef = debuggerRef(L, -1);
        lua_pop(L, 1);
        d.argument = argument;
        d.node = node;
        ref(node);
        d.sc = sc;
        d.member = op.signal ? op.signalName : op.member;
        d.signal = op.signal;
        d.walk = walk;
        d.thread = L;
        t.callbacks.push_back(std::move(d));
    }
    op.deferred.clear();
}

// Before it runs: a registration's event (its probes need its node now), an
// effect's (a wait may not return for a long time), a hook's.
void Engine::instanceBefore(lua_State* L, ThreadState& ts, Pending& P)
{
    InstanceOp& op = P.inst;
    if (!op.active || op.decided || !P.valid || op.what == 2)
        return;
    if (op.what == 3)
    {
        op.decided = true;
        if (P.callSeq)
            return; // a T-sym event already
        if (const SymId node = eventCallNode(L, ts, P, op.member))
        {
            const bool probes = attachProbes(ts, op, node);
            emitInstanceEvent(node, false, 0, probes && callbacksCallbackRef != LUA_NOREF);
        }
        return;
    }
    if (!gOracle || (!op.registration && !op.effect))
        return;
    const std::shared_ptr<void> inst = op.receiver.lock();
    if (!inst)
        return;
    const InstState state = stateOf(inst);
    const std::uint64_t id = gOracle->idOf(inst.get());
    op.decided = true;
    if (P.callSeq)
    {
        // a T-sym event already, C-symbolic: a function handed to a Monitored
        // instance still waits for it
        if (op.registration && state == InstState::Monitored)
            deferCallbacks(L, op, id, P.callNode, 0);
        return;
    }
    if (op.registration)
    {
        if (state == InstState::Game || state == InstState::Converted)
        {
            if (const SymId node = eventCallNode(L, ts, P, op.member))
            {
                const bool probes = attachProbes(ts, op, node);
                emitInstanceEvent(node, false, 0, probes && callbacksCallbackRef != LUA_NOREF);
            }
        }
        else if (state == InstState::Monitored)
        {
            if (const SymId node = eventCallNode(L, ts, P, op.member))
            {
                const std::uint32_t sc = emitInstanceEvent(node, true, id, callbacksCallbackRef != LUA_NOREF);
                traced[id].events.push_back(sc);
                deferCallbacks(L, op, id, node, sc);
            }
        }
        return;
    }
    if (state == InstState::Game)
        if (const SymId node = eventCallNode(L, ts, P, op.member))
            emitInstanceEvent(node, false, 0, false);
}

// Once it has run: what a call made, and what a call or a store changed.
void Engine::instanceAfter(lua_State* L, ThreadState& ts, Pending& P)
{
    InstanceOp& op = P.inst;
    if (!op.active || op.what == 3 || !gOracle)
        return;
    if (op.what == 1 && P.funcSlot >= 0 && P.funcSlot < L->stacksize)
    {
        bool signal = false;
        const std::shared_ptr<void> made = instanceIn(L->stack + P.funcSlot, &signal);
        if (made && !signal && gOracle->idOf(made.get()) >= op.idMark)
        {
            const std::uint64_t id = gOracle->idOf(made.get());
            const bool inGame = gOracle->underGame(made.get());
            if (P.callSeq || op.decided)
            {
                // made by a C-symbolic event: watched for `game`, and from a
                // C-symbolic event already
                if (!inGame)
                {
                    TracedInstance& t = traced[id];
                    t.instance = made;
                    t.createdConcrete = true;
                }
                return;
            }
            const SymId node = eventCallNode(L, ts, P, op.member.empty() ? std::string("new") : op.member);
            if (!node)
                return;
            if (inGame)
            {
                emitInstanceEvent(node, false, 0, false);
                return;
            }
            const std::uint32_t sc = emitInstanceEvent(node, true, id, false);
            TracedInstance& t = traced[id];
            t.instance = made;
            t.creation = sc;
            t.events.push_back(sc);
            return;
        }
    }
    if (op.decided || op.creation || (op.what == 1 && P.callSeq))
        return;
    const std::shared_ptr<void> inst = op.receiver.lock();
    if (!inst)
        return;
    // a store changes the instance; a call when the DataModel changed under
    // the instance while it ran
    if (op.what == 1 && !changedWithin(inst.get(), op.logMark))
        return;
    const InstState now = stateOf(inst);
    const std::uint64_t id = gOracle->idOf(inst.get());
    if (op.before == InstState::Game || now == InstState::Game)
    {
        if (now != InstState::Game)
        {
            // it left `game`: what it does from now on is still C-symbolic
            TracedInstance& t = traced[id];
            t.instance = inst;
            t.gameKnown = true;
        }
        const SymId node = op.what == 1 ? eventCallNode(L, ts, P, op.member) : op.node;
        if (node && nodes[node].live && !nodes[node].concrete)
            emitInstanceEvent(node, false, 0, false);
        return;
    }
    if (now == InstState::Monitored || now == InstState::Converted)
    {
        const SymId node = op.what == 1 ? eventCallNode(L, ts, P, op.member) : op.node;
        if (node && nodes[node].live && !nodes[node].concrete)
            traced[id].events.push_back(emitInstanceEvent(node, true, id, false));
    }
}

// Once per step: after the commit, the watched instances when a parent
// changed; after the instruction is decoded, what became due.
void Engine::instanceStep(lua_State* L, ThreadState& ts, bool afterProcess)
{
    (void)ts;
    if (!afterProcess)
    {
        if (gAncestryNotes != ancestrySeen)
        {
            ancestrySeen = gAncestryNotes;
            if (!traced.empty())
                scanTraced(L);
        }
        return;
    }
    if (!pendingRelease.empty())
    {
        std::vector<std::uint64_t> due = std::move(pendingRelease);
        pendingRelease.clear();
        for (const std::uint64_t id : due)
            if (const auto it = traced.find(id); it != traced.end() && !it->second.callbacks.empty())
                releaseCallbacks(L, it->second);
    }
    // the deferred callbacks are probed at the next after() that runs, on
    // whichever thread: a step whose handlers are skipped (a thread's first,
    // which makes its debugger session) would lose them
}

void Engine::speculativeCallPolicy(lua_State* L, ThreadState& ts, Closure* callee, const TValue* calleeValue,
    int funcReg, int objectReg, int nargs, bool namecall)
{
    (void)ts;
    if (!spec.active)
        return;
    if (callee && !callee->isC)
    {
        if (callee->l.p->memcat == kDebuggerMemoryCategory)
            throw SpecAbort{"debugger-code"};
        return;
    }
    const Builtin kind = builtinOf(callee);
    const auto argAt = [&](int i) -> const TValue* {
        // i is 0-based among the arguments; a namecall's first is the receiver.
        if (namecall && i == 0)
            return L->base + objectReg;
        const int reg = funcReg + 1 + i;
        return reg < funcReg + 1 + nargs ? L->base + reg : nullptr;
    };
    if (specMayRun(L, kind, argAt, nargs + (namecall ? 1 : 0), 0))
        return;
    // Anything else could reach outside the state the path can restore:
    // the scheduler, the DataModel, the filesystem, the RNG. Do not run it.
    if (!opt.skipImpure)
        throw SpecAbort{"impure-call"};
    if (namecall)
    {
        // The method is resolved by NAMECALL itself; swap the receiver for a
        // sink whose every member is the stub, so the call resolves to it.
        if (sink)
            sethvalue(L, L->base + objectReg, sink);
    }
    else if (stub)
    {
        setclvalue(L, L->base + funcReg, stub);
    }
    (void)calleeValue;
}

// Whether a C function may run on a path, called as `kind` with these
// arguments (argAt(i), 0-based); what it would write is saved first. False:
// it could reach outside what the path can put back.
bool Engine::specMayRun(lua_State* L, Builtin kind, const std::function<const TValue*(int)>& argAt, int argCount, int nest)
{
    switch (kind)
    {
    case Builtin::Pcall:
    case Builtin::Xpcall:
    {
        // *** A PROTECTED CALL RUNS ON A PATH. *** (owner, 2026-10-12) pcall
        // and xpcall call their function now, whatever follows, so on a path
        // they are a call like a direct one -- not a callback to explore: a
        // Lua function is traced as the path's own code, its calls under this
        // same policy; a C function is decided here as if the path called it
        // itself, and is replaced by the stub when it may not run (the
        // protected call then returns true and nothing). xpcall's handler is
        // decided the same way, for an error the function may raise.
        const int shift = kind == Builtin::Pcall ? 1 : 2;
        for (int i = 0; i < shift; ++i)
        {
            const TValue* f = argAt(i);
            if (!f || !ttisfunction(f))
                continue;
            Closure* target = clvalue(f);
            if (!target->isC)
            {
                if (target->l.p->memcat == kDebuggerMemoryCategory)
                    throw SpecAbort{"debugger-code"};
                continue;
            }
            if (target == stub)
                continue;
            const auto inner = [&](int j) -> const TValue* { return i == 0 ? argAt(j + shift) : nullptr; };
            if (nest < 8 && specMayRun(L, builtinOf(target), inner, i == 0 ? std::max(0, argCount - shift) : 0, nest + 1))
                continue;
            if (!opt.skipImpure)
                throw SpecAbort{"impure-call"};
            if (stub)
                setclvalue(L, const_cast<TValue*>(f), stub); // f is the argument's register
        }
        return true;
    }
    case Builtin::Pure:
    case Builtin::Unpack:
    case Builtin::Select:
    case Builtin::Rawget:
    case Builtin::Assert:
    case Builtin::DebugGetLocal:
    case Builtin::DebugGetLocals:
    case Builtin::DebugGetStack:
    case Builtin::DebugGetUpvalue:
    case Builtin::DebugGetUpvalues:
        return true;
    case Builtin::DebugSetLocal:
    case Builtin::DebugSetStack:
        // a register of this thread's stack: the snapshot covers it
        return true;
    case Builtin::DebugSetUpvalue:
    {
        const TValue* f = argAt(0);
        const TValue* i = argAt(1);
        if (!f || !i || !ttisfunction(f) || clvalue(f)->isC || !(ttisnumber(i) || ttisinteger(i)))
            return true;
        Closure* cl = clvalue(f);
        const int index = (ttisnumber(i) ? static_cast<int>(nvalue(i)) : static_cast<int>(i->value.l)) - 1;
        if (index < 0 || index >= cl->nupvalues)
            return true;
        TValue* ur = &cl->l.uprefs[index];
        if (ttisupval(ur))
        {
            UpVal* uv = upvalue(ur);
            if (uv->v == &uv->u.value || uv->v < L->stack || uv->v >= L->stack + L->stacksize)
                snapshotUpvalue(uv);
        }
        else if (!spec.uprefs.count(ur))
        {
            spec.uprefs[ur] = {cl, *ur};
        }
        return true;
    }
    case Builtin::Rawset:
    case Builtin::Insert:
    case Builtin::Remove:
    case Builtin::Setmetatable:
    case Builtin::MutateFirst:
    case Builtin::Sort:
    case Builtin::Clear:
    case Builtin::Move:
    case Builtin::BufferWrite:
    case Builtin::BufferCopy:
        // Every table and buffer argument, not just the one the call is
        // documented to write: table.move writes argument 5 only when it is
        // non-nil and argument 1 otherwise, and an explicit nil fifth argument
        // (which a Luraph VM passes) made a narrower rule save the wrong one.
        for (int i = 0; i < argCount; ++i)
            if (const TValue* a = argAt(i))
            {
                if (ttistable(a))
                    snapshotTable(hvalue(a));
                else if (ttisbuffer(a))
                    snapshotBuffer(bufvalue(a));
            }
        return true;
    default:
        return false;
    }
}

void Engine::handleCall(lua_State* L, ThreadState& ts, Pending& P, Closure* cl, Proto* p, int funcReg, int nargsField,
    int nresultsField, bool namecall, int objectReg, const TValue* methodKey)
{
    (void)cl;
    (void)p;
    const std::ptrdiff_t baseOff = ts.cur.baseOff;
    // Arguments beyond the receiver live at funcReg+2 for a namecall (NAMECALL
    // has not copied the receiver yet), funcReg+1 otherwise.
    int nargs = 0;
    if (nargsField > 0)
        nargs = nargsField - 1;
    else
        nargs = static_cast<int>(L->top - (L->base + funcReg + 1));
    nargs = std::max(0, std::min(nargs, 250));

    Operand calleeOp;
    Operand objectOperand;
    const TValue* calleeValue = nullptr;
    TValue resolved;
    setnilvalue(&resolved);
    if (namecall)
    {
        // Resolve the method the way the call site will, but rawly.
        const TValue* object = L->base + objectReg;
        if (ttistable(object) && methodKey)
        {
            LuaTable* h = hvalue(object);
            const TValue* found = luaH_get(h, methodKey);
            for (int guard = 0; ttisnil(found) && h->metatable && guard < 8; ++guard)
            {
                TValue indexKey;
                TString* name = luaS_newliteral(L, "__index");
                setsvalue(L, &indexKey, name);
                const TValue* idx = luaH_get(h->metatable, &indexKey);
                if (!ttistable(idx))
                    break;
                h = hvalue(idx);
                found = luaH_get(h, methodKey);
            }
            resolved = *found;
        }
        else if (ttisstring(object) && methodKey)
        {
            // string methods resolve through the string library
            LuaTable* mt = L->global->mt[LUA_TSTRING];
            if (mt)
            {
                TValue indexKey;
                setsvalue(L, &indexKey, luaS_newliteral(L, "__index"));
                const TValue* idx = luaH_get(mt, &indexKey);
                if (ttistable(idx))
                    resolved = *luaH_get(hvalue(idx), methodKey);
            }
        }
        calleeValue = &resolved;
        objectOperand = regOperand(L, ts, objectReg);
        const Operand& objectOp = objectOperand;
        const SymId stored = ttistable(L->base + objectReg) && methodKey ? heapTableRead(hvalue(L->base + objectReg), methodKey) : 0;
        if (objectOp.sym || stored)
        {
            std::vector<Operand> ops{objectOp, valueOperand(methodKey)};
            if (stored)
            {
                Operand s;
                s.sym = stored;
                ops.push_back(s);
            }
            calleeOp.sym = newNode(L, ts, Kind::Load, std::move(ops));
            if (stored && !objectOp.sym)
                nodes[calleeOp.sym].flags |= kMoved;
            nodes[calleeOp.sym].label = methodKey && ttisstring(methodKey) ? std::string(":") + getstr(tsvalue(methodKey)) : "";
        }
        else if (ttisnil(&resolved) && methodKey && ttisstring(methodKey))
        {
            // a userdata's method, which its __namecall (or __index) finds:
            // the method by name -- it rendered as `nil`
            calleeOp.text = std::string(":") + getstr(tsvalue(methodKey));
        }
        else
        {
            calleeOp.text = renderValue(&resolved);
        }
    }
    else
    {
        calleeValue = L->base + funcReg;
        calleeOp = regOperand(L, ts, funcReg);
    }
    // how a call node names its callee: a userdata's method by name
    const std::string calleeLabel = namecall && !calleeOp.sym && !calleeOp.text.empty() && calleeOp.text[0] == ':'
        ? calleeOp.text : (calleeValue ? renderValue(calleeValue) : std::string("?"));

    Closure* callee = calleeValue && ttisfunction(calleeValue) ? clvalue(calleeValue) : nullptr;

    // Arguments as the callee receives them.
    std::vector<Operand> args;
    std::vector<const TValue*> argValues;
    if (namecall)
    {
        args.push_back(objectOperand);
        argValues.push_back(L->base + objectReg);
        for (int i = 0; i < nargs - 1; ++i)
        {
            args.push_back(regOperand(L, ts, funcReg + 2 + i));
            argValues.push_back(L->base + funcReg + 2 + i);
        }
    }
    else
    {
        for (int i = 0; i < nargs; ++i)
        {
            args.push_back(regOperand(L, ts, funcReg + 1 + i));
            argValues.push_back(L->base + funcReg + 1 + i);
        }
    }

    // Speculation: decide before anything is recorded, since the policy may
    // swap the callee for a stub.
    const Builtin kind = builtinOf(callee);
    bool skipped = false;
    if (spec.active && (!callee || callee->isC) && kind == Builtin::None)
        skipped = true;
    speculativeCallPolicy(L, ts, callee, calleeValue, funcReg, objectReg, nargs, namecall);
    // a protected call whose C function the policy stubbed is that call, stubbed
    if (spec.active && stub && (kind == Builtin::Pcall || kind == Builtin::Xpcall) && !argValues.empty()
        && ttisfunction(argValues[0]) && clvalue(argValues[0]) == stub)
        skipped = true;

    P.call = true;
    P.funcSlot = baseOff + funcReg;
    P.nresults = nresultsField - 1;
    P.nargs = nargs;
    P.callee = skipped ? nullptr : callee;
    P.luaCallee = callee && !callee->isC && !skipped;
    for (const Operand& a : args)
        P.argSyms.push_back(a.sym);

    // A container passed as an argument is recognised (and, for a proto rule,
    // registered) here, so a builtin model below and the listing both see it.
    for (const TValue* a : argValues)
        (void)containerOf(L, ts, a);

    // Plumbing: builtins the VM uses to move vregs around.
    const auto argNumber = [&](int i, double fallback) -> double {
        if (i >= static_cast<int>(argValues.size()))
            return fallback;
        const TValue* v = argValues[i];
        if (ttisnumber(v))
            return nvalue(v);
        if (ttisinteger(v))
            return static_cast<double>(v->value.l);
        return fallback;
    };
    bool plumbing = false;
    // These models describe the VM moving vregs with a builtin it holds
    // itself. When the virtual program calls the same builtin -- the callee
    // came out of a vreg -- it is a call like any other and its result is the
    // call's.
    switch (calleeOp.sym ? Builtin::None : kind)
    {
    case Builtin::Unpack:
        if (!argValues.empty() && ttistable(argValues[0]))
        {
            LuaTable* t = hvalue(argValues[0]);
            const int cid = containerOf(L, ts, argValues[0]);
            const double first = argNumber(1, 1);
            const double last = argNumber(2, static_cast<double>(luaH_getn(t)));
            P.explicitResults = true;
            plumbing = true;
            for (double k = first; k <= last && P.resultSyms.size() < 250; ++k)
            {
                TValue key;
                setnvalue(&key, k);
                if (cid >= 0 && !exempt(argValues[0], &key))
                {
                    std::vector<Operand> none;
                    P.resultSyms.push_back(makeVRead(L, ts, cid, &key, luaH_get(t, &key), std::move(none)));
                    nodes[P.resultSyms.back()].flags |= kPlumbing;
                }
                else
                {
                    P.resultSyms.push_back(heapTableRead(t, &key));
                }
            }
        }
        break;
    case Builtin::Select:
        if (!argValues.empty() && ttisstring(argValues[0]))
        {
            // select("#", ...) depends on how many arguments there are, never
            // on what they hold.
            P.explicitResults = true;
            P.resultSyms = {0};
            plumbing = true;
        }
        else if (!argValues.empty() && (ttisnumber(argValues[0]) || ttisinteger(argValues[0])))
        {
            const int n = static_cast<int>(argNumber(0, 1));
            P.explicitResults = true;
            plumbing = true;
            const int from = n < 0 ? static_cast<int>(args.size()) + n : n;
            for (int i = std::max(1, from); i < static_cast<int>(args.size()); ++i)
                P.resultSyms.push_back(args[i].sym);
        }
        break;
    case Builtin::Rawget:
        if (argValues.size() >= 2 && ttistable(argValues[0]))
        {
            const int cid = slotContainer(L, ts, argValues[0], argValues[1]);
            P.explicitResults = true;
            plumbing = true;
            const TValue* current = luaH_get(hvalue(argValues[0]), argValues[1]);
            // rawget of a declared slot or global is the same read GETTABLE is.
            int vid = globalVreg(L, ts, argValues[0], argValues[1]);
            if (vid < 0)
                vid = slotVreg(argValues[0], argValues[1]);
            if (vid >= 0)
            {
                std::vector<Operand> none;
                P.resultSyms.push_back(makeVRead(L, ts, vid, nullptr, current, std::move(none)));
            }
            else if (cid >= 0)
            {
                std::vector<Operand> keyOnly;
                if (args[1].sym)
                    keyOnly.push_back(args[1]);
                P.resultSyms.push_back(makeVRead(L, ts, cid, argValues[1], current, std::move(keyOnly)));
            }
            else
            {
                P.resultSyms.push_back(heapTableRead(hvalue(argValues[0]), argValues[1]));
            }
        }
        break;
    case Builtin::Rawset:
        if (argValues.size() >= 3 && ttistable(argValues[0]))
        {
            const int cid = slotContainer(L, ts, argValues[0], argValues[1]);
            int vid = globalVreg(L, ts, argValues[0], argValues[1]);
            if (vid < 0)
                vid = slotVreg(argValues[0], argValues[1]);
            // Into something declared it is the vwrite, and the call is how
            // the VM made it. Into anything else it is a native call like any
            // other (the call rule), and the value's T-sym moves into the slot.
            if (vid >= 0)
            {
                plumbing = true;
                std::vector<Operand> ops{args[2]};
                makeVWrite(L, ts, vid, nullptr, argValues[2], std::move(ops));
            }
            else if (cid >= 0)
            {
                plumbing = true;
                std::vector<Operand> ops{args[1], args[2]};
                makeVWrite(L, ts, cid, argValues[1], argValues[2], std::move(ops));
            }
            else
            {
                heapTableWrite(hvalue(argValues[0]), argValues[1], args[2].sym, argValues[2]);
            }
            P.explicitResults = true;
            P.resultSyms.push_back(args[0].sym);
        }
        break;
    case Builtin::Insert:
        if (argValues.size() >= 2 && ttistable(argValues[0]))
        {
            LuaTable* t = hvalue(argValues[0]);
            const int cid = containerOf(L, ts, argValues[0]);
            TValue key;
            const std::size_t valueIndex = argValues.size() >= 3 ? 2 : 1;
            if (argValues.size() >= 3)
                key = *argValues[1];
            else
                setnvalue(&key, static_cast<double>(luaH_getn(t) + 1));
            if (cid >= 0 && !exempt(argValues[0], &key))
            {
                plumbing = true;
                std::vector<Operand> ops{valueOperand(&key), args[valueIndex]};
                makeVWrite(L, ts, cid, &key, argValues[valueIndex], std::move(ops));
            }
            else
            {
                // a native call like any other; the value's T-sym moves in
                heapTableWrite(t, &key, args[valueIndex].sym, argValues[valueIndex]);
            }
        }
        break;
    case Builtin::Move:
        // *** table.move INTO A DECLARED CONTAINER IS THE VWRITE. *** (owner,
        // 2026-10-12) a2[t + i] = a1[f + i], as rawset into it is: each slot
        // of a declared container it writes is a vwrite of the value moved
        // there -- its T-sym; a vread when a1 is declared too; else concrete,
        // with the slot's history behind it (objectCall writes the slots'
        // histories either way) -- and the call is how the VM made them.
        // Luraph v15 writes a call's results and varargs into its register
        // file this way. Every value is read before any is written: the copy
        // is as if at once, overlapping or not.
        if (argValues.size() >= 4 && ttistable(argValues[0]))
        {
            const TValue* src = argValues[0];
            const TValue* dst = argValues.size() >= 5 && !ttisnil(argValues[4]) ? argValues[4] : src;
            const double first = argNumber(1, 0);
            const double last = argNumber(2, -1);
            const double to = argNumber(3, 0);
            if (ttistable(dst) && containerOf(L, ts, dst) >= 0 && last >= first && last - first < 4096
                && first == std::floor(first) && last == std::floor(last) && to == std::floor(to))
            {
                struct Moved
                {
                    TValue key;
                    TValue value;
                    Operand op;
                };
                std::vector<Moved> moved;
                for (double k = first; k <= last; ++k)
                {
                    Moved m;
                    TValue from;
                    setnvalue(&from, k);
                    setnvalue(&m.key, to + (k - first));
                    const TValue* current = luaH_get(hvalue(src), &from);
                    m.value = *current;
                    int vid = slotVreg(src, &from);
                    const int scid = vid < 0 ? slotContainer(L, ts, src, &from) : -1;
                    if (vid >= 0 || scid >= 0)
                    {
                        std::vector<Operand> none;
                        m.op.sym = makeVRead(L, ts, vid >= 0 ? vid : scid, vid >= 0 ? nullptr : &from, current, std::move(none));
                        nodes[m.op.sym].flags |= kPlumbing;
                    }
                    else if (const SymId s = heapTableRead(hvalue(src), &from))
                    {
                        m.op.sym = s;
                        m.op.part = lastPart;
                    }
                    else
                    {
                        // the value as it is, its history the write that put
                        // it in the slot
                        m.op.text = renderOperandValue(current);
                        if (const SlotWrite* w = slotWrite(src, &from, current))
                        {
                            m.op.hist = w->node;
                            m.op.histPart = w->part;
                            m.op.version = w->version;
                        }
                    }
                    if (m.op.sym)
                    {
                        m.op.hist = m.op.sym;
                        m.op.histPart = m.op.part;
                    }
                    moved.push_back(std::move(m));
                }
                for (Moved& m : moved)
                {
                    int vid = slotVreg(dst, &m.key);
                    const int cid = vid < 0 ? slotContainer(L, ts, dst, &m.key) : -1;
                    if (vid < 0 && cid < 0)
                        continue;
                    plumbing = true;
                    std::vector<Operand> ops;
                    if (vid < 0)
                        ops.push_back(valueOperand(&m.key));
                    ops.push_back(std::move(m.op));
                    makeVWrite(L, ts, vid >= 0 ? vid : cid, vid >= 0 ? nullptr : &m.key, &m.value, std::move(ops));
                }
            }
        }
        break;
    case Builtin::Setmetatable:
    case Builtin::Assert:
        P.explicitResults = true;
        for (std::size_t i = 0; i < (kind == Builtin::Assert ? args.size() : std::min<std::size_t>(1, args.size())); ++i)
            P.resultSyms.push_back(args[i].sym);
        break;
    default:
        break;
    }
    if (kind == Builtin::Pcall || kind == Builtin::Xpcall)
    {
        P.protectedShift = kind == Builtin::Pcall ? 1 : 2;
        if (!argValues.empty() && ttisfunction(argValues[0]))
            P.protectedTarget = clvalue(argValues[0]);
        // *** THE VM'S OWN PROTECTED CALL IS PLUMBING. *** (owner, 2026-10-12)
        // pcall(f, ...) with pcall and f both concrete and f a Lua function --
        // the VM running its interpreter or a helper, protected -- runs f now,
        // as a call of f: f's parameters take the arguments' symbols (on
        // entry, above), what f returns comes back as what f returned (the
        // status concrete), and there is neither a call event nor a jump on
        // the status. Called from a vreg it is the virtual program's own
        // pcall, an ordinary call.
        if (!calleeOp.sym && !args.empty() && !args[0].sym && !skipped && P.protectedTarget && !P.protectedTarget->isC)
            plumbing = true;
    }

    // The executor's debug library reading or writing a register or an upvalue.
    // Without this it is a way around the engine: a register changed by
    // debug.setlocal was never written by an instruction. A read of a
    // symbolized register is a T-sym (a vread when it is a declared vreg); a
    // write into a symbolized register is a concrete event (a vwrite when it is
    // a vreg); either way the value's symbol moves with it.
    if (!calleeOp.sym && kind >= Builtin::DebugGetLocal && kind <= Builtin::DebugSetUpvalue)
    {
        plumbing = true;
        P.explicitResults = true;
        modelDebugAccess(L, ts, P, kind, args, argValues);
    }

    // buffer.read*/write* on a registered buffer, or on a registered range.
    if (!calleeOp.sym && callee && callee->isC && argValues.size() >= 2 && ttisbuffer(argValues[0]))
    {
        const auto op = bufferOps.find(callee->c.f);
        if (op != bufferOps.end())
        {
            const std::string& name = op->second;
            const bool write = name.rfind("write", 0) == 0;
            const std::string type = name.substr(write ? 5 : 4);
            Buffer* b = bufvalue(argValues[0]);
            const double offset = argNumber(1, 0);
            std::uint32_t width = 1;
            if (type == "u16" || type == "i16")
                width = 2;
            else if (type == "u32" || type == "i32" || type == "f32")
                width = 4;
            else if (type == "f64")
                width = 8;
            else if (type == "string")
                width = write ? (argValues.size() >= 3 && ttisstring(argValues[2]) ? tsvalue(argValues[2])->len : 1)
                              : static_cast<std::uint32_t>(std::max(1.0, argNumber(2, 1)));
            int id = containerOf(L, ts, argValues[0]);
            std::string label;
            const bool removed = exemptAt(b, offset); // tsym_remove took these bytes out
            if (removed)
                id = -1;
            if (id >= 0)
            {
                label = containers[id].label + "[" + renderNumber(offset) + "]:" + type;
            }
            else if (!bufferVregs.empty() && !realMode && !removed)
            {
                // the range starting at or before the offset, if it covers it
                auto it = bufferVregs.upper_bound({b, static_cast<std::uint32_t>(offset)});
                if (it != bufferVregs.begin())
                {
                    --it;
                    if (it->first.first == b && offset < it->first.second + it->second.first)
                    {
                        id = it->second.second;
                        label = containers[id].label;
                    }
                }
            }
            if (id >= 0)
            {
                plumbing = true;
                TValue key;
                setnvalue(&key, offset);
                if (write)
                {
                    std::vector<Operand> ops{valueOperand(&key)};
                    if (args.size() >= 3)
                        ops.push_back(args[2]);
                    const SymId w = makeVWrite(L, ts, id, &key, argValues.size() >= 3 ? argValues[2] : nullptr, std::move(ops));
                    nodes[w].label = label;
                    // the label was set after emission; fix the entry too
                    if (const std::size_t at = output.find(nodes[w].seq); at != EntryLog::npos)
                        output.edit(at, [&](Entry& entry) { entry.label = label; });
                }
                else
                {
                    std::vector<Operand> keyOnly;
                    if (args[1].sym)
                        keyOnly.push_back(args[1]);
                    const SymId r = newNode(L, ts, Kind::VRead, std::move(keyOnly));
                    nodes[r].container = id;
                    nodes[r].label = label;
                    setEventKey(nodes[r], &key);
                    nodes[r].value = "?";
                    P.explicitResults = true;
                    P.resultSyms = {r};
                    // the value read is known once the call returns
                    P.writes.push_back({P.funcSlot, r, 0});
                }
            }
        }
    }

    // *** A CALL IS A CONCRETE EVENT WHEN IT REACHES A C CLOSURE AND AT LEAST
    // ONE OF ITS REGISTERS (the callee or an argument) IS A T-SYM. ***
    //
    // That is where the virtual program touches the world. A call into a Lua
    // closure -- a virtual function, a VM helper -- is not: values flow through
    // its arguments and returns like any other instruction, and it reaches the
    // output only as part of the history of something concrete. A C call with
    // nothing symbolic in its registers is the VM's own business and never
    // appears. A callable table/userdata reaches whatever its __call is; an
    // unresolved method (a userdata's __namecall) is dispatched by C.
    bool reachesC = !callee || callee->isC;
    if (!callee && calleeValue && (ttistable(calleeValue) || ttisuserdata(calleeValue)))
    {
        LuaTable* mt = ttistable(calleeValue) ? hvalue(calleeValue)->metatable : uvalue(calleeValue)->metatable;
        if (mt)
        {
            const TValue* handler = luaH_getstr(mt, L->global->tmname[TM_CALL]);
            if (ttisfunction(handler))
                reachesC = clvalue(handler)->isC;
        }
    }
    if (skipped)
        reachesC = true;
    bool symbolic = calleeOp.sym != 0;
    for (const Operand& a : args)
        symbolic = symbolic || a.sym != 0;
    if (plumbing && !calleeOp.sym)
        symbolic = false; // its effect is already in the vreads/vwrites it produced
    const bool event = realMode ? false
                     : opt.callMode == 2 ? (reachesC || symbolic)
                     : opt.callMode == 1 ? symbolic
                                         : (symbolic && reachesC);
    // *** INSTANCE TRACING. *** (owner, 2026-10-16) What this call does to an
    // instance -- the one it is a method of (a namecall's receiver, a method
    // closure's first argument, a signal's instance), or one it makes -- is
    // an event by what it does to the DataModel (instanceBefore,
    // instanceAfter). A function it hands to an instance is probed only when
    // the instance is in `game` or came from a C-symbolic event; one handed to
    // an instance the program made and has not put in `game` waits for that
    // (gate 2, deferred); to any other instance, not at all (gate 1).
    int instanceGate = 0;
    if (!realMode && !spec.active && reachesC && kind == Builtin::None && !calleeOp.sym && hookCall(L, P, callee, argValues))
        instanceGate = 0;
    else if (tracingInstances() && reachesC && kind == Builtin::None)
        instanceGate = instanceCall(P, callee, namecall, methodKey, argValues);
    // A Lua function handed to C here is probed (below); with a callbacks
    // callback, the call's walk -- when the call is an event -- is recorded
    // for it (concretizeMirrored).
    bool probed = false;
    if (callbacksCallbackRef != LUA_NOREF && callbackAllowedHere() && callbackBudgetHere().limit > 0 && !realMode && reachesC
        && kind == Builtin::None && instanceGate == 0 && !(callee && callee->isC && neverCalls.count(callee->c.f)))
        for (const TValue* a : argValues)
            probed = probed || (ttisfunction(a) && !clvalue(a)->isC && clvalue(a)->l.p->memcat != kDebuggerMemoryCategory);
    if (event || (symbolic && !reachesC))
    {
        std::vector<Operand> ops;
        ops.push_back(calleeOp);
        for (const Operand& a : args)
            ops.push_back(a);
        const SymId id = newNode(L, ts, Kind::Call, std::move(ops));
        Node& n = nodes[id];
        n.label = calleeLabel;
        n.argCount = static_cast<int>(args.size());
        if (skipped)
            n.flags |= kSkipped;
        P.callNode = id;
        ts.cur.event = id;
        if (event)
        {
            P.callSeq = n.seq;
            if (probed)
                concretizeMirrored(id);
            else
                concretize(id);
        }
        else
        {
            P.transparentCall = true;
        }
    }

    // Callback inspection: every Lua function handed to a C function that
    // may keep it to call later is probed once the instruction's handlers
    // have run (afterInstruction). The builtins that call it right away
    // (pcall, table.sort, string.gsub, ...) run it for real anyway, and the
    // ones that only read or store it (setfenv, rawset, table.insert,
    // debug.info, ...) never call it: every classified builtin and every
    // function in neverCalls is left out (O5).
    // a function handed to an instance the program made out of `game`: kept
    // for when the instance is C-symbolic (instanceBefore)
    if (instanceGate == 2 && P.inst.active)
        for (std::size_t i = 0; i < argValues.size(); ++i)
        {
            const TValue* a = argValues[i];
            if (ttisfunction(a) && !clvalue(a)->isC && clvalue(a)->l.p->memcat != kDebuggerMemoryCategory)
                P.inst.deferred.emplace_back(static_cast<int>(i) + 1, *a);
        }
    // an instance's registration is its own event (instanceBefore): its probes
    // take that node once it is made
    const bool instanceRegistration = instanceGate == 0 && P.inst.active && P.inst.registration && !P.callNode;
    if (instanceRegistration)
        P.inst.probeFrom = ts.cur.callbackProbes.size();
    if (callbackAllowedHere() && callbackBudgetHere().limit > 0 && !realMode && reachesC && kind == Builtin::None
        && instanceGate == 0 && !(callee && callee->isC && neverCalls.count(callee->c.f)))
    {
        for (std::size_t i = 0; i < argValues.size(); ++i)
        {
            const TValue* a = argValues[i];
            if (!ttisfunction(a) || clvalue(a)->isC || clvalue(a)->l.p->memcat == kDebuggerMemoryCategory)
                continue;
            CallbackProbe probe;
            probe.function = *a;
            probe.argument = static_cast<int>(i) + 1;
            probe.callNode = P.callNode;
            if (instanceRegistration)
            {
                ts.cur.callbackProbes.push_back(probe);
                continue;
            }
            if (!probe.callNode)
            {
                // Not an event by itself; made, and output only if the probe
                // symbolizes something.
                std::vector<Operand> ops;
                ops.push_back(calleeOp);
                for (const Operand& operand : args)
                    ops.push_back(operand);
                probe.callNode = newNode(L, ts, Kind::Call, std::move(ops));
                Node& made = nodes[probe.callNode];
                made.label = calleeLabel;
                made.argCount = static_cast<int>(args.size());
                P.callNode = 0;
            }
            ref(probe.callNode);
            ts.cur.callbackProbes.push_back(probe);
        }
    }
}

void Engine::modelDebugAccess(lua_State* L, ThreadState& ts, Pending& P, Builtin kind, const std::vector<Operand>& args,
    const std::vector<const TValue*>& argValues)
{
    const auto number = [&](std::size_t i) -> int {
        if (i >= argValues.size())
            return 0;
        const TValue* v = argValues[i];
        return ttisnumber(v) ? static_cast<int>(nvalue(v)) : ttisinteger(v) ? static_cast<int>(v->value.l) : 0;
    };
    // A read: the slot's symbol, or a vread of a declared vreg, passed on
    // through a node naming the access.
    const auto readThrough = [&](SymId sym, int vreg, const TValue* value, const std::string& where) -> SymId {
        if (vreg >= 0)
        {
            std::vector<Operand> none;
            return makeVRead(L, ts, vreg, nullptr, value, std::move(none));
        }
        if (sym && opt.moves)
        {
            Operand from;
            from.sym = sym;
            from.part = lastPart;
            std::vector<Operand> ops{from};
            const SymId id = newNode(L, ts, Kind::Move, std::move(ops));
            nodes[id].label = where;
            return id;
        }
        return sym;
    };
    // A write: a vwrite into a vreg, a concrete event into a symbolized slot.
    const auto writeThrough = [&](SymId current, int vreg, const std::string& where) {
        if (argValues.size() < 3)
            return;
        std::vector<Operand> ops{args[2]};
        if (vreg >= 0)
        {
            makeVWrite(L, ts, vreg, nullptr, argValues[2], std::move(ops));
        }
        else if (current)
        {
            const SymId id = newNode(L, ts, Kind::VWrite, std::move(ops));
            nodes[id].label = where;
            nodes[id].value = renderValue(argValues[2]);
            concretize(id);
            ts.cur.event = id;
        }
    };

    switch (kind)
    {
    case Builtin::DebugGetLocal:
    case Builtin::DebugSetLocal:
    case Builtin::DebugGetStack:
    case Builtin::DebugSetStack:
    {
        if (argValues.size() < 2)
            return;
        CallInfo* frame = frameFor(L, argValues[0]);
        if (!frame || !ttisfunction(frame->func) || clvalue(frame->func)->isC)
            return;
        Proto* fp = clvalue(frame->func)->l.p;
        const bool named = kind == Builtin::DebugGetLocal || kind == Builtin::DebugSetLocal;
        int reg = -1;
        std::string where;
        if (named)
        {
            const int at = frame->savedpc && frame->savedpc > fp->code ? static_cast<int>(frame->savedpc - fp->code) - 1 : 0;
            if (const LocVar* v = luaF_getlocal(fp, number(1), at))
            {
                reg = v->reg;
                where = std::string("debug.") + (kind == Builtin::DebugGetLocal ? "getlocal" : "setlocal") + "(" + getstr(v->varname) + ")";
            }
        }
        else
        {
            reg = number(1) - 1;
            where = std::string("debug.") + (kind == Builtin::DebugGetStack ? "getstack" : "setstack") + "(R" + std::to_string(reg) + ")";
        }
        if (reg < 0)
            return;
        const std::ptrdiff_t slot = (frame->base - L->stack) + reg;
        if (slot < 0 || slot >= L->stacksize)
            return;
        const int vreg = registerVreg(fp, reg);
        const SymId current = slotSym(ts, L, slot);
        if (kind == Builtin::DebugGetLocal || kind == Builtin::DebugGetStack)
        {
            const SymId read = readThrough(current, vreg, L->stack + slot, where);
            P.resultSyms = kind == Builtin::DebugGetLocal ? std::vector<SymId>{0, read} : std::vector<SymId>{read};
        }
        else
        {
            writeThrough(current, vreg, where);
            if (argValues.size() >= 3)
                P.writes.push_back({slot, args[2].sym, args[2].part});
        }
        return;
    }
    case Builtin::DebugGetUpvalue:
    case Builtin::DebugSetUpvalue:
    {
        if (argValues.size() < 2 || !ttisfunction(argValues[0]) || clvalue(argValues[0])->isC)
            return;
        Closure* f = clvalue(argValues[0]);
        const int index = number(1) - 1;
        if (index < 0 || index >= f->nupvalues)
            return;
        const int vreg = upvalueVreg(f, index);
        const SymId current = upvalueSym(ts, L, f, index);
        const std::string where = std::string("debug.") + (kind == Builtin::DebugGetUpvalue ? "getupvalue" : "setupvalue")
            + "(U" + std::to_string(index + 1) + ")";
        if (kind == Builtin::DebugGetUpvalue)
        {
            P.resultSyms = {readThrough(current, vreg, upvalueValue(f, index), where)};
            return;
        }
        writeThrough(current, vreg, where);
        if (argValues.size() < 3)
            return;
        TValue* ur = &f->l.uprefs[index];
        if (ttisupval(ur) && upvalue(ur)->v != &upvalue(ur)->u.value)
        {
            const std::ptrdiff_t slot = upvalue(ur)->v - L->stack;
            if (slot >= 0 && slot < L->stacksize)
            {
                P.writes.push_back({slot, args[2].sym, args[2].part});
                return;
            }
        }
        const HeapKey key = upvalueKey(f, index);
        if (args[2].sym || heap.count(key))
            heapSet(key, args[2].sym, argValues[2], nullptr, args[2].part);
        return;
    }
    case Builtin::DebugGetLocals:
    {
        if (argValues.empty())
            return;
        CallInfo* frame = frameFor(L, argValues[0]);
        if (!frame || !ttisfunction(frame->func) || clvalue(frame->func)->isC)
            return;
        Proto* fp = clvalue(frame->func)->l.p;
        const int at = frame->savedpc && frame->savedpc > fp->code ? static_cast<int>(frame->savedpc - fp->code) - 1 : 0;
        P.tableResult = true;
        for (int n = 1; n <= 255; ++n)
        {
            const LocVar* v = luaF_getlocal(fp, n, at);
            if (!v)
                break;
            const std::ptrdiff_t slot = (frame->base - L->stack) + v->reg;
            const std::string name = getstr(v->varname);
            const SymId current = slot < L->stacksize ? slotSym(ts, L, slot) : 0;
            P.tableSyms.emplace_back(name, readThrough(current, registerVreg(fp, v->reg), L->stack + slot,
                "debug.getlocals(" + name + ")"));
        }
        return;
    }
    case Builtin::DebugGetUpvalues:
    {
        if (argValues.empty() || !ttisfunction(argValues[0]) || clvalue(argValues[0])->isC)
            return;
        Closure* f = clvalue(argValues[0]);
        P.tableResult = true;
        for (int i = 0; i < f->nupvalues; ++i)
            P.tableSyms.emplace_back(std::string(), readThrough(upvalueSym(ts, L, f, i), upvalueVreg(f, i), upvalueValue(f, i),
                "debug.getupvalues(U" + std::to_string(i + 1) + ")"));
        return;
    }
    default:
        return;
    }
}

void Engine::handleJcc(lua_State* L, ThreadState& ts, Pending& P, Proto* p, const Instruction* pc, std::vector<Operand> ops)
{
    const int index = static_cast<int>(pc - p->code);
    const JumpShape shape = jumpShape(p->code, index);
    if (!anySym(ops))
        return;
    ts.cur.symbolicJcc = true;
    const SymId id = newNode(L, ts, Kind::Jcc, std::move(ops));
    Node& n = nodes[id];
    n.target = shape.target;
    n.fallthrough = shape.fallthrough;
    n.taken = predictJump(L, p, index);
    P.jcc = true;
    P.jccNode = id;
    P.jccSeq = n.seq;
    P.target = shape.target;
    P.fallthrough = shape.fallthrough;
    // whether the jcc handler explores it (below), and so asks its callback:
    // then the jump's walk is recorded for the callback too
    const bool explored = !(!onlyVfuncs.empty() && nodes[id].vfunc && !onlyVfuncs.count(nodes[id].vfunc)) && jccAllowedHere()
        && jccBudgetHere().limit > 0;
    if (explored && jccCallbackRef != LUA_NOREF)
        concretizeMirrored(id);
    else
        concretize(id);
    ts.cur.event = id;
    // The jcc handler explores the other side -- with a jcc callback, asking
    // it first. A limit of 0 is off: nothing explored, nothing asked (owner,
    // 2026-10-14; a callback used to be asked whatever the limit).
    //
    // *** NOT A JUMP `only` LEAVES OUT. *** (O4, owner 2026-10-13) A jump in
    // an activation of a virtual function `only` excludes makes no event (see
    // concretize), and neither is it explored or asked about: on
    // unknown-obfuscated 91% of the jcc callback's questions were about
    // Luraph's own runtime functions, every one refused. A handler's own
    // symbolic.jcc for this jump still explores it.
    if (explored)
    {
        ts.cur.exploreLimit = jccBudgetHere().limit;
        ts.cur.autoJcc = true;
    }
}

void Engine::process(lua_State* L, ThreadState& ts, int depth, Closure* cl, Proto* p, const Instruction* pc)
{
    (void)depth;
    const Instruction insn = *pc;
    const int op = LUAU_INSN_OP(insn);
    const int A = LUAU_INSN_A(insn);
    const int B = LUAU_INSN_B(insn);
    const int C = LUAU_INSN_C(insn);
    const std::uint32_t aux = pc + 1 < p->code + p->sizecode ? pc[1] : 0;
    Pending& P = ts.pending[depth];
    P.reset();
    P.valid = true;
    ts.pendingTop = std::max(ts.pendingTop, depth);
    P.serial = ++pendingSerial;
    P.opcode = op;
    const StkId base = L->base;

    const auto unary = [&](int dest, int src) {
        if (!peek(L, ts, src))
        {
            writeReg(L, ts, P, dest, 0);
            return;
        }
        std::vector<Operand> ops{regOperand(L, ts, src)};
        SymId s = 0;
        if (anySym(ops))
        {
            s = newNode(L, ts, Kind::Op, std::move(ops));
            nodes[s].label = arithSymbol(op) ? arithSymbol(op) : "";
        }
        writeReg(L, ts, P, dest, s);
        ts.cur.event = s;
    };
    const auto binary = [&](int dest, Operand lhs, Operand rhs) {
        if (!lhs.sym && !rhs.sym)
        {
            // A Lua arithmetic metamethod still returns into dest.
            P.mmDest = ts.cur.baseOff + dest;
            writeReg(L, ts, P, dest, 0);
            return;
        }
        std::vector<Operand> ops{std::move(lhs), std::move(rhs)};
        SymId s = 0;
        if (anySym(ops))
        {
            s = newNode(L, ts, Kind::Op, ops);
            nodes[s].label = arithSymbol(op) ? arithSymbol(op) : "";
        }
        P.mmDest = ts.cur.baseOff + dest;
        P.mmArgs = {ops[0].sym, ops[1].sym};
        writeReg(L, ts, P, dest, s);
        ts.cur.event = s;
    };

    switch (op)
    {
    case LOP_NOP: case LOP_BREAK: case LOP_COVERAGE: case LOP_JUMP: case LOP_JUMPBACK: case LOP_JUMPX:
    case LOP_FORGPREP: case LOP_FORGPREP_INEXT: case LOP_FORGPREP_NEXT: case LOP_NEWCLASSMEMBER:
    case LOP_NATIVECALL: case LOP_PREPVARARGS: case LOP_CAPTURE:
        break;

    case LOP_LOADNIL: case LOP_LOADB: case LOP_LOADN: case LOP_LOADK: case LOP_LOADKX:
        writeReg(L, ts, P, A, 0);
        break;

    case LOP_MOVE:
    {
        if (!peek(L, ts, B))
        {
            writeReg(L, ts, P, A, 0);
            break;
        }
        Operand src = regOperand(L, ts, B);
        SymId s = src.sym;
        std::uint16_t part = src.part;
        if (s && opt.moves)
        {
            std::vector<Operand> ops{src};
            s = newNode(L, ts, Kind::Move, std::move(ops));
            part = 0;
        }
        writeReg(L, ts, P, A, s, part);
        ts.cur.event = s;
        break;
    }

    case LOP_GETGLOBAL:
    case LOP_SETGLOBAL:
    {
        TValue env;
        sethvalue(L, &env, cl->env);
        const TValue* key = &p->k[aux];
        const int gid = globalByName(key);
        if (gid >= 0)
        {
            // A declared global: a vread, or a vwrite whatever is stored.
            if (op == LOP_GETGLOBAL)
            {
                std::vector<Operand> none;
                const SymId s = makeVRead(L, ts, gid, nullptr, lookupGlobal(L, cl->env, key), std::move(none));
                writeReg(L, ts, P, A, s);
                ts.cur.event = s;
            }
            else
            {
                if (spec.active)
                    snapshotStoreTarget(L, cl->env, key);
                std::vector<Operand> ops{regOperand(L, ts, A)};
                ts.cur.event = makeVWrite(L, ts, gid, nullptr, base + A, std::move(ops));
            }
            break;
        }
        const int cid = slotContainer(L, ts, &env, key);
        if (op == LOP_GETGLOBAL)
        {
            SymId s = 0;
            if (cid >= 0)
            {
                std::vector<Operand> none;
                s = makeVRead(L, ts, cid, key, luaH_get(cl->env, key), std::move(none));
            }
            else if (SymId stored = heapTableRead(cl->env, key))
            {
                Operand st;
                st.sym = stored;
                std::vector<Operand> ops{textOperand("_ENV"), valueOperand(key), st};
                s = newNode(L, ts, Kind::Load, std::move(ops));
                nodes[s].flags |= kMoved;
            }
            writeReg(L, ts, P, A, s);
            ts.cur.event = s;
        }
        else
        {
            if (spec.active)
                snapshotStoreTarget(L, cl->env, key);
            Operand value = regOperand(L, ts, A);
            if (cid >= 0)
            {
                std::vector<Operand> ops{valueOperand(key), value};
                ts.cur.event = makeVWrite(L, ts, cid, key, base + A, std::move(ops));
            }
            else
            {
                heapTableWrite(cl->env, key, value.sym, base + A);
            }
        }
        break;
    }

    case LOP_GETUPVAL:
    {
        SymId s = 0;
        const int vreg = B < cl->nupvalues ? upvalueVreg(cl, B) : -1;
        if (vreg >= 0)
        {
            std::vector<Operand> none;
            s = makeVRead(L, ts, vreg, nullptr, upvalueValue(cl, B), std::move(none));
        }
        else if (B < cl->nupvalues)
        {
            s = upvalueSym(ts, L, cl, B);
            if (s && opt.moves)
            {
                Operand src;
                src.sym = s;
                std::vector<Operand> ops{src};
                s = newNode(L, ts, Kind::Move, std::move(ops));
                nodes[s].label = "upvalue " + std::to_string(B);
            }
        }
        writeReg(L, ts, P, A, s);
        ts.cur.event = s;
        break;
    }

    case LOP_SETUPVAL:
    {
        if (B >= cl->nupvalues)
            break;
        Operand value = regOperand(L, ts, A);
        const int vreg = upvalueVreg(cl, B);
        TValue* ur = &cl->l.uprefs[B];
        if (spec.active && ttisupval(ur))
        {
            // A closed upvalue holds its own value; an open one on ANOTHER
            // thread's stack (a coroutine writing its creator's local) lives in
            // a stack the snapshot of this thread does not cover. Both are
            // saved here. One open on this thread's stack is covered already.
            UpVal* uv = upvalue(ur);
            const bool onThisStack = uv->v >= L->stack && uv->v < L->stack + L->stacksize;
            if (uv->v == &uv->u.value || !onThisStack)
                snapshotUpvalue(uv);
        }
        if (vreg >= 0)
        {
            std::vector<Operand> ops{value};
            ts.cur.event = makeVWrite(L, ts, vreg, nullptr, base + A, std::move(ops));
            break;
        }
        if (ttisupval(ur))
        {
            UpVal* uv = upvalue(ur);
            if (uv->v != &uv->u.value)
            {
                const std::ptrdiff_t slot = uv->v - L->stack;
                if (slot >= 0 && slot < L->stacksize)
                {
                    // An open upvalue IS a stack slot; it changes after the
                    // instruction, so it is committed like a register.
                    P.writes.push_back({slot, value.sym, 0});
                }
                else
                {
                    ThreadState* ots = nullptr;
                    if (lua_State* owner = stackOwner(L, uv->v, ots))
                        P.foreignWrites.push_back({owner, {uv->v - owner->stack, value.sym, 0}});
                }
                break;
            }
        }
        const HeapKey key = upvalueKey(cl, B);
        if (value.sym || heap.count(key))
            heapSet(key, value.sym, base + A, nullptr);
        break;
    }

    case LOP_CLOSEUPVALS:
    {
        const StkId level = base + A;
        closingUpvalues(L, ts, level);
        for (UpVal* uv = L->openupval; uv && uv->v >= level; uv = uv->u.open.threadnext)
        {
            const std::ptrdiff_t slot = uv->v - L->stack;
            const SymId s = slotSym(ts, L, slot);
            HeapKey key;
            key.obj = uv;
            key.tag = 10;
            if (s || heap.count(key))
                heapSet(key, s, uv->v, nullptr);
        }
        break;
    }

    case LOP_GETIMPORT:
    {
        SymId s = 0;
        TValue env;
        sethvalue(L, &env, cl->env);
        const int count = static_cast<int>(aux >> 30);
        const int rootK = static_cast<int>((aux >> 20) & 1023);
        const int gid = count > 0 && rootK < p->sizek ? globalByName(&p->k[rootK]) : -1;
        if (gid >= 0)
        {
            // `a.b.c` where `a` is a declared global: a vread of `a`, then a
            // load per further name, so the path stays in its history.
            const TValue* value = lookupGlobal(L, cl->env, &p->k[rootK]);
            std::vector<Operand> none;
            s = makeVRead(L, ts, gid, nullptr, value, std::move(none));
            for (int i = 1; i < count; ++i)
            {
                const int k = static_cast<int>((aux >> (20 - 10 * i)) & 1023);
                if (k >= p->sizek)
                    break;
                Operand from;
                from.sym = s;
                std::vector<Operand> ops{from, valueOperand(&p->k[k])};
                s = newNode(L, ts, Kind::Load, std::move(ops));
                value = value && ttistable(value) ? luaH_get(hvalue(value), &p->k[k]) : nullptr;
                nodes[s].value = value ? renderValue(value) : "?";
            }
            writeReg(L, ts, P, A, s);
            ts.cur.event = s;
            break;
        }
        const int cid = count > 0 && rootK < p->sizek ? slotContainer(L, ts, &env, &p->k[rootK]) : containerOf(L, ts, &env);
        if (cid >= 0)
        {
            std::string path;
            for (int i = 0; i < count; ++i)
            {
                const int k = static_cast<int>((aux >> (20 - 10 * i)) & 1023);
                if (k < p->sizek && ttisstring(&p->k[k]))
                    path += (i ? "." : "") + std::string(getstr(tsvalue(&p->k[k])));
            }
            std::vector<Operand> none;
            const TValue* value = &p->k[LUAU_INSN_D(insn)];
            s = makeVRead(L, ts, cid, nullptr, value, std::move(none), ("." + path).c_str());
        }
        writeReg(L, ts, P, A, s);
        ts.cur.event = s;
        break;
    }

    case LOP_GETTABLE:
        handleLoad(L, ts, P, A, B, base + C, C);
        break;
    case LOP_GETTABLEKS:
    case LOP_GETUDATAKS:
        handleLoad(L, ts, P, A, B, &p->k[op == LOP_GETUDATAKS ? LUAU_INSN_AUX_KV16(aux) : aux], -1);
        break;
    case LOP_GETTABLEN:
    {
        TValue key;
        setnvalue(&key, C + 1);
        handleLoad(L, ts, P, A, B, &key, -1);
        break;
    }
    case LOP_SETTABLE:
        handleStore(L, ts, P, A, B, base + C, C);
        break;
    case LOP_SETTABLEKS:
    case LOP_SETUDATAKS:
        handleStore(L, ts, P, A, B, &p->k[op == LOP_SETUDATAKS ? LUAU_INSN_AUX_KV16(aux) : aux], -1);
        break;
    case LOP_SETTABLEN:
    {
        TValue key;
        setnvalue(&key, C + 1);
        handleStore(L, ts, P, A, B, &key, -1);
        break;
    }

    case LOP_NEWCLOSURE:
    case LOP_DUPCLOSURE:
    {
        writeReg(L, ts, P, A, 0);
        const Proto* child = nullptr;
        if (op == LOP_NEWCLOSURE)
        {
            const int d = LUAU_INSN_D(insn);
            child = d >= 0 && d < p->sizep ? p->p[d] : nullptr;
        }
        else
        {
            const TValue* kv = &p->k[LUAU_INSN_D(insn)];
            child = ttisfunction(kv) && !clvalue(kv)->isC ? clvalue(kv)->l.p : nullptr;
        }
        if (!child)
            break;
        P.closure = true;
        P.closureSlot = ts.cur.baseOff + A;
        for (int i = 0; i < child->nups; ++i)
        {
            const Instruction capture = pc[1 + i];
            if (LUAU_INSN_OP(capture) != LOP_CAPTURE)
                break;
            const int type = LUAU_INSN_A(capture);
            const int source = LUAU_INSN_B(capture);
            if (type == LCT_VAL)
            {
                const SymId s = slotSym(ts, L, ts.cur.baseOff + source);
                if (s)
                    P.captures.emplace_back(i, s);
            }
            else if (type == LCT_UPVAL && source < cl->nupvalues && !ttisupval(&cl->l.uprefs[source]))
            {
                const SymId s = upvalueSym(ts, L, cl, source);
                if (s)
                    P.captures.emplace_back(i, s);
            }
        }
        break;
    }

    case LOP_NAMECALL:
    case LOP_NAMECALLUDATA:
    {
        const TValue* methodKey = &p->k[op == LOP_NAMECALLUDATA ? LUAU_INSN_AUX_KV16(aux) : aux];
        profileTable(ts, base + B, methodKey, false, B, -1);
        // NAMECALL falls through into its CALL without a step for it.
        const Instruction call = pc[2];
        handleCall(L, ts, P, cl, p, A, LUAU_INSN_B(call), LUAU_INSN_C(call), true, B, methodKey);
        break;
    }

    case LOP_CALL:
    case LOP_CALLFB:
        handleCall(L, ts, P, cl, p, A, B, C, false, -1, nullptr);
        break;

    case LOP_RETURN:
    {
        int n = B > 0 ? B - 1 : static_cast<int>(L->top - (base + A));
        n = std::max(0, std::min(n, 250));
        std::vector<Operand> ops;
        std::vector<SymId> syms;
        ts.ret.hists.clear();
        for (int i = 0; i < n; ++i)
        {
            ops.push_back(regOperand(L, ts, A + i));
            syms.push_back(ops.back().sym);
            ts.ret.hists.emplace_back(ops.back().hist, ops.back().histPart);
        }
        // This frame's open upvalues close as it returns.
        closingUpvalues(L, ts, base);
        // With a vpc declared, only the interpreter's own returns are virtual
        // returns; a helper's (an __index proxy's) is plumbing.
        if (opt.returns && anySym(ops) && (vpcRules.empty() || vpcRules.count(p)))
        {
            const SymId id = newNode(L, ts, Kind::Return, std::move(ops));
            concretize(id);
            ts.cur.event = id;
        }
        ts.ret.valid = true;
        ts.ret.depth = depth;
        ts.ret.serial = ++pendingSerial;
        ts.ret.syms = std::move(syms);
        if (spec.active && depth <= spec.depth)
            throw SpecAbort{"return"};
        break;
    }

    case LOP_JUMPIF:
    case LOP_JUMPIFNOT:
    case LOP_JUMPXEQKNIL:
    case LOP_JUMPXEQKB:
    case LOP_CMPPROTO:
        if (peek(L, ts, A))
            handleJcc(L, ts, P, p, pc, {regOperand(L, ts, A)});
        break;
    case LOP_JUMPXEQKN:
    case LOP_JUMPXEQKS:
        if (peek(L, ts, A))
            handleJcc(L, ts, P, p, pc, {regOperand(L, ts, A), constOperand(p, static_cast<int>(LUAU_INSN_AUX_KV(aux)))});
        break;
    case LOP_JUMPIFEQ: case LOP_JUMPIFLE: case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTEQ: case LOP_JUMPIFNOTLE: case LOP_JUMPIFNOTLT:
        if (peek(L, ts, A) || peek(L, ts, static_cast<int>(aux)))
            handleJcc(L, ts, P, p, pc, {regOperand(L, ts, A), regOperand(L, ts, static_cast<int>(aux))});
        break;
    case LOP_FORNPREP:
        if (peek(L, ts, A) || peek(L, ts, A + 1) || peek(L, ts, A + 2))
            handleJcc(L, ts, P, p, pc, {regOperand(L, ts, A), regOperand(L, ts, A + 1), regOperand(L, ts, A + 2)});
        break;
    case LOP_FORNLOOP:
    {
        if (!peek(L, ts, A) && !peek(L, ts, A + 1) && !peek(L, ts, A + 2))
        {
            writeReg(L, ts, P, A + 2, 0);
            break;
        }
        Operand limit = regOperand(L, ts, A);
        Operand step = regOperand(L, ts, A + 1);
        Operand index = regOperand(L, ts, A + 2);
        if (step.sym || index.sym)
        {
            std::vector<Operand> ops{index, step};
            const SymId s = newNode(L, ts, Kind::Op, std::move(ops));
            nodes[s].label = "+";
            writeReg(L, ts, P, A + 2, s);
        }
        handleJcc(L, ts, P, p, pc, {limit, step, index});
        break;
    }
    case LOP_FORGLOOP:
    {
        const int nvars = static_cast<int>(aux & 0xff);
        std::vector<Operand> ops{regOperand(L, ts, A), regOperand(L, ts, A + 1), regOperand(L, ts, A + 2)};
        // The values a table iteration produces come out of the table: shadow
        // them from it when the generator is the builtin next.
        SymId s = 0;
        if (anySym(ops))
        {
            s = newNode(L, ts, Kind::Op, ops);
            nodes[s].label = "iterate";
        }
        for (int i = 0; i < nvars; ++i)
            writeReg(L, ts, P, A + 3 + i, s);
        writeReg(L, ts, P, A + 2, s);
        if (ttisfunction(base + A) && !clvalue(base + A)->isC)
        {
            P.rangeDest = ts.cur.baseOff + A + 3;
            P.rangeCount = nvars;
        }
        handleJcc(L, ts, P, p, pc, std::move(ops));
        break;
    }

    case LOP_ADD: case LOP_SUB: case LOP_MUL: case LOP_DIV: case LOP_MOD: case LOP_POW: case LOP_IDIV:
    case LOP_AND: case LOP_OR:
        if (!peek(L, ts, B) && !peek(L, ts, C))
            binary(A, Operand{}, Operand{});
        else
            binary(A, regOperand(L, ts, B), regOperand(L, ts, C));
        break;
    case LOP_ADDK: case LOP_SUBK: case LOP_MULK: case LOP_DIVK: case LOP_MODK: case LOP_POWK: case LOP_IDIVK:
    case LOP_ANDK: case LOP_ORK:
        if (!peek(L, ts, B))
            binary(A, Operand{}, Operand{});
        else
            binary(A, regOperand(L, ts, B), constOperand(p, C));
        break;
    case LOP_SUBRK: case LOP_DIVRK:
        if (!peek(L, ts, C))
            binary(A, Operand{}, Operand{});
        else
            binary(A, constOperand(p, B), regOperand(L, ts, C));
        break;

    case LOP_CONCAT:
    {
        std::vector<Operand> ops;
        for (int r = B; r <= C; ++r)
            ops.push_back(regOperand(L, ts, r));
        SymId s = 0;
        if (anySym(ops))
        {
            s = newNode(L, ts, Kind::Op, std::move(ops));
            nodes[s].label = "..";
        }
        writeReg(L, ts, P, A, s);
        ts.cur.event = s;
        break;
    }

    case LOP_NOT:
    case LOP_MINUS:
    case LOP_LENGTH:
        unary(A, B);
        break;

    case LOP_NEWTABLE:
    case LOP_DUPTABLE:
        writeReg(L, ts, P, A, 0);
        P.freshTable = ts.cur.baseOff + A;
        break;

    case LOP_SETLIST:
    {
        const TValue* t = base + A;
        const int count = C > 0 ? C - 1 : static_cast<int>(L->top - (base + B));
        if (!ttistable(t))
            break;
        if (spec.active)
            snapshotStoreTarget(L, hvalue(t), nullptr);
        const int cid = containerOf(L, ts, t);
        (void)regOperand(L, ts, A); // the table register is read
        for (int i = 0; i < std::max(0, std::min(count, 4096)); ++i)
        {
            TValue key;
            setnvalue(&key, static_cast<double>(aux) + i);
            Operand value = regOperand(L, ts, B + i);
            if (cid >= 0 && !exempt(t, &key))
            {
                std::vector<Operand> ops{valueOperand(&key), value};
                makeVWrite(L, ts, cid, &key, base + B + i, std::move(ops));
            }
            else
            {
                heapTableWrite(hvalue(t), &key, value.sym, base + B + i, value.part);
            }
        }
        break;
    }

    case LOP_GETVARARGS:
    {
        const int n = static_cast<int>(base - L->ci->func) - p->numparams - 1;
        const int count = B > 0 ? B - 1 : n;
        const std::ptrdiff_t first = (base - L->stack) - n;
        for (int j = 0; j < std::max(0, std::min(count, 250)); ++j)
        {
            SymId s = j < n ? slotSym(ts, L, first + j) : 0;
            if (s && opt.moves)
            {
                Operand src;
                src.sym = s;
                std::vector<Operand> ops{src};
                s = newNode(L, ts, Kind::Move, std::move(ops));
                nodes[s].label = "vararg " + std::to_string(j + 1);
            }
            writeReg(L, ts, P, A + j, s);
        }
        break;
    }

    case LOP_FASTCALL:
    case LOP_FASTCALL1:
    case LOP_FASTCALL2:
    case LOP_FASTCALL2K:
    case LOP_FASTCALL3:
        // An inline builtin would compute its result with no CALL to decode.
        // Clearing safeenv makes this FASTCALL (and every later one in this
        // environment) bail into the GETIMPORT+CALL that follows it.
        if (cl->env && cl->env->safeenv)
            cl->env->safeenv = false;
        break;

    default:
        break;
    }
}

void deliver(lua_State* L, Engine& e);
bool invertJump(Proto* p, int index, int predicted);
void restoreInversion();

void Engine::before(lua_State* L)
{
    if (!enabled)
        return;
    if (debuggerInCallback() && !spec.active)
        return; // the debugger's own traffic
    CallInfo* ci = L->ci;
    if (ci == L->base_ci || !ttisfunction(ci->func))
        return;
    Closure* cl = clvalue(ci->func);
    if (cl->isC)
        return;
    Proto* p = cl->l.p;
    if (!ci->savedpc || ci->savedpc <= p->code)
        return;
    const Instruction* pc = ci->savedpc - 1;
    if (pc >= p->code + p->sizecode)
        return;

    if (spec.active && L == spec.L)
    {
        if (opt.tracePaths > 0 && static_cast<int>(spec.trace.size()) < opt.tracePaths)
        {
            char line[96];
            std::snprintf(line, sizeof(line), "%d %s depth=%d", static_cast<int>(pc - p->code), opcodeName(LUAU_INSN_OP(*pc)),
                static_cast<int>(ci - L->base_ci));
            std::string entry = line;
            // A call names what it calls: the one thing a path can do that
            // reaches outside the state it restores.
            if (LUAU_INSN_OP(*pc) == LOP_CALL)
                entry += " -> " + renderValue(L->base + LUAU_INSN_A(*pc));
            spec.trace.push_back(std::move(entry));
        }
        if (++spec.count > spec.limit)
            throw SpecAbort{"limit"};
        // O3: a path that keeps what it makes ends before it fills the machine
        if (opt.pathMemory && (spec.count & 4095) == 0 && pathMemoryNow(L) > spec.memoryAtStart + opt.pathMemory)
            throw SpecAbort{"memory"};
        if (p->memcat == kDebuggerMemoryCategory)
            throw SpecAbort{"debugger-code"};
    }
    if (p->memcat == kDebuggerMemoryCategory)
        return; // a hook body: the operator's code, not the guest's
    checkFingerprints(p);

    ++instructions;
    const int depth = static_cast<int>(ci - L->base_ci);
    ThreadState& ts = threadState(L);
    emitting(L, ts);
    ensureStack(ts, L);

    // Frames deeper than this one are gone (returned or unwound): whatever
    // they left pending can never commit.
    for (int d = depth + 1; d <= ts.pendingTop && d < static_cast<int>(ts.pending.size()); ++d)
        ts.pending[d].valid = false;
    ts.pendingTop = std::min(ts.pendingTop, depth);
    // ...and so are their activations. The next frame at one of those depths
    // is a new one even when it runs the same closure at the same base -- a
    // Lua function a metamethod or a C function enters again, which no CALL
    // the engine decoded announces -- so it gets a serial of its own rather
    // than carrying on the one that returned.
    for (int d = depth + 1; d <= ts.frameTop && d < static_cast<int>(ts.frames.size()); ++d)
        ts.frames[d].base = -1;
    ts.frameTop = depth;

    detectFrame(L, ts, depth, cl, p);
    const int pcIndex = static_cast<int>(pc - p->code);
    if (ts.pending[depth].valid)
        commit(L, ts, depth, pcIndex);
    // instance tracing: a parent changed -- an instance it watches may be in
    // `game` now
    if (gOracle && !spec.active)
        instanceStep(L, ts, false);
    // symbolic.vip: what the last instruction wrote is in place now; a write
    // to the VIP is put to its callback once this step's handlers have run
    if (vip.declared && vipAllowedHere())
        detectVip(L, ts);

    Current& cur = ts.cur;
    cur.reset();
    cur.valid = true;
    cur.depth = depth;
    cur.baseOff = L->base - L->stack;
    cur.pc = pcIndex;
    cur.proto = p;
    cur.closure = cl;
    cur.opcode = LUAU_INSN_OP(*pc);
    cur.insn = *pc;
    cur.aux = Luau::getOpLength(static_cast<LuauOpcode>(cur.opcode)) == 2 && pcIndex + 1 < p->sizecode ? pc[1] : 0;
    cur.rules = rulesFor(p);
    if (cur.rules)
        for (const ProtoRule& rule : *cur.rules)
            cur.registerVregs = cur.registerVregs || rule.what == 2;

    if (profiling && !spec.active)
        ++protoProfiles[p].instructions;

    instructionSeq = seq;
    process(L, ts, depth, cl, p, pc);
    recordHistory(L, ts, ts.pending[depth], cl, p, pc);
    // instance tracing: a registration's or an effect's event, before it runs;
    // and what is due for the instances that became C-symbolic
    if (!spec.active)
    {
        if (ts.pending[depth].inst.active)
            instanceBefore(L, ts, ts.pending[depth]);
        if (gOracle)
            instanceStep(L, ts, true);
    }
    if (realMode && !spec.active)
        emitReal(L, ts, ts.pending[depth], p, pc, depth);
    // The level's callback: this instruction's C-sym walks are done, and the
    // history they used up goes once it has seen them (a probe's wait for the
    // probe to end). Before the collector, which would free it sooner.
    if (!spec.active && (callbackRef != LUA_NOREF || !deferredUnlink.empty() || liveHeld))
        deliver(L, *this);
    maybeCollect();
}

void Engine::after(lua_State* L)
{
    if (!enabled)
        return;
    // Inside a probe only its own thread runs; another thread's step is not
    // part of it.
    if (spec.active && L != spec.L)
        return;
    if (debuggerInCallback())
        return;
    const auto it = threads.find(L);
    if (it == threads.end())
        return;
    ThreadState& ts = it->second;
    if (!ts.cur.valid)
        return;
    emitting(L, ts);
    // Taken out first: a probe's snapshot must not carry them back in.
    std::vector<CallbackProbe> probes = std::move(ts.cur.callbackProbes);
    ts.cur.callbackProbes.clear();
    // instance tracing: callbacks handed to an instance before it became
    // C-symbolic, now due -- probed one after another (releaseCallbacks)
    if (!scReady.empty() && !spec.active)
    {
        probes.insert(probes.end(), scReady.begin(), scReady.end());
        scReady.clear();
    }
    // the write to the VIP the step began with (symbolic.vip), first: the
    // path it explores starts at this instruction
    if (vipFound.L == L && vipFound.step == instructions)
        askVip(L, ts);
    if (ts.cur.autoJcc)
    {
        // the jcc handler's own exploration: the jcc callback decides it
        Budget budget = jccBudgetHere();
        bool go = budget.limit > 0;
        if (jccCallbackRef != LUA_NOREF)
        {
            const JccDecision decision = askJccCallback(L, ts, budget);
            go = decision.explore && decision.budget.limit > 0;
            if (decision.invert && ts.cur.valid && ts.cur.proto && L->ci - L->base_ci == ts.cur.depth
                && invertJump(ts.cur.proto, ts.cur.pc, predictJump(L, ts.cur.proto, ts.cur.pc)))
            {
                // the run takes the other side; the side it would have taken
                // is not explored either
                go = false;
                if (ts.cur.event && nodes[ts.cur.event].live)
                    if (const std::size_t at = output.find(nodes[ts.cur.event].seq); at != EntryLog::npos)
                        output.edit(at, [](Entry& entry) { entry.inverted = true; });
            }
            else
            {
                // its own limits, if it gave any, for this path and
                // everything inside it
                budget = decision.budget;
            }
        }
        ts.cur.autoJcc = false;
        if (go)
            explore(L, ts, budget.limit, budget);
        else
            ts.cur.exploreLimit = 0;
    }
    else if (ts.cur.exploreLimit > 0)
    {
        explore(L, ts, ts.cur.exploreLimit);
    }
    std::vector<std::uint64_t> registrations;
    for (const CallbackProbe& probe : probes)
        if (probe.callNode && nodes[probe.callNode].live)
            registrations.push_back(nodes[probe.callNode].seq);
    for (const CallbackProbe& probe : probes)
        probeCallback(L, ts, probe);
    for (const std::uint64_t at : registrations)
        eventWalks.erase(at);
    // a deferred callback's function, held until it was probed
    for (const CallbackProbe& probe : probes)
        if (probe.functionRef != LUA_NOREF)
            debuggerUnref(L, probe.functionRef);
    // what the probes, and the handlers before them, C-symbolized
    if (!spec.active && (callbackRef != LUA_NOREF || !deferredUnlink.empty() || liveHeld))
        deliver(L, *this);
}

// While a symbolic callback runs on a probe's path, the steps of its own code
// are no part of the path: the engine does not see them.
int gCallbackOnPath = 0;

// *** A JUMP THE JCC CALLBACK INVERTED ("!"). ***
//
// A step hook cannot move the program counter (the VM keeps it in a local),
// but the VM fetches the instruction only once the hook has returned. So the
// jump's own word is rewritten for that one execution: to an unconditional
// JUMP to the side the program would not take, when the outcome is known
// without a metamethod -- any conditional jump, loops included (a numeric for
// then skips its index update for that turn, a generic one its iterator call)
// -- or, when a metamethod decides it, to the negated comparison (EQ/LE/LT and
// their NOT forms, the JUMPXEQK* NOT bit), so the metamethod still runs and its
// answer is flipped. The word is put back at the very next step, before
// anything else looks at it, and when a probe it ran in ends.
struct Inversion
{
    Proto* proto = nullptr;
    int pc = -1;
    Instruction word = 0;
    Instruction aux = 0;
    bool hasAux = false;
};
std::optional<Inversion> gInversion;

void restoreInversion()
{
    if (!gInversion)
        return;
    const Inversion v = *gInversion;
    gInversion.reset();
    v.proto->code[v.pc] = v.word;
    if (v.hasAux)
        v.proto->code[v.pc + 1] = v.aux;
}

// Whether the jump at `index` now goes the other way. `predicted`: 1 it was
// going to jump, 0 to fall through, -1 a metamethod or a generator decides.
bool invertJump(Proto* p, int index, int predicted)
{
    restoreInversion();
    if (!p || index < 0 || index >= p->sizecode)
        return false;
    const JumpShape shape = jumpShape(p->code, index);
    if (!shape.conditional)
        return false;
    Inversion v;
    v.proto = p;
    v.pc = index;
    v.word = p->code[index];
    const int op = LUAU_INSN_OP(v.word);
    if (predicted >= 0)
    {
        const int to = predicted ? shape.fallthrough : shape.target;
        const int offset = to - (index + 1);
        if (offset < -32768 || offset > 32767)
            return false;
        p->code[index] = static_cast<Instruction>(LOP_JUMP) | (static_cast<Instruction>(static_cast<std::uint16_t>(offset)) << 16);
        gInversion = v;
        return true;
    }
    int twin = -1;
    switch (op)
    {
    case LOP_JUMPIFEQ: twin = LOP_JUMPIFNOTEQ; break;
    case LOP_JUMPIFNOTEQ: twin = LOP_JUMPIFEQ; break;
    case LOP_JUMPIFLE: twin = LOP_JUMPIFNOTLE; break;
    case LOP_JUMPIFNOTLE: twin = LOP_JUMPIFLE; break;
    case LOP_JUMPIFLT: twin = LOP_JUMPIFNOTLT; break;
    case LOP_JUMPIFNOTLT: twin = LOP_JUMPIFLT; break;
    case LOP_JUMPIF: twin = LOP_JUMPIFNOT; break;
    case LOP_JUMPIFNOT: twin = LOP_JUMPIF; break;
    default: break;
    }
    if (twin >= 0)
    {
        p->code[index] = (v.word & ~static_cast<Instruction>(0xff)) | static_cast<Instruction>(twin);
        gInversion = v;
        return true;
    }
    if ((op == LOP_JUMPXEQKNIL || op == LOP_JUMPXEQKB || op == LOP_JUMPXEQKN || op == LOP_JUMPXEQKS) && index + 1 < p->sizecode)
    {
        v.hasAux = true;
        v.aux = p->code[index + 1];
        p->code[index + 1] = v.aux ^ 0x80000000u;
        gInversion = v;
        return true;
    }
    // a generic for over a Lua iterator, CMPPROTO on a non-function: nothing
    // decides it ahead, and there is no negated form
    return false;
}

// *** THE JCC CALLBACK (symbolic.jcc(LX, limit, cb_nested_max,
// jcc_nested_max, vip_nested_max, cb)). ***
//
// Asked whenever the jcc handler is about to explore a symbolic jump's other
// side -- on the run, or on a path, as nesting allows -- as cb(context), with
// the jump on context.jcc. true (or nothing): as configured; false: not at
// all; {limit, cb_nested_max, jcc_nested_max, vip_nested_max}: with those, for
// that path and everything met on it (the nested maxima count the levels below
// the path, as symbolic.jcc's do: -1 none, 0 no limit). For
// the branch a check takes on the run -- an invalid key, say -- whose other
// side is the program: a callback that reads what was just C-symbolized
// (symbolic.csymlist) can explore that side deeper and longer than the rest.
int pushVipEvent(lua_State* L, Engine& e, const Engine::Capture& c, const std::unordered_set<const Proto*>& live);

Engine::JccDecision Engine::askJccCallback(lua_State* L, ThreadState& ts, Budget budget)
{
    JccDecision decision;
    decision.budget = budget;
    const Current& cur = ts.cur;
    if (!cur.valid || !cur.proto || L->ci - L->base_ci != cur.depth)
        return decision;
    const JumpShape shape = jumpShape(cur.proto->code, cur.pc);
    if (!shape.conditional)
        return decision;
    const int parentLevel = spec.active ? spec.jccLevel : 0;
    const int predicted = predictJump(L, cur.proto, cur.pc);
    const std::uint64_t jccSeq = cur.event && nodes[cur.event].live ? nodes[cur.event].seq : 0;
    // *** THE JCC CALLBACK IS HANDED THE JUMP'S WALK. *** (owner, 2026-10-14)
    // callback(context, instructions, register_history): what the jump's
    // C-symbolic walk reached, as symbolic.vip's callback has a write's, to
    // decide on precisely (concretizeMirrored recorded it).
    Capture walked;
    if (jccSeq)
        if (const auto found = eventWalks.find(jccSeq); found != eventWalks.end())
        {
            walked = std::move(found->second);
            eventWalks.erase(found);
        }
    const std::unordered_set<const Proto*> live = liveProtos(L);
    SymbolicCall call;
    call.callbackRef = jccCallbackRef;
    call.level = vmLevel;
    call.event = "jcc";
    call.pushArguments = [&](lua_State* state) { return pushVipEvent(state, *this, walked, live); };
    call.duringProbe = spec.active;
    // a jump on a callback probe's thread: its run's thread's session asks
    call.sessionThread = ts.home;
    call.decorate = [&](lua_State* state, int context) {
        lua_createtable(state, 0, 10);
        lua_pushinteger(state, cur.pc);
        lua_setfield(state, -2, "pc");
        lua_pushinteger(state, shape.target);
        lua_setfield(state, -2, "target");
        lua_pushinteger(state, shape.fallthrough);
        lua_setfield(state, -2, "fallthrough");
        if (predicted >= 0)
        {
            lua_pushboolean(state, predicted);
            lua_setfield(state, -2, "taken");
            // the side the handler would explore
            lua_pushstring(state, predicted ? "fallthrough" : "taken");
            lua_setfield(state, -2, "explore");
        }
        lua_pushnumber(state, static_cast<double>(jccSeq));
        lua_setfield(state, -2, "seq");
        lua_pushinteger(state, budget.limit);
        lua_setfield(state, -2, "limit");
        lua_pushinteger(state, nestOut(budget.cb));
        lua_setfield(state, -2, "cb_nested_max");
        lua_pushinteger(state, nestOut(budget.jcc));
        lua_setfield(state, -2, "jcc_nested_max");
        lua_pushinteger(state, nestOut(budget.vip));
        lua_setfield(state, -2, "vip_nested_max");
        // 0: a jump of the run; n: of a path n explorations deep
        lua_pushinteger(state, parentLevel);
        lua_setfield(state, -2, "level");
        lua_pushinteger(state, vmLevel);
        lua_setfield(state, -2, "vmlevel");
        lua_setfield(state, context, "jcc");
    };
    call.readResult = [&](lua_State* state) {
        if (lua_isboolean(state, -1) && !lua_toboolean(state, -1))
        {
            decision.explore = false;
            return;
        }
        if (lua_type(state, -1) == LUA_TSTRING && std::strcmp(lua_tostring(state, -1), "!") == 0)
        {
            decision.invert = true;
            return;
        }
        if (!lua_istable(state, -1))
            return; // true, nothing: as configured
        const int table = lua_gettop(state);
        const auto field = [&](int index, const char* name, int fallback) {
            lua_rawgeti(state, table, index);
            if (lua_isnil(state, -1))
            {
                lua_pop(state, 1);
                lua_getfield(state, table, name);
            }
            const int value = lua_isnumber(state, -1) ? static_cast<int>(lua_tointeger(state, -1)) : fallback;
            lua_pop(state, 1);
            return value;
        };
        // the maxima as the API reads them: -1 none, 0 no limit, n levels
        decision.budget.limit = std::max(0, field(1, "limit", budget.limit));
        decision.budget.cb = nestIn(field(2, "cb_nested_max", nestOut(budget.cb)));
        decision.budget.jcc = nestIn(field(3, "jcc_nested_max", nestOut(budget.jcc)));
        decision.budget.vip = nestIn(field(4, "vip_nested_max", nestOut(budget.vip)));
    };
    ++gCallbackOnPath;
    debuggerCallSymbolic(L, call);
    --gCallbackOnPath;
    return decision;
}

// Real mode (symbolic.vmexit): the instruction is a concrete event now. The
// history node recordHistory made for what it writes is emitted, with its
// inputs' history (a walk back may reach what ran before vmexit); an
// instruction that writes no register -- a store, a jump, a return -- gets an
// entry of its own with the registers it reads. Its writes are committed
// without a link (P.real), so nothing later reaches back into it.
void Engine::emitReal(lua_State* L, ThreadState& ts, Pending& P, Proto* p, const Instruction* pc, int depth)
{
    if (!P.valid)
        return;
    P.real = true;
    ++realInstructions;
    std::vector<SymId> made;
    const auto add = [&](SymId id) {
        if (id && nodes[id].live && std::find(made.begin(), made.end(), id) == made.end())
            made.push_back(id);
    };
    for (const WriteRec& w : P.histWrites)
        add(w.sym);
    add(P.histCall);
    if (made.empty())
    {
        const Instruction insn = *pc;
        const int op = LUAU_INSN_OP(insn);
        const int A = LUAU_INSN_A(insn);
        const int B = LUAU_INSN_B(insn);
        const int C = LUAU_INSN_C(insn);
        const std::uint32_t aux = pc + 1 < p->code + p->sizecode ? pc[1] : 0;
        histOps.clear();
        const auto reg = [&](int r) { histOps.push_back(histOperand(L, ts, r)); };
        const auto key = [&](std::uint32_t index) {
            histOps.push_back(index < static_cast<std::uint32_t>(p->sizek) ? valueOperand(&p->k[index]) : textOperand("?"));
        };
        switch (op)
        {
        case LOP_SETTABLE:
            reg(B);
            reg(C);
            reg(A);
            break;
        case LOP_SETTABLEKS:
            reg(B);
            key(aux);
            reg(A);
            break;
        case LOP_SETTABLEN:
        {
            reg(B);
            TValue index;
            setnvalue(&index, C + 1);
            histOps.push_back(valueOperand(&index));
            reg(A);
            break;
        }
        case LOP_SETGLOBAL:
            key(aux);
            reg(A);
            break;
        case LOP_SETUPVAL:
            histOps.push_back(textOperand("U" + std::to_string(B + 1)));
            reg(A);
            break;
        case LOP_RETURN:
        {
            const int count = B > 0 ? B - 1 : static_cast<int>(L->top - (L->base + A));
            for (int r = 0; r < std::min(std::max(count, 0), 250); ++r)
                reg(A + r);
            break;
        }
        case LOP_JUMPIF: case LOP_JUMPIFNOT: case LOP_JUMPXEQKNIL: case LOP_JUMPXEQKB:
            reg(A);
            break;
        case LOP_JUMPXEQKN: case LOP_JUMPXEQKS:
            reg(A);
            key(LUAU_INSN_AUX_KV(aux));
            break;
        case LOP_JUMPIFEQ: case LOP_JUMPIFLE: case LOP_JUMPIFLT:
        case LOP_JUMPIFNOTEQ: case LOP_JUMPIFNOTLE: case LOP_JUMPIFNOTLT:
            reg(A);
            reg(static_cast<int>(aux));
            break;
        case LOP_FORNPREP:
            reg(A);
            reg(A + 1);
            reg(A + 2);
            break;
        default:
            break;
        }
        std::string label = opcodeName(op);
        for (char& c : label)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        made.push_back(newHistoryNode(L, ts, label.c_str()));
    }
    const std::uint64_t frame = frameAt(ts, depth);
    for (const SymId id : made)
    {
        Node& n = nodes[id];
        n.flags |= kReal;
        // The register it writes, at the index the commit will give it.
        std::ptrdiff_t slot = -1;
        for (const WriteRec& w : P.histWrites)
            if (w.sym == id)
            {
                slot = w.slot;
                break;
            }
        if (slot < 0 && id == P.histCall && P.call)
            slot = P.funcSlot;
        const std::ptrdiff_t r = slot - ts.cur.baseOff;
        if (slot >= 0 && n.dest < 0 && r >= 0 && r < 256)
        {
            const bool known = static_cast<std::size_t>(slot) < ts.stack.size();
            const Shadow* sh = known ? &ts.stack[slot] : nullptr;
            n.dest = static_cast<std::int16_t>(r);
            n.destVersion = sh && sh->frame == frame && frame && sh->version >= 0 ? sh->version + 1 : 0;
            n.destFrame = frame;
        }
        concretize(id);
    }
}

// The builtins that read or write storage. A read is the call, naming the
// slots it read after its callee: rawget[T3[12][0]], buffer.readu16[B4[0][1],
// B4[8][0]]. A write is an entry of each slot it writes, made at the call, so
// its instruction is the call's: T3[12]: load(value); a slot table.insert,
// table.remove or table.move shifts or copies into: load(T3[11][2]); one
// table.remove or table.clear empties: load(nil); B4[96]: load(bitwidth,
// value), fill(bitwidth, value), copy(bitwidth, source, the slots it read).
// The key or offset names the slot; it is not an input. A call that would
// raise (out of bounds, a wrong type) writes nothing. table.sort's writes are
// made once it returns -- only then is the order known -- and carry its call.
// None of this changes what the call itself is: the call rule decides that.
void Engine::objectCall(lua_State* L, ThreadState& ts, Pending& P, const TValue* calleeValue, int firstArg)
{
    if (!ttisfunction(calleeValue) || !clvalue(calleeValue)->isC || P.nargs < 1)
        return;
    const Closure* callee = clvalue(calleeValue);
    const StkId base = L->base;
    const auto arg = [&](int i) -> const TValue* { return i < P.nargs ? base + firstArg + i : nullptr; };
    const auto given = [&](int i) { return arg(i) && !ttisnil(arg(i)); };
    // luaL_checkinteger: a number or a numeric string, truncated
    const auto integer = [&](int i, std::int64_t& out) {
        const TValue* v = arg(i);
        double d = 0;
        if (v && ttisnumber(v))
            d = nvalue(v);
        else if (!v || !ttisstring(v) || !luaO_str2d(svalue(v), &d))
            return false;
        if (!(d > -2147483648.0 && d < 2147483648.0))
            return false;
        out = static_cast<std::int64_t>(d);
        return true;
    };
    const auto numeric = [&](int i) {
        const TValue* v = arg(i);
        double d = 0;
        return v && (ttisnumber(v) || (ttisstring(v) && luaO_str2d(svalue(v), &d)));
    };
    const auto number = [](double n) {
        TValue v;
        setnvalue(&v, n);
        return v;
    };
    std::vector<Operand>& ops = histOps;
    // A write's entry, made with the call's own operands set aside.
    const auto entry = [&](const char* label, std::vector<Operand> inputs) {
        std::vector<Operand> call = std::move(ops);
        ops = std::move(inputs);
        const SymId node = newHistoryNode(L, ts, label);
        ops = std::move(call);
        return node;
    };
    const Builtin kind = builtinOf(callee);
    const TValue* object = arg(0);
    if (!object)
        return;
    if (ttistable(object))
    {
        LuaTable* t = hvalue(object);
        // dst[to + i] = src[from + i]: every slot read first, then written
        const auto copySlots = [&](const TValue* src, std::int64_t from, const TValue* dst, std::int64_t to, std::int64_t count) {
            count = std::min<std::int64_t>(count, 4096);
            std::vector<std::pair<SymId, TValue>> made;
            for (std::int64_t i = 0; i < count; ++i)
            {
                const TValue key = number(static_cast<double>(from + i));
                const TValue* current = luaH_get(hvalue(src), &key);
                made.emplace_back(entry("load", {slotOperand(src, &key, current)}), *current);
            }
            for (std::int64_t i = 0; i < count; ++i)
            {
                const TValue key = number(static_cast<double>(to + i));
                const auto& [node, value] = made[static_cast<std::size_t>(i)];
                objectWrite(dst, &key, node, 0, &value);
            }
        };
        const auto empty = [&](const TValue* key) {
            TValue nil;
            setnilvalue(&nil);
            objectWrite(object, key, entry("load", {valueOperand(&nil)}), 0, &nil);
        };
        switch (kind)
        {
        case Builtin::Rawget:
            if (arg(1))
                ops.push_back(slotOperand(object, arg(1), luaH_get(t, arg(1))));
            return;
        case Builtin::Rawset:
            if (arg(1) && arg(2))
                objectWrite(object, arg(1), entry("load", {histOperand(L, ts, firstArg + 2)}), 0, arg(2));
            return;
        case Builtin::Insert:
        {
            const std::int64_t n = luaH_getn(t);
            if (P.nargs == 2)
            {
                const TValue key = number(static_cast<double>(n + 1));
                objectWrite(object, &key, entry("load", {histOperand(L, ts, firstArg + 1)}), 0, arg(1));
            }
            else if (P.nargs == 3)
            {
                // the slots from pos up move up one
                std::int64_t pos = 0;
                if (!integer(1, pos))
                    return;
                if (1 <= pos && pos <= n)
                    copySlots(object, pos, object, pos + 1, n - pos + 1);
                const TValue key = number(static_cast<double>(pos));
                objectWrite(object, &key, entry("load", {histOperand(L, ts, firstArg + 2)}), 0, arg(2));
            }
            return;
        }
        case Builtin::Remove:
        {
            // the value taken out is what the call read; the slots above move
            // down one and the last becomes nil
            const std::int64_t n = luaH_getn(t);
            std::int64_t pos = n;
            if (given(1) && !integer(1, pos))
                return;
            if (pos < 1 || pos > n)
                return;
            const TValue at = number(static_cast<double>(pos));
            ops.push_back(slotOperand(object, &at, luaH_get(t, &at)));
            copySlots(object, pos + 1, object, pos, n - pos);
            const TValue last = number(static_cast<double>(n));
            empty(&last);
            return;
        }
        case Builtin::Move:
        {
            // a2[t + i] = a1[f + i]
            std::int64_t f = 0, e = 0, to = 0;
            if (!integer(1, f) || !integer(2, e) || !integer(3, to))
                return;
            const TValue* dst = given(4) ? arg(4) : object;
            if (!ttistable(dst) || e < f)
                return;
            copySlots(object, f, dst, to, e - f + 1);
            return;
        }
        case Builtin::Clear:
        {
            // every slot it holds becomes nil
            std::vector<TValue> keys;
            for (int i = 0; i < t->sizearray && keys.size() < 4096; ++i)
                if (!ttisnil(&t->array[i]))
                    keys.push_back(number(static_cast<double>(i + 1)));
            for (int i = 0; i < sizenode(t) && keys.size() < 4096; ++i)
            {
                const LuaNode* n = gnode(t, i);
                if (ttisnil(gval(n)))
                    continue;
                TValue key;
                getnodekey(L, &key, n);
                keys.push_back(key);
            }
            for (const TValue& key : keys)
                empty(&key);
            return;
        }
        case Builtin::Sort:
        {
            // the order is known when it returns: the slots as they are now
            const std::int64_t n = std::min<std::int64_t>(luaH_getn(t), 4096);
            P.sortTable = t;
            P.sortArg = (base - L->stack) + firstArg;
            for (std::int64_t i = 1; i <= n; ++i)
            {
                const TValue key = number(static_cast<double>(i));
                const TValue* current = luaH_get(t, &key);
                P.sortReads.push_back(slotOperand(object, &key, current));
                P.sortValues.push_back(*current);
            }
            return;
        }
        default:
            return;
        }
    }

    if (!ttisbuffer(object))
        return;
    const std::int64_t length = static_cast<std::int64_t>(bufvalue(object)->len);
    const auto access = bufferOps.find(callee->c.f);
    if (kind == Builtin::BufferCopy)
    {
        // copy(target, offset, source, sourceOffset?, count?)
        const TValue* source = arg(2);
        std::int64_t to = 0, from = 0;
        if (!source || !ttisbuffer(source) || !integer(1, to) || (given(3) && !integer(3, from)))
            return;
        const std::int64_t sourceLength = static_cast<std::int64_t>(bufvalue(source)->len);
        std::int64_t count = sourceLength - from;
        if (given(4) && !integer(4, count))
            return;
        if (count <= 0 || to < 0 || from < 0 || to + count > length || from + count > sourceLength)
            return;
        std::vector<Operand> inputs;
        const TValue width = number(static_cast<double>(count * 8));
        inputs.push_back(valueOperand(&width));
        inputs.push_back(histOperand(L, ts, firstArg + 2));
        bufferRead(L, source, static_cast<std::uint64_t>(from) * 8, static_cast<std::uint64_t>(count) * 8, inputs);
        bufferWrite(L, object, static_cast<std::uint64_t>(to) * 8, static_cast<std::uint64_t>(count) * 8, entry("copy", std::move(inputs)));
        return;
    }
    if (kind == Builtin::BufferWrite && access == bufferOps.end())
    {
        // fill(b, offset, value, count?)
        std::int64_t offset = 0;
        if (!integer(1, offset) || !numeric(2))
            return;
        std::int64_t count = length - offset;
        if (given(3) && !integer(3, count))
            return;
        if (offset < 0 || count <= 0 || offset + count > length)
            return;
        const TValue width = number(static_cast<double>(count * 8));
        bufferWrite(L, object, static_cast<std::uint64_t>(offset) * 8, static_cast<std::uint64_t>(count) * 8,
            entry("fill", {valueOperand(&width), histOperand(L, ts, firstArg + 2)}));
        return;
    }
    if (access == bufferOps.end())
        return;
    const std::string& name = access->second;
    const bool write = name.rfind("write", 0) == 0;
    const std::string type = name.substr(write ? 5 : 4);
    std::int64_t offset = 0;
    if (!integer(1, offset) || offset < 0)
        return;
    std::uint64_t first = 0, bits = 0;
    Operand width, value;
    if (type == "bits")
    {
        // (bitOffset, bitCount[, value]): the slot is the bit, the width the
        // count's register
        std::int64_t count = 0;
        if (!integer(2, count) || count < 0 || count > 32 || offset + count > length * 8)
            return;
        first = static_cast<std::uint64_t>(offset);
        bits = static_cast<std::uint64_t>(count);
        if (write)
        {
            if (!numeric(3))
                return;
            width = histOperand(L, ts, firstArg + 2);
            value = histOperand(L, ts, firstArg + 3);
        }
    }
    else
    {
        std::int64_t count = 0;
        if (type == "string")
        {
            if (write)
            {
                const TValue* text = arg(2);
                if (!text || !ttisstring(text))
                    return;
                count = static_cast<std::int64_t>(tsvalue(text)->len);
                if (given(3) && !integer(3, count))
                    return;
                if (count < 0 || count > static_cast<std::int64_t>(tsvalue(text)->len))
                    return;
                value = histOperand(L, ts, firstArg + 2);
            }
            else if (!integer(2, count) || count < 0)
            {
                return;
            }
        }
        else
        {
            count = type == "u8" || type == "i8" ? 1
                  : type == "u16" || type == "i16" ? 2
                  : type == "u32" || type == "i32" || type == "f32" ? 4
                  : type == "f64" || type == "integer" ? 8
                                                       : 0;
            if (!count)
                return;
            if (write)
            {
                if (!numeric(2))
                    return;
                value = histOperand(L, ts, firstArg + 2);
            }
        }
        if (offset + count > length)
            return;
        first = static_cast<std::uint64_t>(offset) * 8;
        bits = static_cast<std::uint64_t>(count) * 8;
        const TValue size = number(static_cast<double>(bits));
        width = valueOperand(&size);
    }
    if (write)
        bufferWrite(L, object, first, bits, entry("load", {width, value}));
    else
        bufferRead(L, object, first, bits, ops);
}

// symbolic.history(register): the register's history and everything it
// reaches.
std::string Engine::historyText(lua_State* L, ThreadState& ts, int reg, int limit)
{
    const std::ptrdiff_t slot = ts.cur.baseOff + reg;
    SymId start = slotSym(ts, L, slot);
    if (!start)
        start = slotHist(ts, L, slot);
    if (!start)
        return "R" + std::to_string(reg) + ": no history (no tracked instruction wrote it since the engine was enabled)";
    return historyWalk({start}, frameAt(ts, ts.cur.depth), limit);
}

// symbolic.history(table [, key]) or (buffer [, bit]): each slot of the object
// with a history (or the one asked for) and everything it reaches.
std::string Engine::objectHistoryText(lua_State* L, ThreadState& ts, const TValue* object, const TValue* key, int limit)
{
    std::vector<SymId> starts;
    if (ttistable(object))
    {
        const void* t = hvalue(object);
        HeapKey wanted;
        const bool one = key != nullptr;
        if (one && !makeKey(t, key, wanted))
            return "no such slot";
        std::vector<std::pair<std::uint64_t, SymId>> byOrder;
        for (const auto& [k, w] : slotWrites)
            if (k.obj == t && (!one || k == wanted) && w.node && nodes[w.node].live)
                byOrder.emplace_back(w.order, w.node);
        std::sort(byOrder.begin(), byOrder.end());
        for (const auto& [order, id] : byOrder)
            starts.push_back(id);
    }
    else if (ttisbuffer(object))
    {
        const double bit = key && ttisnumber(key) ? nvalue(key) : -1;
        if (const BufferHist* h = bufferHistFor(L, object, false))
            for (const auto& [first, run] : h->runs)
                if ((bit < 0 || (static_cast<double>(first) <= bit && bit < static_cast<double>(run.end)))
                    && std::find(starts.begin(), starts.end(), run.node) == starts.end())
                    starts.push_back(run.node);
    }
    if (starts.empty())
        return std::string(ttisbuffer(object) ? "this buffer" : "this table")
            + ": no history (no tracked write since the engine was enabled)";
    return historyWalk(starts, ts.cur.valid ? frameAt(ts, ts.cur.depth) : 0, limit);
}

// *** symbolic.history: the walk C-sym would take, written out. *** One line
// per register (R3), table slot (T3[13]) or buffer slot (B4[96]) it reaches,
// each write as operation(inputs)[index]{references}: an input names the
// exact state it read (R5[2], T3[13][0]); {n} counts the later entries that
// read this one -- what holds it as a current state is not counted; *
// marks a T-sym, ! an entry already C-symbolized, where a walk stops now.
std::string Engine::historyWalk(const std::vector<SymId>& starts, std::uint64_t startFrame, int limit)
{
    struct Item
    {
        Kind kind = Kind::History;
        std::string label;
        int dest = -1;
        int version = -1;
        std::uint64_t frame = 0;
        // the frame its input registers were read in
        std::uint64_t opFrame = 0;
        bool emitted = false;
        bool voided = false;
        SymId id = 0; // in memory: its references are shown
        std::uint32_t object = 0;
        std::string slot;
        int slotVersion = -1;
        std::vector<std::string> texts;
        std::vector<std::uint64_t> links;
        std::vector<std::pair<int, int>> regs;
        std::vector<std::uint8_t> roles;
    };
    std::unordered_map<std::uint64_t, Item> items;
    std::vector<std::uint64_t> found;
    struct Next
    {
        SymId id;
        std::uint64_t seq;
        std::uint64_t stored; // where it is on disk, if it is
    };
    std::deque<Next> queue;
    for (const SymId start : starts)
        if (start && nodes[start].live)
            queue.push_back({start, nodes[start].seq, 0});
    while (!queue.empty() && static_cast<int>(found.size()) < limit)
    {
        const Next next = queue.front();
        queue.pop_front();
        const std::uint64_t at = next.seq;
        if (!at || items.count(at))
            continue;
        Item item;
        // in memory, not yet C-symbolized -- or used up by a walk that a poison
        // kept from the output (shown with its links while they last: until
        // the level's callback has seen the walk)
        SymId id = next.id;
        if (!id && !voidedBySeq.empty())
            if (const auto v = voidedBySeq.find(at); v != voidedBySeq.end())
                id = v->second;
        if (id && nodes[id].live && nodes[id].seq == at && (!nodes[id].concrete || (nodes[id].flags & kVoided)))
        {
            const Node& n = nodes[id];
            item.id = id;
            item.voided = (n.flags & kVoided) != 0;
            item.kind = n.kind;
            item.label = n.label;
            item.dest = n.dest;
            item.version = n.destVersion;
            item.frame = n.destFrame;
            item.opFrame = n.frame;
            item.object = n.object;
            item.slot = n.object ? slotText(n) : std::string();
            item.slotVersion = n.objectVersion;
            for (const Operand& o : n.operands)
            {
                const SymId from = o.sym ? o.sym : o.hist;
                std::string text = o.text;
                if (o.lazy && (!o.hist || o.role == 1))
                    text = renderOperandValue(&o.value);
                if (o.role == 1 && o.object)
                    text = objectName(o.object) + "[" + text + "]";
                std::uint64_t link = from && nodes[from].live ? nodes[from].seq : 0;
                if (link)
                {
                    queue.push_back({from, link, 0});
                }
                else if (o.spilled)
                {
                    link = o.spilledSeq;
                    queue.push_back({0, o.spilledSeq, o.spilled});
                }
                item.texts.push_back(std::move(text));
                item.links.push_back(link);
                item.regs.emplace_back(o.role == 1 ? -1 : o.reg, o.version);
                item.roles.push_back(o.role);
            }
        }
        else if (const std::size_t index = output.find(at); index != EntryLog::npos)
        {
            // Already C-symbolized: where a C-sym walk stops now.
            const EntryPtr held = output.at(index);
            const Entry& en = *held;
            item.emitted = true;
            item.kind = en.kind;
            item.label = en.label;
            item.dest = en.dest;
            item.version = en.destVersion;
            item.frame = en.destFrame;
            item.opFrame = en.frame;
            item.object = en.object;
            item.slot = en.slot;
            item.slotVersion = en.objectVersion;
            for (std::size_t i = 0; i < en.operands.size(); ++i)
            {
                const bool known = i < en.hist.size();
                const std::uint64_t link = en.operands[i].first ? en.operands[i].first : (known ? en.hist[i].seq : 0);
                item.texts.push_back(en.operands[i].second);
                item.links.push_back(link);
                item.regs.emplace_back(known ? en.hist[i].reg : -1, known ? en.hist[i].version : -1);
                item.roles.push_back(known ? en.hist[i].role : 0);
                if (link)
                    queue.push_back({0, link, 0});
            }
        }
        else if (Spilled record; next.stored && loadSpilled(next.stored, record))
        {
            // on disk, loaded back with its segment
            item.emitted = record.concrete || store.emitted.count(next.stored);
            item.kind = static_cast<Kind>(record.kind);
            item.label = record.label;
            item.dest = record.dest;
            item.version = record.destVersion;
            item.frame = record.destFrame;
            item.opFrame = record.frame;
            item.object = record.object;
            item.slot = record.slot;
            item.slotVersion = record.objectVersion;
            for (const SpilledOperand& o : record.operands)
            {
                item.texts.push_back(o.text);
                item.links.push_back(o.linkSeq);
                item.regs.emplace_back(o.reg, o.version);
                item.roles.push_back(o.role);
                if (o.link)
                {
                    queue.push_back({0, o.linkSeq, o.link});
                }
                else if (o.linkPinned)
                {
                    const auto inMemory = store.pinned.find(o.linkSeq);
                    if (inMemory != store.pinned.end() && nodes[inMemory->second].live)
                        queue.push_back({inMemory->second, o.linkSeq, 0});
                    else if (const auto onDisk = store.pinnedStored.find(o.linkSeq); onDisk != store.pinnedStored.end())
                        queue.push_back({0, o.linkSeq, onDisk->second});
                }
            }
        }
        else
        {
            continue; // gone: shown by its seq where it is read
        }
        items.emplace(at, std::move(item));
        found.push_back(at);
    }

    std::unordered_map<SymId, int> roots;
    for (const auto& [at, item] : items)
        if (item.id)
            roots.emplace(item.id, 0);
    countRootRefs(roots);

    // R3: register 3. A register of an activation other than the one the walk
    // started in also says which: R3/17.
    const auto regName = [&](int r, std::uint64_t frame) {
        std::string text = "R" + std::to_string(r);
        if (frame && frame != startFrame)
            text += "/" + std::to_string(frame);
        return text;
    };
    const auto slotName = [&](std::uint32_t object, const std::string& slot) { return objectName(object) + "[" + slot + "]"; };
    const auto argument = [&](const Item& item, std::size_t i) -> std::string {
        const int version = item.regs[i].second;
        // a table or buffer slot read: T3[13] at the index of its write
        if (item.roles[i] == 1)
            return item.texts[i] + (version >= 0 ? "[" + std::to_string(version) + "]" : std::string());
        if (const std::uint64_t link = item.links[i])
        {
            const auto it = items.find(link);
            if (it != items.end() && it->second.dest >= 0)
                return regName(it->second.dest, it->second.frame) + "[" + std::to_string(it->second.version) + "]";
            if (it != items.end() && it->second.object)
                return slotName(it->second.object, it->second.slot) + "[" + std::to_string(it->second.slotVersion) + "]";
            if (item.regs[i].first >= 0 && version >= 0)
                return regName(item.regs[i].first, item.opFrame) + "[" + std::to_string(version) + "]";
            return "#" + std::to_string(link);
        }
        if (!item.texts[i].empty())
            return item.texts[i];
        return item.regs[i].first >= 0 ? regName(item.regs[i].first, item.opFrame) : std::string("?");
    };
    const auto joined = [](const std::vector<std::string>& parts) {
        std::string out;
        for (const std::string& part : parts)
            out += (out.empty() ? "" : ", ") + part;
        return out;
    };
    const auto isObjectLine = [](const Item& item) { return item.dest < 0 && item.object != 0; };
    const auto write = [&](const Item& item) {
        std::string op;
        const bool history = item.kind == Kind::History;
        if (isObjectLine(item) && !history && !item.texts.empty())
        {
            // a T-sym store into the slot: the value it stored
            op = "load(" + argument(item, item.texts.size() - 1) + ")";
        }
        else
        {
            // a call names the slots it read after its callee, an index read
            // is load(T3[13][2]); anything else lists them as inputs
            const bool reader = history && (item.label == "call" || item.label == "index");
            std::vector<std::string> args;
            std::vector<std::string> reads;
            for (std::size_t i = 0; i < item.texts.size(); ++i)
            {
                if (reader && item.roles[i] == 1)
                    reads.push_back(argument(item, i));
                else if (i == 0 && history && item.label == "call" && !item.texts[0].empty())
                    args.push_back(item.texts[0]);
                else
                    args.push_back(argument(item, i));
            }
            if (history && item.label == "call" && !reads.empty() && !args.empty())
                args[0] += "[" + joined(reads) + "]";
            if (history && item.label == "index")
                op = "load(" + (!reads.empty() ? joined(reads) : args.size() >= 2 ? args[0] + "[" + args[1] + "]" : joined(args)) + ")";
            else if (history)
                op = item.label + "(" + joined(args) + ")";
            else
                op = std::string(kindName(item.kind)) + (item.label.empty() ? "" : " " + item.label) + "(" + joined(args) + ")";
        }
        const int version = isObjectLine(item) ? item.slotVersion : item.version;
        std::string text = op + "[" + (version >= 0 ? std::to_string(version) : std::string("?")) + "]";
        if (item.id)
        {
            const Node& n = nodes[item.id];
            const auto root = roots.find(item.id);
            const int held = root != roots.end() ? root->second : 0;
            text += n.refs == 255 ? std::string("{255+}") : "{" + std::to_string(std::max(0, static_cast<int>(n.refs) - held)) + "}";
        }
        if (!history)
            text += "*";
        if (item.emitted)
            text += "!";
        if (item.voided)
            text += "~";
        return text;
    };

    // One line per register and per table or buffer slot: its writes in
    // index order.
    using LineKey = std::tuple<int, std::uint64_t, std::uint32_t, std::string>;
    std::vector<std::pair<LineKey, std::vector<const Item*>>> lines;
    std::map<LineKey, std::size_t> lineOf;
    for (const std::uint64_t at : found)
    {
        const Item& item = items.at(at);
        const LineKey key = isObjectLine(item) ? LineKey{-1, 0, item.object, item.slot} : LineKey{item.dest, item.frame, 0, std::string()};
        auto it = lineOf.find(key);
        if (it == lineOf.end())
        {
            it = lineOf.emplace(key, lines.size()).first;
            lines.push_back({key, {}});
        }
        lines[it->second].second.push_back(&item);
    }
    std::string out;
    for (auto& [key, writes] : lines)
    {
        std::stable_sort(writes.begin(), writes.end(), [&](const Item* a, const Item* b) {
            return (isObjectLine(*a) ? a->slotVersion : a->version) < (isObjectLine(*b) ? b->slotVersion : b->version);
        });
        const auto& [dest, frame, object, slot] = key;
        out += (object ? slotName(object, slot) : dest >= 0 ? regName(dest, frame) : std::string("?")) + ": ";
        for (std::size_t i = 0; i < writes.size(); ++i)
            out += (i ? "->" : "") + write(*writes[i]);
        out += "\n";
    }
    if (!queue.empty())
        out += "... (" + std::to_string(limit) + " entries shown; pass a larger limit for more)\n";
    return out;
}

// *** EVERY REGISTER WRITE HAS A HISTORY, NOT ONLY THE T-SYM ONES. ***
//
// After the T-sym handler has run for an instruction, each register it writes
// that no T-sym covers gets a history node: the operation, its inputs linked to
// the exact states (R5[2]) of the registers it read. A T-sym write is its own
// history. C-sym walks these links past every concrete operand back to where
// the values began -- a constant, a global, a new table, a call with no inputs
// -- so an emitted slice has no gaps, and every entry in it is the instruction
// that did the work, with its level, function and scope. T-sym still decides
// what is an event; it no longer decides what an event's history contains.
void Engine::recordHistory(lua_State* L, ThreadState& ts, Pending& P, Closure* cl, Proto* p, const Instruction* pc)
{
    if (!P.valid)
        return;
    const Instruction insn = *pc;
    const int op = LUAU_INSN_OP(insn);
    const int A = LUAU_INSN_A(insn);
    const int B = LUAU_INSN_B(insn);
    const int C = LUAU_INSN_C(insn);
    const int D = LUAU_INSN_D(insn);
    const std::uint32_t aux = pc + 1 < p->code + p->sizecode ? pc[1] : 0;
    const std::ptrdiff_t baseOff = ts.cur.baseOff;
    const StkId base = L->base;

    std::vector<Operand>& ops = histOps;
    ops.clear();
    std::vector<std::pair<int, int>>& dests = histDests; // (register, which result)
    dests.clear();
    const char* label = nullptr;
    const auto reg = [&](int r) { ops.push_back(histOperand(L, ts, r)); };
    const auto konst = [&](const TValue* v) { ops.push_back(valueOperand(v)); };
    const auto k = [&](int index) { konst(index >= 0 && index < p->sizek ? &p->k[index] : nullptr); };
    const auto covered = [&](int r) {
        const std::ptrdiff_t slot = baseOff + r;
        for (const WriteRec& w : P.writes)
            if (w.slot == slot && w.sym)
                return true;
        return false;
    };

    switch (op)
    {
    case LOP_LOADNIL:
    {
        TValue v;
        setnilvalue(&v);
        konst(&v);
        label = "load";
        dests.push_back({A, 0});
        break;
    }
    case LOP_LOADB:
    {
        TValue v;
        setbvalue(&v, B != 0);
        konst(&v);
        label = "load";
        dests.push_back({A, 0});
        break;
    }
    case LOP_LOADN:
    {
        TValue v;
        setnvalue(&v, D);
        konst(&v);
        label = "load";
        dests.push_back({A, 0});
        break;
    }
    case LOP_LOADK:
        k(D);
        label = "load";
        dests.push_back({A, 0});
        break;
    case LOP_LOADKX:
        k(static_cast<int>(aux));
        label = "load";
        dests.push_back({A, 0});
        break;
    case LOP_MOVE:
        reg(B);
        label = "load";
        dests.push_back({A, 0});
        break;
    case LOP_GETGLOBAL:
        if (static_cast<int>(aux) < p->sizek && ttisstring(&p->k[aux]))
        {
            // the global's slot in the environment, at the write its value
            // came from (env#1["x"][2]); one no tracked code wrote is just
            // the global
            TValue env;
            sethvalue(L, &env, cl->env);
            const TValue* name = &p->k[aux];
            const TValue* current = luaH_get(cl->env, name);
            if (slotWrite(&env, name, current))
            {
                labelEnvironment(&env);
                ops.push_back(slotOperand(&env, name, current));
            }
            else
            {
                ops.push_back(textOperand(std::string("global ") + getstr(tsvalue(name))));
            }
        }
        label = "load";
        dests.push_back({A, 0});
        break;
    case LOP_GETIMPORT:
    {
        std::string path;
        const int count = static_cast<int>(aux >> 30);
        for (int i = 0; i < count; ++i)
        {
            const int index = static_cast<int>((aux >> (20 - 10 * i)) & 1023);
            if (index < p->sizek && ttisstring(&p->k[index]))
                path += (i ? "." : "") + std::string(getstr(tsvalue(&p->k[index])));
        }
        ops.push_back(textOperand("global " + path));
        label = "load";
        dests.push_back({A, 0});
        break;
    }
    case LOP_GETUPVAL:
        ops.push_back(upvalueOperand(L, ts, cl, B));
        label = "load";
        dests.push_back({A, 0});
        break;
    case LOP_SETUPVAL:
    {
        if (B >= cl->nupvalues)
            return;
        TValue* ur = &cl->l.uprefs[B];
        if (!ttisupval(ur))
            return;
        UpVal* uv = upvalue(ur);
        reg(A);
        const SymId node = newHistoryNode(L, ts, "load");
        if (uv->v != &uv->u.value)
        {
            // An open upvalue is a register of the frame that owns it.
            if (uv->v >= L->stack && uv->v < L->stack + L->stacksize)
            {
                const std::ptrdiff_t slot = uv->v - L->stack;
                bool tsym = false;
                for (const WriteRec& w : P.writes)
                    tsym = tsym || (w.slot == slot && w.sym);
                if (!tsym)
                    P.histWrites.push_back({slot, node, 0});
            }
            else
            {
                ThreadState* ots = nullptr;
                if (lua_State* owner = stackOwner(L, uv->v, ots))
                {
                    const std::ptrdiff_t slot = uv->v - owner->stack;
                    bool tsym = false;
                    for (const auto& [thread, w] : P.foreignWrites)
                        tsym = tsym || (thread == owner && w.slot == slot && w.sym);
                    if (!tsym)
                        P.foreignHistWrites.push_back({owner, {slot, node, 0}});
                }
            }
        }
        else
        {
            closedWith(uv, node, 0, base + A);
        }
        return;
    }
    case LOP_GETTABLE:
    case LOP_GETTABLEKS:
    case LOP_GETUDATAKS:
    case LOP_GETTABLEN:
    {
        // load(T1[12][3]): the table and key registers, and the write the
        // value came from at its index in that slot's history
        TValue number;
        const TValue* key = nullptr;
        reg(B);
        if (op == LOP_GETTABLE)
        {
            reg(C);
            key = base + C;
        }
        else if (op == LOP_GETTABLEN)
        {
            setnvalue(&number, C + 1);
            konst(&number);
            key = &number;
        }
        else
        {
            const int index = static_cast<int>(op == LOP_GETUDATAKS ? LUAU_INSN_AUX_KV16(aux) : aux);
            k(index);
            key = index < p->sizek ? &p->k[index] : nullptr;
        }
        if (key && ttistable(base + B) && isCode(L, ts, base + B))
        {
            // a read of the VM's code is a constant: load(value), with no
            // inputs, so a walk ends there rather than in the operand decoding
            ops.clear();
            konst(luaH_get(hvalue(base + B), key));
            label = "load";
            dests.push_back({A, 0});
            break;
        }
        if (key && ttistable(base + B))
            ops.push_back(slotOperand(base + B, key, luaH_get(hvalue(base + B), key)));
        label = "index";
        dests.push_back({A, 0});
        break;
    }
    case LOP_SETTABLE:
    case LOP_SETTABLEKS:
    case LOP_SETUDATAKS:
    case LOP_SETTABLEN:
    case LOP_SETGLOBAL:
    {
        // the slot's history: load(value) at its next index, T3[13]:
        // load(R4[1]); the key names the slot, it is not an input
        TValue table;
        TValue number;
        const TValue* key = nullptr;
        if (op == LOP_SETGLOBAL)
        {
            sethvalue(L, &table, cl->env);
            key = static_cast<int>(aux) < p->sizek ? &p->k[aux] : nullptr;
            labelEnvironment(&table);
        }
        else
        {
            table = base[B];
            if (op == LOP_SETTABLE)
            {
                key = base + C;
            }
            else if (op == LOP_SETTABLEN)
            {
                setnvalue(&number, C + 1);
                key = &number;
            }
            else
            {
                const int index = static_cast<int>(op == LOP_SETUDATAKS ? LUAU_INSN_AUX_KV16(aux) : aux);
                key = index < p->sizek ? &p->k[index] : nullptr;
            }
        }
        if (!key || !ttistable(&table))
            return;
        reg(A);
        // A store the T-sym handler made a node for (a vwrite, a virtual
        // store) is that entry; otherwise a history node is.
        const SymId made = ts.cur.event && nodes[ts.cur.event].live && nodes[ts.cur.event].seq > instructionSeq ? ts.cur.event : 0;
        const SymId node = made ? made : newHistoryNode(L, ts, "load");
        objectWrite(&table, key, node, 0, base + A);
        return;
    }
    case LOP_SETLIST:
    {
        if (!ttistable(base + A))
            return;
        const int count = C > 0 ? C - 1 : static_cast<int>(L->top - (base + B));
        for (int i = 0; i < std::max(0, std::min(count, 4096)); ++i)
        {
            ops.clear();
            TValue key;
            setnvalue(&key, static_cast<double>(aux) + i);
            reg(B + i);
            const SymId node = newHistoryNode(L, ts, "load");
            objectWrite(base + A, &key, node, 0, base + B + i);
        }
        return;
    }
    case LOP_NEWCLOSURE:
    case LOP_DUPCLOSURE:
    {
        // Its inputs are what it captures; a value captured by value keeps
        // that register's history as an upvalue of the new closure.
        int index = 0;
        for (const Instruction* c = pc + 1; c < p->code + p->sizecode && LUAU_INSN_OP(*c) == LOP_CAPTURE; ++c, ++index)
        {
            const int type = LUAU_INSN_A(*c);
            const int source = LUAU_INSN_B(*c);
            if (type == LCT_VAL || type == LCT_REF)
            {
                reg(source);
                if (type == LCT_VAL)
                    P.captureHists.emplace_back(index, ops.back().hist, ops.back().histPart);
            }
            else if (type == LCT_UPVAL)
            {
                ops.push_back(upvalueOperand(L, ts, cl, source));
            }
        }
        label = "closure";
        dests.push_back({A, 0});
        break;
    }
    case LOP_NAMECALL:
    case LOP_NAMECALLUDATA:
    case LOP_CALL:
    case LOP_CALLFB:
    {
        if (!P.call)
            return;
        // call(callee, R1[2], R2[0], ...): the callee by name, with the
        // history of the register that held it; every argument register in
        // the state it was passed in.
        if (op == LOP_NAMECALL || op == LOP_NAMECALLUDATA)
        {
            const int key = static_cast<int>(op == LOP_NAMECALLUDATA ? LUAU_INSN_AUX_KV16(aux) : aux);
            ops.push_back(textOperand(key < p->sizek && ttisstring(&p->k[key]) ? std::string(":") + getstr(tsvalue(&p->k[key])) : ":?"));
            reg(B); // the receiver: the first argument
            for (int i = 1; i < P.nargs; ++i)
                reg(A + 1 + i);
            for (std::size_t i = 1; i < ops.size(); ++i)
                P.argHists.emplace_back(ops[i].hist, ops[i].histPart);
        }
        else
        {
            Operand callee = histOperand(L, ts, A);
            // a library function by its library name: buffer.create
            const TValue* f = base + A;
            const auto library = ttisfunction(f) && clvalue(f)->isC ? libraryNames.find(clvalue(f)->c.f) : libraryNames.end();
            callee.text = library != libraryNames.end() ? library->second : shortName(f);
            callee.lazy = false;
            ops.push_back(std::move(callee));
            for (int i = 0; i < P.nargs; ++i)
                reg(A + 1 + i);
            for (std::size_t i = 1; i < ops.size(); ++i)
                P.argHists.emplace_back(ops[i].hist, ops[i].histPart);
            objectCall(L, ts, P, base + A, A + 1);
        }
        P.histCall = newHistoryNode(L, ts, "call");
        return;
    }
    case LOP_ADD: case LOP_SUB: case LOP_MUL: case LOP_DIV: case LOP_MOD: case LOP_POW: case LOP_IDIV:
    case LOP_AND: case LOP_OR:
        reg(B);
        reg(C);
        label = historyOpName(op);
        dests.push_back({A, 0});
        // A Lua arithmetic metamethod gets these as its parameters.
        if (P.mmArgs.empty() && (!ttisnumber(base + B) || !ttisnumber(base + C)))
            P.mmHists = {{ops[0].hist, ops[0].histPart}, {ops[1].hist, ops[1].histPart}};
        break;
    case LOP_ADDK: case LOP_SUBK: case LOP_MULK: case LOP_DIVK: case LOP_MODK: case LOP_POWK: case LOP_IDIVK:
    case LOP_ANDK: case LOP_ORK:
        reg(B);
        k(C);
        label = historyOpName(op);
        dests.push_back({A, 0});
        break;
    case LOP_SUBRK: case LOP_DIVRK:
        k(B);
        reg(C);
        label = historyOpName(op);
        dests.push_back({A, 0});
        break;
    case LOP_CONCAT:
        for (int r = B; r <= C; ++r)
            reg(r);
        label = "concat";
        dests.push_back({A, 0});
        break;
    case LOP_NOT:
    case LOP_MINUS:
    case LOP_LENGTH:
        reg(B);
        label = op == LOP_NOT ? "not" : op == LOP_MINUS ? "neg" : "len";
        dests.push_back({A, 0});
        break;
    case LOP_NEWTABLE:
    case LOP_DUPTABLE:
        label = "newtable";
        dests.push_back({A, 0});
        break;
    case LOP_FORNLOOP:
        reg(A + 2);
        reg(A + 1);
        label = "add";
        dests.push_back({A + 2, 0});
        break;
    case LOP_FORGLOOP:
    {
        reg(A);
        reg(A + 1);
        reg(A + 2);
        label = "iterate";
        const int nvars = static_cast<int>(aux & 0xff);
        dests.push_back({A + 2, 0});
        for (int i = 0; i < nvars; ++i)
            dests.push_back({A + 3 + i, i});
        break;
    }
    case LOP_GETVARARGS:
    {
        // Each one is the caller's argument register it came from.
        const int n = static_cast<int>(base - L->ci->func) - p->numparams - 1;
        const int count = B > 0 ? B - 1 : n;
        const std::ptrdiff_t first = (base - L->stack) - n;
        for (int j = 0; j < std::max(0, std::min(count, 250)); ++j)
        {
            if (covered(A + j))
                continue;
            Operand v = textOperand("vararg " + std::to_string(j + 1));
            if (j < n)
            {
                const SymId s = slotSym(ts, L, first + j);
                const std::uint16_t part = lastPart;
                v.hist = s ? s : slotHist(ts, L, first + j);
                v.histPart = s ? part : lastHistPart;
            }
            ops.clear();
            ops.push_back(std::move(v));
            const SymId node = newHistoryNode(L, ts, "load");
            P.histWrites.push_back({baseOff + A + j, node, 0});
        }
        return;
    }
    default:
        return;
    }

    SymId node = 0;
    for (const auto& [r, part] : dests)
    {
        if (covered(r))
            continue;
        if (!node)
            node = newHistoryNode(L, ts, label);
        P.histWrites.push_back({baseOff + r, node, static_cast<std::uint16_t>(part)});
    }
}

// symbolic.jcc(LX, limit) from a handler: this jump, for `limit`
// instructions; inside the path, what a jump here would get.
void Engine::explore(lua_State* L, ThreadState& ts, int limit)
{
    if (!jccAllowedHere())
    {
        ts.cur.exploreLimit = 0;
        return;
    }
    explore(L, ts, limit, jccBudgetHere());
}

void Engine::explore(lua_State* L, ThreadState& ts, int limit, Budget inner)
{
    const Current cur = ts.cur;
    ts.cur.exploreLimit = 0;
    if (!cur.valid || !cur.proto || L->ci - L->base_ci != cur.depth)
        return;
    const JumpShape shape = jumpShape(cur.proto->code, cur.pc);
    if (!shape.conditional)
        return;

    Exploration record;
    record.id = ++explorationIds; // probes nest, so they finish out of order
    record.proto = cur.proto;
    record.pc = cur.pc;
    record.hasVpc = cur.hasVpc;
    record.vpc = cur.vpc;
    record.jccSeq = cur.event ? nodes[cur.event].seq : 0;

    if (opt.maxExplorations && explorations.size() >= opt.maxExplorations)
        return;
    const int predicted = predictJump(L, cur.proto, cur.pc);
    if (predicted < 0)
    {
        record.ended = "undecidable";
        explorations.push_back(record);
        return;
    }
    const int alternative = predicted ? shape.fallthrough : shape.target;
    record.direction = predicted ? 2 : 1;
    const int jccLevel = (spec.active ? spec.jccLevel : 0) + 1;
    const int callbackLevel = spec.active ? spec.callbackLevel : 0;
    const int vipLevel = spec.active ? spec.vipLevel : 0;
    record.level = jccLevel;
    record.parent = spec.active ? spec.id : 0;

    Snapshot snap;
    take(L, ts, snap);

    enterSpec();
    spec.active = true;
    spec.L = L;
    spec.depth = cur.depth;
    spec.limit = std::max(1, limit);
    spec.memoryAtStart = pathMemoryNow(L);
    spec.id = record.id;
    spec.jccLevel = jccLevel;
    spec.callbackLevel = callbackLevel;
    spec.vipLevel = vipLevel;
    spec.innerLimit = inner.limit;
    spec.cbLeft = std::max(0, inner.cb);
    spec.jccLeft = std::max(0, inner.jcc);
    spec.vipLeft = std::max(0, inner.vip);
    for (UpVal* uv = L->openupval; uv; uv = uv->u.open.threadnext)
        spec.openAtStart.insert(uv);

    // The path runs with this jump's alternative as its branch context.
    ts.pending[cur.depth].jcc = false;
    {
        JccContext& scope = ts.frames[cur.depth].scope;
        scope.jcc = record.jccSeq;
        scope.branch = static_cast<std::uint8_t>(record.direction);
        scope.first = 0;
        scope.pc = cur.pc;
        scope.target = alternative;
        scope.depth = cur.depth;
        scope.frame = ts.frames[cur.depth].serial;
    }
    const std::size_t emittedBefore = output.size();

    CallInfo* ci = L->ci;
    ci->savedpc = cur.proto->code + alternative;
    ci->top = ci->base + cur.proto->maxstacksize;
    L->top = ci->top;
    L->global->cb.interrupt = nullptr;
    // the engine's own call into the path: the host's (CustomLuauHost.h), so
    // the path has the C calls the program had at the jump
    custom_luau_sethostccalls(L, custom_luau_hostccalls(L) + 1);
    ++L->nCcalls;

    try
    {
        luau_execute(L);
        record.ended = "completed";
    }
    catch (const SpecAbort& abort)
    {
        record.ended = abort.reason;
    }
    catch (const std::exception& error)
    {
        record.ended = "error";
        record.error = error.what();
    }
    catch (...)
    {
        record.ended = "error";
    }
    record.instructions = spec.count;
    record.emitted = output.size() - emittedBefore;
    record.trace = std::move(spec.trace);
    if (ts.cur.valid)
    {
        record.endProto = ts.cur.proto;
        record.endPc = ts.cur.pc;
        record.endLine = ts.cur.line;
        record.endOpcode = opcodeName(ts.cur.opcode);
    }

    // a jump the path inverted last, if its next step never came
    restoreInversion();
    restore(L, ts, snap);
    leaveSpec();
    record.thread = knownOutputThread(L);
    explorations.push_back(record);
}

// *** CALLBACK INSPECTION. *** A Lua function handed to a C function is
// probably how the virtual program leaves the VM and comes back to it: an
// event handler, a hook, a deferred task. Waiting for the event may mean never
// seeing it, so it is run now -- the event simulated -- as a probe like a
// jump's other side: snapshot, run until it returns, errors or spends its
// instructions, then everything is put back and the real call goes ahead.
// What it symbolized is kept, speculative, under the call.
//
// *** IT RUNS ON A THREAD OF ITS OWN. *** (owner, 2026-10-12) Roblox starts an
// event handler on a new thread, with nothing of the code that fired the event
// on its stack -- debug.info(2, "f") is nil in it -- and only what the function
// carries: its upvalues and its own environment. So does the probe: a new
// thread of the same Lua state (the globals shared, as lua_newthread shares
// them), run on the same OS thread, with an engine state of its own. An
// upvalue still open on the registering thread's stack is that thread's
// register (stackOwner). What it C-symbolizes goes in the output table of the
// run's thread it came from, where the call that received the function is.
//
// symbolic.callbacks' callback is asked first, as callback(context, func):
// what it returns is what func is called with (nothing: no arguments), and what
// it changes on func -- an upvalue, a constant, an inner prototype -- holds for
// the probe only, put back with everything else.
void Engine::probeCallback(lua_State* L, ThreadState& ts, const CallbackProbe& probe)
{
    const Current cur = ts.cur;
    const auto releaseNode = [&] {
        if (probe.callNode)
            unref(probe.callNode);
    };
    if (!cur.valid || !cur.proto || L->ci - L->base_ci != cur.depth || !ttisfunction(&probe.function)
        || clvalue(&probe.function)->isC)
    {
        releaseNode();
        return;
    }
    const Budget budget = callbackBudgetHere();
    if (!callbackAllowedHere() || budget.limit <= 0 || (opt.maxExplorations && explorations.size() >= opt.maxExplorations))
    {
        releaseNode();
        return;
    }
    const int callbackLevel = (spec.active ? spec.callbackLevel : 0) + 1;
    const int jccLevel = spec.active ? spec.jccLevel : 0;
    const int vipLevel = spec.active ? spec.vipLevel : 0;
    lua_State* home = ts.home ? ts.home : L;
    // a deferred callback (instance tracing) belongs to the thread that
    // registered it, whichever thread made its instance C-symbolic
    if (probe.home && probe.home != L)
        if (const auto registering = threads.find(probe.home); registering != threads.end())
            home = registering->second.home ? registering->second.home : probe.home;

    Exploration record;
    record.id = ++explorationIds; // probes nest, so they finish out of order
    record.kind = 1;
    record.level = callbackLevel;
    record.parent = spec.active ? spec.id : 0;
    record.proto = cur.proto;
    record.pc = cur.pc;
    record.hasVpc = cur.hasVpc;
    record.vpc = cur.vpc;
    record.callSeq = probe.callNode && nodes[probe.callNode].live ? nodes[probe.callNode].seq : 0;
    record.argument = probe.argument;

    // What the callbacks callback may change on the function: its upvalue
    // references and values, its constants, its inner prototypes.
    Closure* fn = clvalue(&probe.function);
    Proto* fp = fn->l.p;
    const std::vector<TValue> savedUprefs(fn->l.uprefs, fn->l.uprefs + fn->nupvalues);
    std::vector<TValue> savedUpvalues;
    savedUpvalues.reserve(fn->nupvalues);
    for (int i = 0; i < fn->nupvalues; ++i)
    {
        const TValue* ur = &fn->l.uprefs[i];
        savedUpvalues.push_back(ttisupval(ur) ? *upvalue(ur)->v : *ur);
    }
    const std::vector<TValue> savedConstants(fp->k, fp->k + fp->sizek);
    const std::vector<Proto*> savedProtos(fp->p, fp->p + fp->sizep);
    // held for the host's collector while the probe runs (markPathRoots)
    struct Pinned
    {
        Engine& e;
        std::size_t at;
        ~Pinned() { e.pinnedValues.resize(at); }
    } pinned{*this, pinnedValues.size()};
    pinnedValues.push_back(&savedUprefs);
    pinnedValues.push_back(&savedUpvalues);
    pinnedValues.push_back(&savedConstants);

    // *** THE CALLBACKS CALLBACK IS HANDED THE REGISTRATION'S WALK. ***
    // (owner, 2026-10-14) What led up to the call that handed the function
    // over, as symbolic.vip's callback has a write's: when the call is an
    // event, its walk as it went to the output (concretizeMirrored); when it
    // is not, its walk captured -- used, not output -- and let go once the
    // callback has seen it. Every probe of one call is handed the same walk.
    Capture walked;
    bool capturedCall = false;
    if (callbacksCallbackRef != LUA_NOREF && probe.callNode && nodes[probe.callNode].live)
    {
        if (nodes[probe.callNode].concrete)
        {
            if (const auto found = eventWalks.find(nodes[probe.callNode].seq); found != eventWalks.end())
                walked = found->second;
        }
        else
        {
            vipCapture = &walked;
            concretize(probe.callNode);
            vipCapture = nullptr;
            capturedCall = true;
        }
    }

    Snapshot snap;
    take(L, ts, snap);

    CallInfo* ci = L->ci;
    ci->top = ci->base + cur.proto->maxstacksize;
    L->top = ci->top;
    L->global->cb.interrupt = nullptr;

    // The probe's thread, held on L's stack until L is put back.
    luaD_checkstack(L, 2);
    lua_State* NL = lua_newthread(L);
    {
        ThreadState& probed = threadState(NL);
        probed.registeredBy = L;
        probed.home = home;
    }
    luaD_checkstack(NL, 1);
    setobj2s(NL, NL->top, &probe.function);
    incr_top(NL);

    int argumentCount = 0;
    // whether the function runs: without a callback, always; with one, what
    // it answers first
    bool run = callbacksCallbackRef == LUA_NOREF;
    if (callbacksCallbackRef != LUA_NOREF)
    {
        const std::unordered_set<const Proto*> live = liveProtos(L);
        const char* badFirst = nullptr;
        SymbolicCall call;
        call.callbackRef = callbacksCallbackRef;
        call.level = vmLevel;
        call.event = "callback";
        call.duringProbe = spec.active;
        call.sessionThread = home;
        call.decorate = [&](lua_State* state, int context) {
            lua_createtable(state, 0, 8);
            lua_pushinteger(state, probe.argument);
            lua_setfield(state, -2, "argument");
            lua_pushnumber(state, static_cast<double>(record.callSeq));
            lua_setfield(state, -2, "seq");
            lua_pushinteger(state, budget.limit);
            lua_setfield(state, -2, "limit");
            lua_pushinteger(state, nestOut(budget.cb));
            lua_setfield(state, -2, "cb_nested_max");
            lua_pushinteger(state, nestOut(budget.jcc));
            lua_setfield(state, -2, "jcc_nested_max");
            lua_pushinteger(state, nestOut(budget.vip));
            lua_setfield(state, -2, "vip_nested_max");
            // 0: a callback the run registered; n: one registered n probes deep
            lua_pushinteger(state, callbackLevel - 1);
            lua_setfield(state, -2, "level");
            lua_pushinteger(state, vmLevel);
            lua_setfield(state, -2, "vmlevel");
            lua_setfield(state, context, "callback");
        };
        // callback(context, instruction_history, register_history, func)
        call.pushArguments = [&](lua_State* state) {
            const int pushed = pushVipEvent(state, *this, walked, live);
            lua_checkstack(state, 1);
            luaA_pushvalue(state, &probe.function);
            return pushed + 1;
        };
        // -> true | false, ...: whether func runs, and what it is called with
        call.readResults = [&](lua_State* state, int first, int count) {
            if (count <= 0)
                return;
            if (lua_isboolean(state, first))
                run = lua_toboolean(state, first) != 0;
            else if (!lua_isnil(state, first))
                badFirst = luaL_typename(state, first);
            if (!run || count <= 1)
                return;
            const int arguments = count - 1;
            lua_checkstack(state, arguments);
            lua_checkstack(NL, arguments + 1);
            for (int i = 1; i < count; ++i)
                lua_pushvalue(state, first + i);
            lua_xmove(state, NL, arguments);
            argumentCount = arguments;
        };
        ++gCallbackOnPath;
        const bool asked = debuggerCallSymbolic(L, call);
        --gCallbackOnPath;
        // no stop could be made for it: the probe runs as it did without one
        if (!asked)
            run = true;
        if (badFirst)
            std::fprintf(stderr,
                "symbolic.callbacks: the callback answers first whether the function runs (true or false), then its "
                "arguments; it answered a %s first, so the function was not run\n",
                badFirst);
        // what the callback was handed is let go, as an event's is
        flushCapture(walked);
    }

    if (run)
    {
    enterSpec();
    spec.active = true;
    spec.L = NL;
    spec.depth = 0;
    spec.limit = std::max(1, budget.limit);
    spec.memoryAtStart = pathMemoryNow(NL);
    spec.id = record.id;
    spec.jccLevel = jccLevel;
    spec.callbackLevel = callbackLevel;
    spec.vipLevel = vipLevel;
    spec.innerLimit = budget.limit;
    spec.cbLeft = std::max(0, budget.cb);
    spec.jccLeft = std::max(0, budget.jcc);
    spec.vipLeft = std::max(0, budget.vip);
    const std::size_t emittedBefore = output.size();

    try
    {
        luaD_call(NL, NL->top - (argumentCount + 1), 0);
        record.ended = "completed";
    }
    catch (const SpecAbort& abort)
    {
        record.ended = abort.reason;
    }
    catch (const std::exception& error)
    {
        record.ended = "error";
        record.error = error.what();
    }
    catch (...)
    {
        record.ended = "error";
    }
    record.instructions = spec.count;
    record.emitted = output.size() - emittedBefore;
    record.trace = std::move(spec.trace);
    if (const auto probed = threads.find(NL); probed != threads.end() && probed->second.cur.valid)
    {
        const Current& end = probed->second.cur;
        record.endProto = end.proto;
        record.endPc = end.pc;
        record.endLine = end.line;
        record.endOpcode = opcodeName(end.opcode);
    }
    }

    // a jump the path inverted last, if its next step never came
    restoreInversion();
    // The probe's thread goes: its engine state, and its open upvalues
    // closed, so nothing keeps it.
    for (const auto& level : levels())
        level->forgetThread(NL);
    lua_resetthread(NL);
    restore(L, ts, snap);
    // What the callbacks callback changed on the function. An upvalue open on
    // L's stack came back with the stack.
    for (int i = 0; i < fn->nupvalues; ++i)
    {
        TValue* ur = &fn->l.uprefs[i];
        *ur = savedUprefs[static_cast<std::size_t>(i)];
        const TValue* value = &savedUpvalues[static_cast<std::size_t>(i)];
        if (ttisupval(ur))
        {
            UpVal* uv = upvalue(ur);
            if (!(uv->v >= L->stack && uv->v < L->stack + L->stacksize))
            {
                setobj(L, uv->v, value);
                luaC_barrier(L, uv, value);
            }
        }
        else
        {
            luaC_barrier(L, fn, value);
        }
    }
    for (int i = 0; i < fp->sizek && static_cast<std::size_t>(i) < savedConstants.size(); ++i)
    {
        setobj(L, &fp->k[i], &savedConstants[static_cast<std::size_t>(i)]);
        luaC_barrier(L, fp, &savedConstants[static_cast<std::size_t>(i)]);
    }
    for (int i = 0; i < fp->sizep && static_cast<std::size_t>(i) < savedProtos.size(); ++i)
    {
        fp->p[i] = savedProtos[static_cast<std::size_t>(i)];
        luaC_objbarrier(L, fp, fp->p[i]);
    }
    if (!run)
    {
        // the callbacks callback declined it: nothing ran, nothing is recorded
        releaseNode();
        return;
    }
    leaveSpec();
    emitting(L, ts);
    // A registration whose callback symbolized something is output, symbolic
    // registers or not: it is where the virtual program re-enters. One the
    // callbacks callback was handed is its own entry only: its history went
    // to the callback.
    if (record.emitted > 0 && probe.callNode && nodes[probe.callNode].live)
    {
        if (!nodes[probe.callNode].concrete)
        {
            record.callSeq = nodes[probe.callNode].seq;
            concretize(probe.callNode);
        }
        else if (capturedCall)
        {
            record.callSeq = nodes[probe.callNode].seq;
            emit(nodes[probe.callNode]);
        }
    }
    releaseNode();
    record.thread = knownOutputThread(home);
    explorations.push_back(record);
}

// ============================================================== symbolic.vip

void Engine::forgetVipFound()
{
    if (vipFound.node && nodes[vipFound.node].live && nodes[vipFound.node].seq == vipFound.seq)
        unref(vipFound.node);
    vipFound = VipWrite{};
}

// symbolic.vip(LX, nil), or before another declaration: no VIP. Every stamp
// taken so far belongs to the old one.
void Engine::removeVip(lua_State* L)
{
    forgetVipFound();
    for (int* ref : {&vip.objectRef, &vip.keyRef, &vip.callbackRef})
        if (*ref != LUA_NOREF)
            debuggerUnref(L, *ref);
    const std::uint32_t generation = vip.generation;
    vip = Vip{};
    vip.generation = generation + 1;
    vipObjectStamp = VipStamp{};
}

// *** A WRITE TO THE VIP. *** Looked for as each step begins, once the last
// instruction's writes are in place: what the VIP holds now -- the write that
// put it there, and the value -- against what it held when last looked at. A
// register or upvalue VIP is that of its function's innermost activation on
// this thread (a VM's virtual call enters the interpreter again, and the
// activation under it waits in its CALL); an activation's first sight is only
// noted. A write the engine did not see -- by a C function, by the debugger --
// is one too, with no history. History that left memory is no write: only a
// new write (a later seq) or a new value is.
bool Engine::readVip(lua_State* L, ThreadState& ts, VipRead& out)
{
    out = VipRead{};
    if (vip.what == 0 || vip.what == 1)
    {
        CallInfo* found = nullptr;
        for (CallInfo* ci = L->ci; ci > L->base_ci; --ci)
            if (ttisfunction(ci->func) && !clvalue(ci->func)->isC && clvalue(ci->func)->l.p == vip.proto)
            {
                found = ci;
                break;
            }
        if (!found)
            return false;
        const int depth = static_cast<int>(found - L->base_ci);
        out.frame = frameAt(ts, depth);
        if (!out.frame)
            return false;
        out.closure = clvalue(found->func);
        if (vip.what == 0)
        {
            out.slot = (found->base - L->stack) + vip.index;
            if (out.slot < 0 || out.slot >= L->stacksize)
                return false;
            const SymId s = slotSym(ts, L, out.slot);
            out.node = s ? s : slotHist(ts, L, out.slot);
            out.value = L->stack[out.slot];
        }
        else
        {
            if (vip.index < 0 || vip.index >= out.closure->nupvalues)
                return false;
            out.node = upvalueOperand(L, ts, out.closure, vip.index).hist;
            const TValue* ur = &out.closure->l.uprefs[vip.index];
            out.value = ttisupval(ur) ? *upvalue(ur)->v : *ur;
        }
        if (ts.vipStamps.size() <= static_cast<std::size_t>(depth))
            ts.vipStamps.resize(static_cast<std::size_t>(depth) + 1);
        out.stamp = &ts.vipStamps[static_cast<std::size_t>(depth)];
        return true;
    }
    if (vip.what == 2)
    {
        LuaTable* t = hvalue(&vip.objectValue);
        out.value = *luaH_get(t, &vip.keyValue);
        const auto it = slotWrites.find(vip.key);
        const auto owner = objects.find(vip.objectValue.value.gc);
        if (it != slotWrites.end() && it->second.node && nodes[it->second.node].live && owner != objects.end()
            && owner->second.id == it->second.object && sameValue(&it->second.value, &out.value))
            out.node = it->second.node;
        out.stamp = &vipObjectStamp;
        return true;
    }
    if (vip.what == 3)
    {
        // the VIP's bytes, little-endian
        const Buffer* b = bufvalue(&vip.objectValue);
        double number = 0;
        for (std::uint32_t i = vip.width; i-- > 0;)
            if (vip.offset + i < b->len)
                number = number * 256 + static_cast<unsigned char>(b->data[vip.offset + i]);
        setnvalue(&out.value, number);
        if (const auto it = bufferHist.find(vip.objectValue.value.gc); it != bufferHist.end())
        {
            const std::uint64_t bit = static_cast<std::uint64_t>(vip.offset) * 8;
            auto run = it->second.runs.upper_bound(bit);
            if (run != it->second.runs.begin())
            {
                --run;
                if (run->second.end > bit && run->second.node && nodes[run->second.node].live)
                    out.node = run->second.node;
            }
        }
        out.stamp = &vipObjectStamp;
        return true;
    }
    return false;
}

void Engine::detectVip(lua_State* L, ThreadState& ts)
{
    VipRead now;
    if (!readVip(L, ts, now))
        return;
    VipStamp& stamp = *now.stamp;
    const std::uint64_t seqNow = now.node ? nodes[now.node].seq : 0;
    if (!stamp.set || stamp.generation != vip.generation || stamp.frame != now.frame)
    {
        stamp = VipStamp{true, vip.generation, now.frame, now.node, seqNow, now.value};
        return;
    }
    if (!(now.node && seqNow != stamp.seq) && sameValue(&stamp.value, &now.value))
        return;
    const VipStamp previous = stamp;
    stamp = VipStamp{true, vip.generation, now.frame, now.node, seqNow, now.value};
    // a register named by a local: a write while it is that local, or the
    // one that starts it
    if (vip.what == 0 && vip.startpc >= 0 && now.node && nodes[now.node].proto == vip.proto)
    {
        const int pc = nodes[now.node].pc;
        if (!(pc + 1 >= vip.startpc && pc < vip.endpc))
            return;
    }
    ++vip.writes;
    if (vip.callbackRef == LUA_NOREF)
        return;
    forgetVipFound();
    vipFound.L = L;
    vipFound.step = instructions;
    vipFound.node = now.node;
    ref(now.node);
    vipFound.seq = seqNow;
    vipFound.value = now.value;
    vipFound.hadPrevious = true;
    vipFound.previous = previous.value;
    vipFound.previousSeq = previous.seq;
    vipFound.slot = now.slot;
    vipFound.closure = now.closure;
    vipFound.writerPc = now.node ? nodes[now.node].pc : -1;
}

// symbolic.vip's two callback arguments, from a captured walk (after pushDelivery)
int pushVipEvent(lua_State* L, Engine& e, const Engine::Capture& c, const std::unordered_set<const Proto*>& live);

// *** symbolic.vip's CALLBACK: A C-SYMBOLIC EVENT WHOSE OUTPUT IS THE
// CALLBACK. *** (owner, 2026-10-14) The write is an event like any other: the
// engine's own C-sym walk (concretize) runs from it exactly as it does for
// every event -- each entry it reaches is used, in the same order, by the same
// rules -- except that the entries are captured instead of output. Asked once
// the step that found the write has run its handlers, on the run or -- as
// nesting allows -- on a path, as callback(context, symbolic_data,
// register_history): symbolic_data is what a level's csymcb callback is handed
// for an event (strings, bytes, code, entries, events), register_history the
// walk's pathway, every step in walk order with its status. Once the callback
// returns, the history the walk used up is let go (flushCapture), so no walk
// goes through it again: every write's computation is new. "ignore_jcc" (or
// nothing): the run goes on. {value, "condition"}: the write is explored with
// the VIP holding `value` (exploreVip).
void Engine::askVip(lua_State* L, ThreadState& ts)
{
    // the reference the step's record held is this call's now
    const VipWrite write = vipFound;
    vipFound = VipWrite{};
    struct Release
    {
        Engine& e;
        SymId node;
        std::uint64_t seq;
        ~Release()
        {
            if (node && e.nodes[node].live && e.nodes[node].seq == seq)
                e.unref(node);
        }
    } release{*this, write.node, write.seq};
    const Current& cur = ts.cur;
    if (!vipAllowedHere() || vip.callbackRef == LUA_NOREF || !cur.valid || !cur.proto || L->ci - L->base_ci != cur.depth)
        return;
    const Budget budget = vipBudgetHere();

    // the event: the walk from the write, captured instead of output
    Capture captured;
    if (write.node && nodes[write.node].live && nodes[write.node].seq == write.seq)
    {
        vipCapture = &captured;
        concretize(write.node);
        vipCapture = nullptr;
    }
    // whatever happens next, what the walk used up is let go
    struct Flush
    {
        Engine& e;
        Capture& c;
        ~Flush() { e.flushCapture(c); }
    } flush{*this, captured};

    const std::unordered_set<const Proto*> live = liveProtos(L);
    const char* where = vip.what == 0 ? "register" : vip.what == 1 ? "upvalue" : vip.what == 2 ? "slot" : "buffer";
    const int parentLevel = spec.active ? spec.vipLevel : 0;

    struct Decision
    {
        bool explore = false;
        TValue value{};
        int ref = LUA_NOREF;
        std::string condition;
    } decision;
    SymbolicCall call;
    call.callbackRef = vip.callbackRef;
    call.level = vmLevel;
    call.event = "vip";
    call.duringProbe = spec.active;
    // a write on a callback probe's thread: its run's thread's session asks
    call.sessionThread = ts.home;
    call.decorate = [&](lua_State* state, int context) {
        lua_checkstack(state, 4);
        lua_createtable(state, 0, 16);
        luaA_pushvalue(state, &write.value);
        lua_setfield(state, -2, "value");
        if (write.hadPrevious && !iscollectable(&write.previous))
        {
            luaA_pushvalue(state, &write.previous);
            lua_setfield(state, -2, "previous");
        }
        lua_pushnumber(state, static_cast<double>(write.seq));
        lua_setfield(state, -2, "seq");
        lua_pushnumber(state, static_cast<double>(write.previousSeq));
        lua_setfield(state, -2, "previousseq");
        lua_pushinteger(state, write.writerPc);
        lua_setfield(state, -2, "writepc");
        lua_pushinteger(state, cur.pc);
        lua_setfield(state, -2, "pc");
        lua_pushstring(state, where);
        lua_setfield(state, -2, "where");
        lua_pushinteger(state, budget.limit);
        lua_setfield(state, -2, "limit");
        lua_pushinteger(state, nestOut(budget.jcc));
        lua_setfield(state, -2, "jcc_nested_max");
        lua_pushinteger(state, nestOut(budget.cb));
        lua_setfield(state, -2, "cb_nested_max");
        lua_pushinteger(state, nestOut(budget.vip));
        lua_setfield(state, -2, "vip_nested_max");
        // 0: a write of the run; n: of a path n VIP paths deep
        lua_pushinteger(state, parentLevel);
        lua_setfield(state, -2, "level");
        // on an explored path of any kind: a jump's side, a callback probe
        lua_pushboolean(state, spec.active);
        lua_setfield(state, -2, "path");
        lua_pushinteger(state, vmLevel);
        lua_setfield(state, -2, "vmlevel");
        lua_pushnumber(state, static_cast<double>(vip.writes));
        lua_setfield(state, -2, "writes");
        lua_pushinteger(state, static_cast<int>(captured.walk.steps.size()));
        lua_setfield(state, -2, "history");
        lua_setfield(state, context, "vip");
    };
    call.pushArguments = [&](lua_State* state) { return pushVipEvent(state, *this, captured, live); };
    call.readResult = [&](lua_State* state) {
        // "ignore_jcc", nothing, anything that is not a table: the run goes on
        if (!lua_istable(state, -1))
            return;
        const int table = lua_gettop(state);
        lua_rawgeti(state, table, 1);
        if (lua_isnil(state, -1))
        {
            lua_pop(state, 1);
            lua_getfield(state, table, "value");
        }
        if (lua_isnil(state, -1))
        {
            lua_pop(state, 1);
            return;
        }
        decision.explore = true;
        decision.value = *luaA_toobject(state, -1);
        if (iscollectable(&decision.value))
        {
            // held until the path has it in the VIP
            DebuggerAllocationScope scope(state);
            decision.ref = debuggerRef(state, -1);
        }
        lua_pop(state, 1);
        lua_rawgeti(state, table, 2);
        if (lua_isnil(state, -1))
        {
            lua_pop(state, 1);
            lua_getfield(state, table, "condition");
        }
        if (lua_type(state, -1) == LUA_TSTRING)
            decision.condition = lua_tostring(state, -1);
        lua_pop(state, 1);
    };
    ++gCallbackOnPath;
    const bool asked = debuggerCallSymbolic(L, call);
    --gCallbackOnPath;
    // the callback has seen it: the history the walk used up goes now
    flushCapture(captured);
    if (!asked)
        return;
    ++vip.asked;
    if (decision.explore && budget.limit > 0 && !(opt.maxExplorations && explorations.size() >= opt.maxExplorations))
    {
        // with no condition: the run's side is where the VIP did not get the value
        const std::string condition = !decision.condition.empty() ? decision.condition : "VIP ~= " + renderValue(&decision.value);
        exploreVip(L, ts, write, decision.value, condition, budget);
    }
    if (decision.ref != LUA_NOREF)
    {
        DebuggerAllocationScope scope(L);
        debuggerUnref(L, decision.ref);
    }
}

// *** THE WRITE, WITH ANOTHER VALUE. *** Like a jump's other side: the state
// is saved, the VIP is given the callback's value, and the program runs on
// from the instruction after the write -- where the step stopped -- for
// `budget.limit` instructions, nesting as the budget allows; then everything
// is put back and the run goes on as it was. Under a vjump entry made at the
// write, which the listing shows as `if not (condition) then <the path> end`.
void Engine::exploreVip(lua_State* L, ThreadState& ts, const VipWrite& write, const TValue& value, const std::string& condition, Budget budget)
{
    const Current cur = ts.cur;
    if (!cur.valid || !cur.proto || L->ci - L->base_ci != cur.depth)
        return;
    Exploration record;
    record.id = ++explorationIds; // probes nest, so they finish out of order
    record.kind = 2;
    record.proto = cur.proto;
    record.pc = cur.pc;
    record.hasVpc = cur.hasVpc;
    record.vpc = cur.vpc;
    const int vipLevel = (spec.active ? spec.vipLevel : 0) + 1;
    const int jccLevel = spec.active ? spec.jccLevel : 0;
    const int callbackLevel = spec.active ? spec.callbackLevel : 0;
    record.level = vipLevel;
    record.parent = spec.active ? spec.id : 0;
    // what the VIP can hold: a buffer's bytes are a number
    if (vip.what == 3 && !ttisnumber(&value))
    {
        record.ended = "error";
        record.error = "a buffer VIP takes a number, not a " + std::string(luaT_typenames[ttype(&value)]);
        explorations.push_back(record);
        return;
    }
    if (vip.what == 2 && hvalue(&vip.objectValue)->readonly)
    {
        record.ended = "error";
        record.error = "the VIP's table is read-only";
        explorations.push_back(record);
        return;
    }
    if ((vip.what == 0 && (write.slot < 0 || write.slot >= L->stacksize))
        || (vip.what == 1 && (!write.closure || vip.index >= write.closure->nupvalues)))
        return;

    // the vjump entry the path is listed under
    const SymId anchor = newNode(L, ts, Kind::VJump, {});
    nodes[anchor].label = condition;
    nodes[anchor].value = renderValue(&value) + " (the run wrote " + renderValue(&write.value) + ")";
    record.jccSeq = nodes[anchor].seq;
    concretize(anchor);

    Snapshot snap;
    take(L, ts, snap);

    enterSpec();
    spec.active = true;
    spec.L = L;
    spec.depth = cur.depth;
    spec.limit = std::max(1, budget.limit);
    spec.memoryAtStart = pathMemoryNow(L);
    spec.id = record.id;
    spec.jccLevel = jccLevel;
    spec.callbackLevel = callbackLevel;
    spec.vipLevel = vipLevel;
    spec.innerLimit = budget.limit;
    spec.cbLeft = std::max(0, budget.cb);
    spec.jccLeft = std::max(0, budget.jcc);
    spec.vipLeft = std::max(0, budget.vip);
    for (UpVal* uv = L->openupval; uv; uv = uv->u.open.threadnext)
        spec.openAtStart.insert(uv);

    // The instruction the step stopped on runs again on the path, from its
    // start: what the run made of it is not committed there.
    ts.pending[cur.depth].valid = false;
    {
        JccContext& scope = ts.frames[cur.depth].scope;
        scope.jcc = record.jccSeq;
        scope.branch = 1;
        scope.first = 0;
        scope.pc = cur.pc;
        scope.target = cur.pc;
        scope.depth = cur.depth;
        scope.frame = ts.frames[cur.depth].serial;
    }
    // the VIP holds the callback's value
    switch (vip.what)
    {
    case 0:
        setobj(L, L->stack + write.slot, &value);
        break;
    case 1:
    {
        TValue* ur = &write.closure->l.uprefs[vip.index];
        if (ttisupval(ur))
        {
            UpVal* uv = upvalue(ur);
            snapshotUpvalue(uv);
            setobj(L, uv->v, &value);
            luaC_barrier(L, uv, &value);
        }
        else
        {
            spec.uprefs.try_emplace(ur, write.closure, *ur);
            setobj(L, ur, &value);
            luaC_barrier(L, write.closure, &value);
        }
        break;
    }
    case 2:
    {
        LuaTable* t = hvalue(&vip.objectValue);
        snapshotTable(t);
        TValue* at = luaH_set(L, t, &vip.keyValue);
        setobj2t(L, at, &value);
        luaC_barriert(L, t, &value);
        break;
    }
    case 3:
    {
        Buffer* b = bufvalue(&vip.objectValue);
        snapshotBuffer(b);
        const double number = nvalue(&value);
        std::uint64_t bits = number < 0 ? static_cast<std::uint64_t>(static_cast<std::int64_t>(number)) : static_cast<std::uint64_t>(number);
        for (std::uint32_t i = 0; i < vip.width && vip.offset + i < b->len; ++i, bits >>= 8)
            b->data[vip.offset + i] = static_cast<char>(bits & 0xff);
        break;
    }
    default:
        break;
    }
    // ...and that is no write the path makes: it starts from there
    if (VipRead now; readVip(L, ts, now))
        *now.stamp = VipStamp{true, vip.generation, now.frame, now.node, now.node ? nodes[now.node].seq : 0, now.value};
    const std::size_t emittedBefore = output.size();

    CallInfo* ci = L->ci;
    ci->savedpc = cur.proto->code + cur.pc;
    ci->top = ci->base + cur.proto->maxstacksize;
    L->top = ci->top;
    L->global->cb.interrupt = nullptr;
    // the engine's own call into the path: the host's (CustomLuauHost.h)
    custom_luau_sethostccalls(L, custom_luau_hostccalls(L) + 1);
    ++L->nCcalls;

    try
    {
        luau_execute(L);
        record.ended = "completed";
    }
    catch (const SpecAbort& abort)
    {
        record.ended = abort.reason;
    }
    catch (const std::exception& error)
    {
        record.ended = "error";
        record.error = error.what();
    }
    catch (...)
    {
        record.ended = "error";
    }
    record.instructions = spec.count;
    record.emitted = output.size() - emittedBefore;
    record.trace = std::move(spec.trace);
    if (ts.cur.valid)
    {
        record.endProto = ts.cur.proto;
        record.endPc = ts.cur.pc;
        record.endLine = ts.cur.line;
        record.endOpcode = opcodeName(ts.cur.opcode);
    }

    // a jump the path inverted last, if its next step never came
    restoreInversion();
    restore(L, ts, snap);
    leaveSpec();
    ++vip.explored;
    record.thread = knownOutputThread(L);
    explorations.push_back(record);
}

// ======================================================================= API

// *** EVERY LEVEL-SCOPED ROUTINE NAMES ITS LEVEL FIRST: symbolic.x(LX, ...). ***
// The argument is taken off the stack, so the routine reads the rest of its
// arguments from index 1 as it always has.
Engine& levelArgument(lua_State* L, const char* routine)
{
    const int count = (engine(), static_cast<int>(levels().size()));
    if (lua_type(L, 1) != LUA_TNUMBER)
        luaL_error(L, "%s: expected the VM level first: %s(LX, ...), 1 being the outermost VM (there %s %d)", routine, routine,
            count == 1 ? "is" : "are", count);
    const double n = lua_tonumber(L, 1);
    if (n != std::floor(n) || n < 1 || n > count)
        luaL_error(L, "%s: there is no level %s; the levels are 1..%d, and symbolic.vregs/vcontext(%d, ...) makes the next",
            routine, renderNumber(n).c_str(), count, count + 1);
    Engine& e = *levels()[static_cast<std::size_t>(n) - 1];
    lua_remove(L, 1);
    return e;
}

void initLevel(lua_State* L, Engine& e);

// The stopped frame's register `reg` when called from a handler.
const TValue* stoppedRegister(lua_State* L, ThreadState& ts, int reg)
{
    if (!ts.cur.valid)
        return nullptr;
    const std::ptrdiff_t slot = ts.cur.baseOff + reg;
    if (slot < 0 || slot >= L->stacksize)
        return nullptr;
    return L->stack + slot;
}

const Proto* protoFromArgument(lua_State* L, int index, Engine& e)
{
    if (lua_isfunction(L, index) && !lua_iscfunction(L, index))
        return static_cast<const Closure*>(lua_topointer(L, index))->l.p;
    if (lua_isstring(L, index))
    {
        const auto it = e.knownProtos.find(lua_tostring(L, index));
        if (it != e.knownProtos.end())
            return it->second;
        luaL_error(L, "symbolic: no prototype is known at address %s (use symbolic.profiled() addresses)",
            lua_tostring(L, index));
    }
    return nullptr;
}

std::string optionalName(lua_State* L, int index)
{
    lua_getfield(L, index, "name");
    std::string name = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
    lua_pop(L, 1);
    return name;
}

int optionalShared(lua_State* L, int index)
{
    if (!lua_istable(L, index))
        return -1;
    lua_getfield(L, index, "shared");
    const int shared = lua_isnil(L, -1) ? -1 : (lua_toboolean(L, -1) ? 1 : 0);
    lua_pop(L, 1);
    return shared;
}

// A location: a register (rule), an upvalue (rule), a table slot, a buffer
// range, or a closure upvalue. Returns what it registered.
struct Location
{
    int what = -1; // 0 register-rule 1 upvalue-rule 2 slot 3 buffer-range 4 closure-upvalue 5 identity 6 closure 7 global
    // From a typed descriptor: 0 the location holds a container, 1 it IS a
    // vreg. -1: an untyped location, whose meaning depends on the routine.
    int typed = -1;
    std::string global;
    const Proto* proto = nullptr;
    bool hasFingerprint = false;
    Fingerprint fp;
    std::string localName;
    int index = 0;
    HeapKey key;
    TValue keyValue{};
    const void* object = nullptr;
    std::uint32_t offset = 0, width = 0;
    std::string name;
    TValue objectValue{};
    // `shared = true|false` on a container: one table every activation shares
    // (rendered indexed, Up[0]) or each activation's own register file
    // (rendered as its locals). -1: by where it is held -- an upvalue rule is
    // shared, anything else is not.
    int shared = -1;
    // `{ "code", ... }`: a container whose reads are constants (Container::code).
    bool code = false;
    // `local = "x"`: the pcs at which that local is live (ProtoRule::liveAt).
    int startpc = -1;
    int endpc = -1;
};

Location parseLegacy(lua_State* L, int index, Engine& e, ThreadState& ts, bool forVreg);

// *** A TYPED DESCRIPTOR: { type, value [, proto = P] [, name = s] }. ***
//
//   { "container", table | buffer | function }   that object, by identity
//   { "container", register|upvalue|local = ..., proto = P }   the object held there, per activation
//   { "register", n | "local name" }   the register itself is a vreg
//   { "upvalue", n | {fn, index} }      the upvalue itself is a vreg
//   { "tableslot", {table, key} | {buffer, offset, width} }
//   { "global", "name" }               a global variable, wherever it is read or written
//
// The type says what the value is, so vcontext and vregs read it the same way.
Location parseTyped(lua_State* L, int index, const std::string& type, Engine& e, ThreadState& ts)
{
    const int top = lua_gettop(L);
    // A legacy location table built from the descriptor, parsed the old way.
    const auto viaTable = [&](const char* field, int valueIndex) {
        lua_createtable(L, 0, 3);
        lua_pushvalue(L, valueIndex);
        lua_setfield(L, -2, field);
        lua_getfield(L, index, "proto");
        lua_setfield(L, -2, "proto");
        lua_getfield(L, index, "name");
        lua_setfield(L, -2, "name");
        Location loc = parseLegacy(L, -1, e, ts, true);
        lua_settop(L, top);
        return loc;
    };
    lua_rawgeti(L, index, 2);
    const int value = lua_gettop(L);
    Location loc;
    if (type == "container" || type == "code")
    {
        if (lua_isnil(L, value))
        {
            lua_getfield(L, index, "register");
            lua_getfield(L, index, "upvalue");
            lua_getfield(L, index, "local");
            const bool held = !lua_isnil(L, -1) || !lua_isnil(L, -2) || !lua_isnil(L, -3);
            lua_settop(L, value);
            if (!held)
                luaL_error(L, "symbolic: a container descriptor needs the object, or register/upvalue/local = ...");
            loc = parseLegacy(L, index, e, ts, false); // the fields path
        }
        else if (lua_istable(L, value) || lua_isbuffer(L, value))
        {
            loc.what = 5;
            loc.objectValue = *luaA_toobject(L, value);
            loc.object = lua_topointer(L, value);
        }
        else if (lua_isfunction(L, value) && !lua_iscfunction(L, value))
        {
            loc.what = 6;
            loc.object = lua_topointer(L, value);
        }
        else
        {
            luaL_error(L, "symbolic: a container is a table, a buffer or a Lua function, not a %s", luaL_typename(L, value));
        }
        loc.typed = 0;
        loc.code = type == "code";
    }
    else if (type == "register")
    {
        if (lua_isnumber(L, value))
            loc = viaTable("register", value);
        else if (lua_isstring(L, value))
            loc = viaTable("local", value);
        else
            luaL_error(L, "symbolic: a register descriptor takes a register number or a local's name");
        loc.typed = 1;
    }
    else if (type == "upvalue")
    {
        if (lua_isnumber(L, value))
            loc = viaTable("upvalue", value);
        else if (lua_istable(L, value))
            loc = parseLegacy(L, value, e, ts, true);
        else
            luaL_error(L, "symbolic: an upvalue descriptor takes an upvalue number or {function, index}");
        if (loc.what != 1 && loc.what != 4)
            luaL_error(L, "symbolic: an upvalue descriptor takes an upvalue number or {function, index}");
        loc.typed = 1;
    }
    else if (type == "tableslot")
    {
        if (!lua_istable(L, value))
            luaL_error(L, "symbolic: a tableslot descriptor takes {table, key} or {buffer, offset, width}");
        loc = parseLegacy(L, value, e, ts, true);
        if (loc.what != 2 && loc.what != 3)
            luaL_error(L, "symbolic: a tableslot descriptor takes {table, key} or {buffer, offset, width}");
        loc.typed = 1;
    }
    else if (type == "global")
    {
        if (!lua_isstring(L, value) || lua_isnumber(L, value))
            luaL_error(L, "symbolic: a global descriptor takes the global's name");
        loc.what = 7;
        loc.global = lua_tostring(L, value);
        loc.typed = 1;
    }
    else
    {
        luaL_error(L, "symbolic: unknown location type '%s'; expected container, code, register, upvalue, tableslot or global",
            type.c_str());
    }
    lua_settop(L, top);
    if (loc.name.empty())
        loc.name = optionalName(L, index);
    if (loc.shared < 0)
        loc.shared = optionalShared(L, index);
    if (loc.name.empty() && loc.what == 7)
        loc.name = loc.global;
    return loc;
}

Location parseLocation(lua_State* L, int index, Engine& e, ThreadState& ts, bool forVreg)
{
    index = lua_absindex(L, index);
    if (lua_istable(L, index))
    {
        lua_rawgeti(L, index, 1);
        if (lua_type(L, -1) == LUA_TSTRING)
        {
            const std::string type = lua_tostring(L, -1);
            lua_pop(L, 1);
            return parseTyped(L, index, type, e, ts);
        }
        lua_pop(L, 1);
    }
    return parseLegacy(L, index, e, ts, forVreg);
}

// The untyped forms: a number, {register|upvalue|local = ...}, {t, key},
// {b, offset, width}, {fn, index}, a table, a buffer, a function.
Location parseLegacy(lua_State* L, int index, Engine& e, ThreadState& ts, bool forVreg)
{
    index = lua_absindex(L, index);
    Location loc;
    if (lua_isnumber(L, index))
    {
        if (!ts.cur.valid || !ts.cur.proto)
            luaL_error(L, "symbolic: a register number needs a stopped frame; call it from a handler, or pass {register = n, proto = fn}");
        loc.what = 0;
        loc.proto = ts.cur.proto;
        loc.index = static_cast<int>(lua_tointeger(L, index));
        return loc;
    }
    if (lua_istable(L, index))
    {
        lua_getfield(L, index, "register");
        const bool isRegister = lua_isnumber(L, -1);
        const int reg = isRegister ? static_cast<int>(lua_tointeger(L, -1)) : 0;
        lua_pop(L, 1);
        lua_getfield(L, index, "upvalue");
        const bool isUpvalue = lua_isnumber(L, -1);
        const int up = isUpvalue ? static_cast<int>(lua_tointeger(L, -1)) : 0;
        lua_pop(L, 1);
        lua_getfield(L, index, "local");
        const bool isLocal = lua_isstring(L, -1) != 0;
        const std::string localName = isLocal ? lua_tostring(L, -1) : "";
        lua_pop(L, 1);
        if (isRegister || isUpvalue || isLocal)
        {
            lua_getfield(L, index, "proto");
            const Proto* p = nullptr;
            if (lua_istable(L, -1))
            {
                // A fingerprint: the rule waits for a prototype of that shape.
                const int fpIndex = lua_gettop(L);
                const auto field = [&](const char* name) {
                    lua_getfield(L, fpIndex, name);
                    const int value = lua_isnumber(L, -1) ? static_cast<int>(lua_tointeger(L, -1))
                        : lua_isboolean(L, -1) ? (lua_toboolean(L, -1) ? 1 : 0) : -1;
                    lua_pop(L, 1);
                    return value;
                };
                loc.hasFingerprint = true;
                loc.fp.sizecode = field("sizecode");
                loc.fp.maxstack = field("maxstack");
                loc.fp.params = field("params");
                loc.fp.vararg = field("vararg");
                loc.fp.nups = field("nups");
                loc.fp.sizek = field("sizek");
                loc.fp.sizep = field("sizep");
                lua_getfield(L, fpIndex, "name");
                if (lua_isstring(L, -1))
                    loc.fp.name = lua_tostring(L, -1);
                lua_pop(L, 1);
            }
            else if (!lua_isnil(L, -1))
            {
                p = protoFromArgument(L, lua_gettop(L), e);
            }
            lua_pop(L, 1);
            if (loc.hasFingerprint)
            {
                loc.what = isUpvalue ? 1 : 0;
                loc.index = isUpvalue ? up - 1 : reg;
                loc.localName = isLocal ? localName : "";
                loc.name = optionalName(L, index);
                loc.shared = optionalShared(L, index);
                if (loc.name.empty() && isLocal)
                    loc.name = localName;
                return loc;
            }
            if (!p)
            {
                if (!ts.cur.valid || !ts.cur.proto)
                    luaL_error(L, "symbolic: {register/upvalue/local = ...} needs proto = fn outside a handler");
                p = ts.cur.proto;
            }
            loc.what = isUpvalue ? 1 : 0;
            loc.proto = p;
            loc.index = isUpvalue ? up - 1 : reg;
            if (isLocal)
            {
                // A local's register, from the prototype's debug info (-g2;
                // --executor compiles with it). Prefer the binding live at the
                // stopped pc, so a name reused in two scopes resolves to the
                // one in scope.
                const int at = ts.cur.valid && ts.cur.proto == p ? ts.cur.pc : -1;
                int found = -1;
                for (int i = 0; i < p->sizelocvars; ++i)
                {
                    const LocVar& v = p->locvars[i];
                    if (!v.varname || localName != getstr(v.varname))
                        continue;
                    if (at >= 0 && at >= v.startpc && at < v.endpc)
                    {
                        found = v.reg;
                        loc.startpc = static_cast<int>(v.startpc);
                        loc.endpc = static_cast<int>(v.endpc);
                        break;
                    }
                    if (found < 0)
                    {
                        found = v.reg;
                        loc.startpc = static_cast<int>(v.startpc);
                        loc.endpc = static_cast<int>(v.endpc);
                    }
                }
                if (found < 0)
                    luaL_error(L, "symbolic: no local named '%s' in that function (debug info needs -g2)", localName.c_str());
                loc.index = found;
            }
            loc.name = optionalName(L, index);
            loc.shared = optionalShared(L, index);
            if (loc.name.empty() && isLocal)
                loc.name = localName;
            return loc;
        }
        lua_rawgeti(L, index, 1);
        const int first = lua_gettop(L);
        if (lua_isnil(L, first))
        {
            lua_pop(L, 1);
            // a plain table: the container itself
            loc.what = 5;
            loc.objectValue = *luaA_toobject(L, index);
            loc.object = lua_topointer(L, index);
            return loc;
        }
        lua_rawgeti(L, index, 2);
        const int second = lua_gettop(L);
        loc.name = optionalName(L, index);
        loc.shared = optionalShared(L, index);
        if (lua_isbuffer(L, first))
        {
            if (lua_isnil(L, second))
            {
                loc.what = 5;
                loc.objectValue = *luaA_toobject(L, first);
                loc.object = lua_topointer(L, first);
            }
            else
            {
                lua_rawgeti(L, index, 3);
                loc.what = 3;
                loc.objectValue = *luaA_toobject(L, first);
                loc.object = lua_topointer(L, first);
                loc.offset = static_cast<std::uint32_t>(lua_tointeger(L, second));
                loc.width = static_cast<std::uint32_t>(luaL_optinteger(L, -1, 1));
                lua_pop(L, 1);
            }
        }
        else if (lua_isfunction(L, first) && !lua_iscfunction(L, first) && lua_isnumber(L, second))
        {
            loc.what = 4;
            Closure* cl = const_cast<Closure*>(static_cast<const Closure*>(lua_topointer(L, first)));
            const int upIndex = static_cast<int>(lua_tointeger(L, second)) - 1;
            if (upIndex < 0 || upIndex >= cl->nupvalues)
                luaL_error(L, "symbolic: upvalue %d out of range", upIndex + 1);
            loc.key = Engine::upvalueKey(cl, upIndex);
        }
        else if (lua_istable(L, first))
        {
            if (lua_isnil(L, second))
            {
                loc.what = 5;
                loc.objectValue = *luaA_toobject(L, first);
                loc.object = lua_topointer(L, first);
            }
            else
            {
                loc.what = 2;
                loc.objectValue = *luaA_toobject(L, first);
                loc.keyValue = *luaA_toobject(L, second);
                if (!makeKey(lua_topointer(L, first), &loc.keyValue, loc.key))
                    luaL_error(L, "symbolic: that key cannot index a table");
            }
        }
        else
        {
            luaL_error(L, "symbolic: unrecognised location");
        }
        lua_settop(L, first - 1);
        return loc;
    }
    if (lua_isbuffer(L, index))
    {
        loc.what = 5;
        loc.objectValue = *luaA_toobject(L, index);
        loc.object = lua_topointer(L, index);
        return loc;
    }
    if (lua_isfunction(L, index) && !lua_iscfunction(L, index))
    {
        loc.what = 6;
        loc.object = lua_topointer(L, index);
        return loc;
    }
    (void)forVreg;
    luaL_error(L, "symbolic: expected a register, a table, a buffer, a function or a location table");
    return loc;
}

int registerLocation(lua_State* L, Engine& e, ThreadState& ts, const Location& loc, bool asVreg, int reuseId = -1)
{
    const auto make = [&](int kind) {
        const int id = reuseId >= 0 ? reuseId : e.newContainer(loc.name, kind);
        e.containers[id].code = loc.code;
        return id;
    };
    if (loc.hasFingerprint && (loc.what == 0 || loc.what == 1))
    {
        const int id = make(loc.what == 0 ? (asVreg ? 3 : 0) : (asVreg ? 2 : 0));
        if (loc.name.empty() && reuseId < 0)
            e.containers[id].label = (loc.what == 0 ? "R" : "U") + std::to_string(loc.what == 0 ? loc.index : loc.index + 1);
        PendingRule pending;
        pending.fp = loc.fp;
        pending.rule = {loc.what == 0 ? (asVreg ? 2 : 0) : (asVreg ? 3 : 1), loc.index, id};
        e.containers[id].shared = !asVreg && (loc.shared >= 0 ? loc.shared == 1 : loc.what == 1);
        pending.localName = loc.localName;
        e.addPending(std::move(pending));
        return id;
    }
    switch (loc.what)
    {
    case 0:
    {
        const int id = make(asVreg ? 3 : 0);
        if (e.containers[id].label.rfind("ctx", 0) == 0 && loc.name.empty() && !asVreg)
            e.containers[id].label = "R" + std::to_string(loc.index);
        e.protoRules[loc.proto].push_back({asVreg ? 2 : 0, loc.index, id, loc.startpc, loc.endpc});
        e.containers[id].shared = !asVreg && loc.shared == 1;
        // The register's current value, when it is the running frame's.
        if (!asVreg && ts.cur.valid && ts.cur.proto == loc.proto)
            if (const TValue* held = stoppedRegister(L, ts, loc.index))
                if (ttistable(held) || ttisbuffer(held))
                    e.weakInsert(L, held, id);
        return id;
    }
    case 1:
    {
        const int id = make(asVreg ? 2 : 0);
        if (loc.name.empty() && !asVreg && reuseId < 0)
            e.containers[id].label = "U" + std::to_string(loc.index + 1);
        e.protoRules[loc.proto].push_back({asVreg ? 3 : 1, loc.index, id});
        e.containers[id].shared = !asVreg && loc.shared != 0;
        return id;
    }
    case 2:
    {
        const int id = make(1);
        e.slotVregs[loc.key] = id;
        if (loc.name.empty() && reuseId < 0)
            e.containers[id].label = "v" + std::to_string(id);
        e.holdContainer(L, id, &loc.objectValue);
        Node keyed;
        Engine::setEventKey(keyed, &loc.keyValue);
        e.containers[id].keyKind = keyed.slotKind;
        e.containers[id].keyNumber = keyed.slotNumber;
        e.containers[id].keyText = keyed.slotKind == 3 ? keyed.slot : std::string();
        return id;
    }
    case 3:
    {
        const int id = make(4);
        e.bufferVregs[{loc.object, loc.offset}] = {loc.width, id};
        e.holdContainer(L, id, &loc.objectValue);
        return id;
    }
    case 4:
    {
        const int id = make(2);
        e.upvalVregs[loc.key] = id;
        return id;
    }
    case 5:
    {
        const int id = make(0);
        e.weakInsert(L, &loc.objectValue, id);
        e.containers[id].shared = loc.shared == 1;
        return id;
    }
    case 7:
    {
        const int id = make(5);
        e.globalVregs[loc.global] = id;
        if (reuseId >= 0 && !loc.name.empty())
            e.containers[id].label = loc.name;
        return id;
    }
    case 6:
    {
        // every upvalue of the closure is a vreg
        Closure* cl = const_cast<Closure*>(static_cast<const Closure*>(loc.object));
        int first = -1;
        for (int i = 0; i < cl->nupvalues; ++i)
        {
            const int id = e.newContainer(loc.name.empty() ? "" : loc.name + "." + std::to_string(i + 1), 2);
            e.upvalVregs[Engine::upvalueKey(cl, i)] = id;
            if (first < 0)
                first = id;
        }
        return first;
    }
    default:
        return -1;
    }
}

void forgetLocation(lua_State* L, Engine& e, const Location& loc, int* foundId)
{
    *foundId = -1;
    if (loc.hasFingerprint && (loc.what == 0 || loc.what == 1))
    {
        // A fingerprinted rule: drop it from the pending list, and from every
        // prototype it was already installed on.
        const bool upvalue = loc.what == 1;
        for (auto it = e.pendingRules.begin(); it != e.pendingRules.end(); ++it)
        {
            const PendingRule& pending = *it;
            if (pending.vpc)
                continue;
            const bool sameKind = upvalue ? (pending.rule.what == 1 || pending.rule.what == 3)
                                          : (pending.rule.what == 0 || pending.rule.what == 2);
            const bool sameSlot = !loc.localName.empty() ? pending.localName == loc.localName
                                                         : pending.rule.index == loc.index;
            const auto& a = pending.fp;
            const auto& b = loc.fp;
            const bool sameShape = a.sizecode == b.sizecode && a.maxstack == b.maxstack && a.params == b.params
                && a.vararg == b.vararg && a.nups == b.nups && a.sizek == b.sizek && a.sizep == b.sizep && a.name == b.name;
            if (!sameKind || !sameSlot || !sameShape)
                continue;
            *foundId = pending.rule.id;
            e.pendingRules.erase(it);
            break;
        }
        if (*foundId >= 0)
            for (auto& [proto, rules] : e.protoRules)
            {
                (void)proto;
                rules.erase(std::remove_if(rules.begin(), rules.end(), [&](const ProtoRule& r) { return r.id == *foundId; }),
                    rules.end());
            }
        return;
    }
    switch (loc.what)
    {
    case 0:
    case 1:
    {
        auto it = e.protoRules.find(loc.proto);
        if (it == e.protoRules.end())
            return;
        auto& rules = it->second;
        for (auto r = rules.begin(); r != rules.end(); ++r)
            if ((loc.what == 0 ? (r->what == 0 || r->what == 2) : (r->what == 1 || r->what == 3)) && r->index == loc.index)
            {
                *foundId = r->id;
                rules.erase(r);
                return;
            }
        return;
    }
    case 2:
    {
        const auto it = e.slotVregs.find(loc.key);
        if (it != e.slotVregs.end())
        {
            *foundId = it->second;
            e.slotVregs.erase(it);
        }
        return;
    }
    case 3:
    {
        const auto it = e.bufferVregs.find({loc.object, loc.offset});
        if (it != e.bufferVregs.end())
        {
            *foundId = it->second.second;
            e.bufferVregs.erase(it);
        }
        return;
    }
    case 4:
    {
        const auto it = e.upvalVregs.find(loc.key);
        if (it != e.upvalVregs.end())
        {
            *foundId = it->second;
            e.upvalVregs.erase(it);
        }
        return;
    }
    case 5:
    {
        *foundId = e.weakLookup(&loc.objectValue);
        if (*foundId >= 0 && e.weak)
        {
            TValue* slot = luaH_set(L, e.weak, &loc.objectValue);
            setnilvalue(slot);
        }
        return;
    }
    case 7:
    {
        const auto it = e.globalVregs.find(loc.global);
        if (it != e.globalVregs.end())
        {
            *foundId = it->second;
            e.globalVregs.erase(it);
        }
        return;
    }
    default:
        return;
    }
}

// The thread's state, with `cur` describing the instruction a handler is
// stopped on. While the engine tracks, it records that itself; otherwise -- or
// if the record is from an earlier instruction -- it is derived from the stack:
// the nearest Lua frame below the handler's own that is not debugger code.
ThreadState& apiThread(lua_State* L, Engine& e)
{
    ThreadState& ts = e.threadState(L);
    e.emitting(L, ts);
    CallInfo* stopped = nullptr;
    for (CallInfo* ci = L->ci; ci > L->base_ci; --ci)
    {
        if (!ttisfunction(ci->func))
            continue;
        Closure* cl = clvalue(ci->func);
        if (cl->isC || cl->l.p->memcat == kDebuggerMemoryCategory)
            continue;
        stopped = ci;
        break;
    }
    if (!stopped || !stopped->savedpc)
    {
        // the setup script, before the guest has a frame
        ts.cur.valid = false;
        return ts;
    }
    Closure* cl = clvalue(stopped->func);
    Proto* p = cl->l.p;
    const int pc = stopped->savedpc > p->code ? static_cast<int>(stopped->savedpc - 1 - p->code) : 0;
    const int depth = static_cast<int>(stopped - L->base_ci);
    if (ts.cur.valid && ts.cur.depth == depth && ts.cur.proto == p && ts.cur.pc == pc && ts.cur.closure == cl)
        return ts;
    ts.cur.reset();
    ts.cur.valid = true;
    ts.cur.depth = depth;
    ts.cur.baseOff = stopped->base - L->stack;
    ts.cur.pc = pc;
    ts.cur.proto = p;
    ts.cur.closure = cl;
    if (pc < p->sizecode)
    {
        ts.cur.insn = p->code[pc];
        ts.cur.opcode = LUAU_INSN_OP(ts.cur.insn);
        ts.cur.aux = Luau::getOpLength(static_cast<LuauOpcode>(ts.cur.opcode)) == 2 && pc + 1 < p->sizecode ? p->code[pc + 1] : 0;
    }
    ts.cur.rules = e.rulesFor(p);
    return ts;
}

// symbolic.accelerate(LX, on) -> was the level on.
int lAccelerate(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.accelerate");
    const bool previous = e.enabled;
    if (!lua_isnoneornil(L, 1))
    {
        DebuggerAllocationScope scope(L);
        e.enabled = lua_toboolean(L, 1) != 0;
        if (e.enabled)
        {
            e.buildBuiltins(L);
            debuggerEnsureStepping(L);
        }
        else if (previous)
        {
            // history lives while the engine is enabled
            e.clearHistory();
        }
    }
    lua_pushboolean(L, previous);
    return 1;
}

// symbolic.vcontext(LX, ...) / symbolic.vregs(LX, ...): the level, taken
// off the stack. LX one past the deepest level makes that level -- options and
// pure functions as L1's, its own T-sym, C-sym and history from now on -- and
// turns it on. (Its callback is symbolic.csymcb's.)
Engine& declarationLevel(lua_State* L, const char* routine)
{
    const int count = (engine(), static_cast<int>(levels().size()));
    if (lua_type(L, 1) != LUA_TNUMBER)
        luaL_error(L, "%s: expected (LX, ...): the VM level first, 1 being the outermost VM", routine);
    const double n = lua_tonumber(L, 1);
    if (n != std::floor(n) || n < 1 || n > count + 1)
        luaL_error(L, "%s: there is no level %s; the levels are 1..%d, and %d makes the next -- levels are made in order",
            routine, renderNumber(n).c_str(), count, count + 1);
    DebuggerAllocationScope scope(L);
    if (n == count + 1)
    {
        auto made = std::make_unique<Engine>();
        const Engine& base = *levels().front();
        made->vmLevel = count + 1;
        made->opt = base.opt;
        made->extraPure = base.extraPure;
        initLevel(L, *made);
        made->buildBuiltins(L);
        made->enabled = true;
        levels().push_back(std::move(made));
        debuggerEnsureStepping(L);
    }
    Engine& e = *levels()[static_cast<std::size_t>(n) - 1];
    lua_remove(L, 1);
    return e;
}

// *** symbolic.csymcb(LX, callback) -> the previous callback ***
//
// The callback for every C-symbolic event of level LX: called after each
// instruction whose work C-symbolized something there -- once that
// instruction's handlers, explorations and probes are done -- as
// callback(context, symbolic_data), with the context any handler gets. nil
// (or false) removes it. It is for nested VMs: the next level's register file
// and context live in this level's context, so this level's vwrites -- the
// container they wrote, the key, and the value about to be stored -- say
// exactly where to declare them.
int lCsymcb(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.csymcb");
    if (!lua_isnoneornil(L, 1) && !lua_isfunction(L, 1) && !(lua_isboolean(L, 1) && !lua_toboolean(L, 1)))
        luaL_error(L, "symbolic.csymcb: expected (LX, callback): a function, or nil to remove it -- not a %s", luaL_typename(L, 1));
    DebuggerAllocationScope scope(L);
    if (e.callbackRef != LUA_NOREF)
    {
        debuggerGetRef(L, e.callbackRef);
        debuggerUnref(L, e.callbackRef);
    }
    else
    {
        lua_pushnil(L);
    }
    e.callbackRef = lua_isfunction(L, 1) ? debuggerRef(L, 1) : LUA_NOREF;
    // only what comes from now on
    e.delivered = e.output.size();
    e.droppedDelivered = e.dropped;
    e.walks.clear();
    e.flushUnlinks();
    e.dropLive();
    return 1;
}

int lVcontext(lua_State* L)
{
    Engine& e = declarationLevel(L, "symbolic.vcontext");
    ThreadState& ts = apiThread(L, e);
    DebuggerAllocationScope scope(L);
    const int n = lua_gettop(L);
    for (int i = 1; i <= n; ++i)
    {
        const Location loc = parseLocation(L, i, e, ts, false);
        const bool vreg = loc.typed >= 0 ? loc.typed == 1 : (loc.what == 2 || loc.what == 3 || loc.what == 4 || loc.what == 6);
        lua_pushinteger(L, registerLocation(L, e, ts, loc, vreg));
    }
    return n;
}

int lVregs(lua_State* L)
{
    Engine& e = declarationLevel(L, "symbolic.vregs");
    ThreadState& ts = apiThread(L, e);
    DebuggerAllocationScope scope(L);
    const int n = lua_gettop(L);
    for (int i = 1; i <= n; ++i)
    {
        const Location loc = parseLocation(L, i, e, ts, true);
        if (loc.what == 5 && loc.typed < 0)
            luaL_error(L, "symbolic.vregs: argument %d is a whole container; use symbolic.vcontext, or {table, key}", i);
        lua_pushinteger(L, registerLocation(L, e, ts, loc, loc.typed >= 0 ? loc.typed == 1 : true));
    }
    return n;
}

// The registration at `from` moves to `to`, keeping its id and label; a nil
// `to` voids it. Shared by vregs_update and vcontext_update.
int moveRegistration(lua_State* L, Engine& e, ThreadState& ts, int fromIndex, int toIndex, const char* routine)
{
    const Location from = parseLocation(L, fromIndex, e, ts, true);
    const bool voiding = lua_isnoneornil(L, toIndex);
    Location to;
    if (!voiding)
        to = parseLocation(L, toIndex, e, ts, true);
    int id = -1;
    forgetLocation(L, e, from, &id);
    if (id < 0)
        luaL_error(L, "%s: the old location is not registered", routine);
    if (voiding)
        return id;
    // A global's default label is its name, so it follows a renamed global; a
    // label someone chose stays unless a new one is given.
    if (to.what == 7 && to.name == to.global && !(from.what == 7 && e.containers[id].label == from.global))
        to.name.clear();
    const bool asVreg = to.typed >= 0 ? to.typed == 1 : e.containers[id].kind != 0;
    registerLocation(L, e, ts, to, asVreg, id);
    return id;
}

int lVregsUpdate(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.vregs_update");
    ThreadState& ts = apiThread(L, e);
    DebuggerAllocationScope scope(L);
    lua_pushinteger(L, moveRegistration(L, e, ts, 1, 2, "symbolic.vregs_update"));
    return 1;
}

// symbolic.vcontext_update(type, old, new): vregs_update with each value
// wrapped as { type, value }. A register or upvalue value may be a table
// { n, proto = P }; nil as `new` voids the registration.
int lVcontextUpdate(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.vcontext_update");
    ThreadState& ts = apiThread(L, e);
    DebuggerAllocationScope scope(L);
    const std::string type = luaL_checkstring(L, 1);
    const bool numbered = type == "register" || type == "upvalue";
    const auto wrap = [&](int valueIndex) {
        lua_createtable(L, 2, 2);
        lua_pushstring(L, type.c_str());
        lua_rawseti(L, -2, 1);
        if (numbered && lua_istable(L, valueIndex))
        {
            lua_rawgeti(L, valueIndex, 1);
            lua_rawseti(L, -2, 2);
            lua_getfield(L, valueIndex, "proto");
            lua_setfield(L, -2, "proto");
            lua_getfield(L, valueIndex, "name");
            lua_setfield(L, -2, "name");
        }
        else
        {
            lua_pushvalue(L, valueIndex);
            lua_rawseti(L, -2, 2);
        }
    };
    if (lua_isnoneornil(L, 2))
        luaL_error(L, "symbolic.vcontext_update: expected (type, old, new)");
    wrap(2);
    const int from = lua_gettop(L);
    int to = 0;
    if (!lua_isnoneornil(L, 3))
    {
        wrap(3);
        to = lua_gettop(L);
    }
    else
    {
        lua_pushnil(L);
        to = lua_gettop(L);
    }
    lua_pushinteger(L, moveRegistration(L, e, ts, from, to, "symbolic.vcontext_update"));
    return 1;
}

int lForget(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.forget");
    ThreadState& ts = apiThread(L, e);
    const int n = lua_gettop(L);
    int removed = 0;
    for (int i = 1; i <= n; ++i)
    {
        int id = -1;
        forgetLocation(L, e, parseLocation(L, i, e, ts, true), &id);
        removed += id >= 0 ? 1 : 0;
    }
    lua_pushinteger(L, removed);
    return 1;
}

// symbolic.history(register [, limit]) -> string: from a handler, the history
// of a register of the stopped frame and of everything it came from, one line
// per register, table slot or buffer slot, each write as
// operation(inputs)[index]{references} -- the walk C-sym would take, as far
// back as `limit` entries (default 256). symbolic.history(table [, key [,
// limit]]) and symbolic.history(buffer [, bit [, limit]]) start from that
// object's slots instead (all of them, or the one named).
int lHistory(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.history");
    ThreadState& ts = apiThread(L, e);
    if (lua_istable(L, 1) || lua_isbuffer(L, 1))
    {
        const TValue* object = luaA_toobject(L, 1);
        const TValue* key = lua_isnoneornil(L, 2) ? nullptr : luaA_toobject(L, 2);
        const int limit = static_cast<int>(luaL_optinteger(L, 3, 256));
        DebuggerAllocationScope scope(L);
        const std::string text = e.objectHistoryText(L, ts, object, key, std::max(1, limit));
        lua_pushlstring(L, text.data(), text.size());
        return 1;
    }
    if (!ts.cur.valid)
        luaL_error(L, "symbolic.history: call it from a handler; it reads a register of the stopped frame");
    int reg = -1;
    if (lua_type(L, 1) == LUA_TSTRING)
    {
        // a local's name: its register at the stopped instruction
        const char* wanted = lua_tostring(L, 1);
        const Proto* p = ts.cur.proto;
        for (int i = 0; p && i < p->sizelocvars; ++i)
        {
            const LocVar& v = p->locvars[i];
            if (v.varname && std::strcmp(getstr(v.varname), wanted) == 0 && ts.cur.pc >= v.startpc && ts.cur.pc < v.endpc)
                reg = v.reg;
        }
        if (reg < 0)
            luaL_error(L, "symbolic.history: no local named '%s' is live at the stopped instruction", wanted);
    }
    else
    {
        reg = static_cast<int>(luaL_checkinteger(L, 1));
    }
    const int limit = static_cast<int>(luaL_optinteger(L, 2, 256));
    const std::string text = e.historyText(L, ts, reg, std::max(1, limit));
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

int lVpc(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.vpc");
    ThreadState& ts = apiThread(L, e);
    const Location loc = parseLocation(L, 1, e, ts, true);
    if (loc.what != 0 && loc.what != 1)
        luaL_error(L, "symbolic.vpc: expected a register number or {register|upvalue = n [, proto = fn]}");
    VpcRule rule;
    rule.what = loc.what;
    rule.index = loc.index;
    std::string vfuncLocal;
    if (!lua_isnoneornil(L, 2))
    {
        const Location vfunc = parseLocation(L, 2, e, ts, true);
        if (vfunc.what != 0 && vfunc.what != 1)
            luaL_error(L, "symbolic.vpc: the virtual-function location must be a register or an upvalue");
        rule.vfuncWhat = vfunc.what;
        rule.vfuncIndex = vfunc.index;
        vfuncLocal = vfunc.localName;
    }
    if (loc.hasFingerprint)
    {
        PendingRule pending;
        pending.fp = loc.fp;
        pending.vpc = true;
        pending.vpcRule = rule;
        pending.localName = loc.localName;
        pending.vfuncLocal = vfuncLocal;
        e.addPending(std::move(pending));
        lua_pushboolean(L, 1);
        return 1;
    }
    e.vpcRules[loc.proto] = rule;
    lua_pushboolean(L, 1);
    return 1;
}

int lSymbolize(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.symbolize");
    ThreadState& ts = apiThread(L, e);
    const int mode = static_cast<int>(luaL_checkinteger(L, 1));
    if (mode < 0 || mode > 4)
        luaL_error(L, "symbolic.symbolize: mode must be 0 (transparent), 1 (concrete), 2 (transparent, operands T-sym) or 3 (concrete, operands T-sym)");
    Current& cur = ts.cur;
    if (!cur.valid)
        luaL_error(L, "symbolic.symbolize: call it from a handler; there is no stopped instruction");
    const bool concreteNow = mode == 1 || mode == 3 || mode == 4;
    const bool operandsSym = mode >= 2;
    std::vector<Operand> ops;
    for (int reg : cur.reads)
    {
        Operand op;
        const std::ptrdiff_t slot = cur.baseOff + reg;
        if (operandsSym)
        {
            std::vector<Operand> none;
            op.sym = e.newNode(L, ts, Kind::Origin, std::move(none));
            e.nodes[op.sym].label = "R" + std::to_string(reg);
            if (slot >= 0 && slot < L->stacksize)
                e.nodes[op.sym].value = renderValue(L->stack + slot);
        }
        else
        {
            op.sym = e.slotSym(ts, L, slot);
            if (!op.sym && slot >= 0 && slot < L->stacksize)
                op.text = renderValue(L->stack + slot);
        }
        ops.push_back(std::move(op));
    }
    if (cur.event && e.nodes[cur.event].live)
    {
        Operand prior;
        prior.sym = cur.event;
        ops.push_back(prior);
    }
    const SymId id = e.newNode(L, ts, Kind::Origin, std::move(ops));
    e.nodes[id].label = "symbolize";
    // The instruction's destinations now carry it.
    if (cur.depth >= 0 && cur.depth < static_cast<int>(ts.pending.size()))
    {
        Pending& P = ts.pending[cur.depth];
        for (WriteRec& w : P.writes)
            w.sym = id;
        if (P.call)
        {
            P.callNode = id;
            P.explicitResults = false;
            P.luaCallee = false;
        }
    }
    cur.event = id;
    if (concreteNow)
        e.concretize(id);
    lua_pushinteger(L, static_cast<lua_Integer>(e.nodes[id].seq));
    return 1;
}

// symbolic.jcc(count) from a handler stopped on a conditional jump: explore
// its other side now, for up to `count` instructions.
// symbolic.jcc(count, nested_max): explore EVERY symbolic jump that way from
// now on (count 0 turns it off). nested_max counts the levels of jumps met on
// explored paths that are explored in turn: 0 explores the real run's jumps
// only, 1 also the jumps on those paths, and so on; past that a probe follows
// its jumps the way they go. From a handler on a jump it also explores that
// one.
// symbolic.vmexit() -> was it already in real mode. The VM has left virtual
// operation: from the guest's next instruction on, every instruction is a
// concrete event as it runs, and what it writes is indexed but never linked
// into history (see Engine::realMode). symbolic.vmenter() -> was it in real
// mode: back to symbolic operation, T-sym and history as before.
int lVmExit(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.vmexit");
    lua_pushboolean(L, e.realMode);
    e.realMode = true;
    return 1;
}

int lVmEnter(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.vmenter");
    lua_pushboolean(L, e.realMode);
    e.realMode = false;
    return 1;
}

// A nesting maximum (see nestIn): -1 none, 0 no limit, n levels; nil or
// nothing is -1.
int nestArgument(lua_State* L, int index, const char* routine, const char* name)
{
    if (lua_isnoneornil(L, index))
        return 0;
    const lua_Integer value = luaL_checkinteger(L, index);
    if (value < -1)
        luaL_error(L, "%s: %s is -1 (none), 0 (no limit) or a number of levels, not %d", routine, name, static_cast<int>(value));
    return nestIn(value);
}

// A callback argument: a function, or nil/false for none.
void callbackArgument(lua_State* L, int index, const char* routine, int& ref)
{
    if (!lua_isnoneornil(L, index) && !lua_isfunction(L, index) && !(lua_isboolean(L, index) && !lua_toboolean(L, index)))
        luaL_error(L, "%s: the callback is a function (or nil/false for none), not a %s", routine, luaL_typename(L, index));
    DebuggerAllocationScope scope(L);
    if (ref != LUA_NOREF)
        debuggerUnref(L, ref);
    ref = lua_isfunction(L, index) ? debuggerRef(L, index) : LUA_NOREF;
}

// symbolic.jcc(LX, limit, cb_nested_max, jcc_nested_max, vip_nested_max
// [, cb]): every symbolic jump of the run is explored from now on, `limit`
// instructions a path; on a path the jumps met are explored jcc_nested_max
// levels deep, the callbacks handed to C probed cb_nested_max levels deep and
// the writes to the VIP (symbolic.vip) explored vip_nested_max levels deep,
// with the same limit -- each maximum -1 none, 0 no limit, n levels. cb is
// asked before each exploration (Engine::askJccCallback); leaving it out
// removes the one the level had. (LX, limit, cb_nested_max, jcc_nested_max,
// cb) -- a function fifth -- is vip_nested_max left out: -1. The maxima read
// the new way in either form (0 was "none" before 2026-10-14; it is "no limit"
// now). symbolic.jcc(LX, limit) from a handler stopped on a conditional jump
// explores that one.
int lJcc(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.jcc");
    const int limit = static_cast<int>(luaL_optinteger(L, 1, 2000));
    const bool configure = lua_gettop(L) >= 2;
    if (configure)
    {
        e.opt.autojcc = std::max(0, limit);
        e.opt.jccCbNest = nestArgument(L, 2, "symbolic.jcc", "cb_nested_max");
        e.opt.jccNest = nestArgument(L, 3, "symbolic.jcc", "jcc_nested_max");
        const bool shortForm = lua_isfunction(L, 4);
        e.opt.jccVipNest = shortForm ? 0 : nestArgument(L, 4, "symbolic.jcc", "vip_nested_max");
        callbackArgument(L, shortForm ? 4 : 5, "symbolic.jcc", e.jccCallbackRef);
    }
    ThreadState& ts = apiThread(L, e);
    const bool onJump = ts.cur.valid && ts.cur.proto && jumpShape(ts.cur.proto->code, ts.cur.pc).conditional;
    if (onJump && e.enabled && limit > 0)
        ts.cur.exploreLimit = std::max(1, limit);
    if (configure)
    {
        lua_pushboolean(L, 1);
        return 1;
    }
    if (!e.enabled)
        luaL_error(L, "symbolic.jcc: level %d is off; call symbolic.accelerate(%d, true) first", e.vmLevel, e.vmLevel);
    if (!onJump)
    {
        lua_pushboolean(L, 0);
        lua_pushstring(L, "not stopped on a conditional jump");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

// symbolic.callbacks(LX, limit, cb_nested_max, jcc_nested_max, vip_nested_max
// [, cb]): every Lua function the program hands to a C function (Connect,
// hookfunction, sethook, task.*, ...) is run at once, on a thread of its own,
// for up to `limit` instructions (0 turns it off); inside it, the callbacks it
// registers are probed cb_nested_max levels deep, its jumps explored
// jcc_nested_max levels deep and its writes to the VIP vip_nested_max levels
// deep, with the same limit -- each -1 none, 0 no limit, n levels.
// cb(context, func) is asked first and returns what func is called with
// (Engine::probeCallback); leaving it out removes the one the level had.
// (LX, limit, cb_nested_max, jcc_nested_max, cb) is vip_nested_max left out,
// as symbolic.jcc takes it. Returns the previous limit.
int lCallbacks(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.callbacks");
    const int previous = e.opt.callbackCount;
    if (!lua_isnoneornil(L, 1))
        e.opt.callbackCount = std::max(0, static_cast<int>(luaL_checkinteger(L, 1)));
    if (lua_gettop(L) >= 2)
    {
        e.opt.callbackNest = nestArgument(L, 2, "symbolic.callbacks", "cb_nested_max");
        e.opt.callbackJccNest = nestArgument(L, 3, "symbolic.callbacks", "jcc_nested_max");
        const bool shortForm = lua_isfunction(L, 4);
        e.opt.callbackVipNest = shortForm ? 0 : nestArgument(L, 4, "symbolic.callbacks", "vip_nested_max");
        callbackArgument(L, shortForm ? 4 : 5, "symbolic.callbacks", e.callbacksCallbackRef);
    }
    lua_pushinteger(L, previous);
    return 1;
}

// symbolic.vip(LX, location, execute_limit, jcc_nested_max, callback_nested_max,
// vip_nested_max, callback) -> true: the level's VIP (Engine::Vip), in place
// of any it had. `location`: a register (its number, from a handler; {register
// = n, proto = fn}; {local = "name", proto = fn}), an upvalue ({upvalue = n,
// proto = fn}), a table slot ({table, key}) or a buffer's bytes ({buffer,
// offset, width}, little-endian, width 1 to 8). execute_limit: a path's
// instructions -- never unlimited; 0 turns the VIP off, as nil does. The
// maxima: -1 none, 0 no limit, n levels. symbolic.vip(LX, nil) or
// symbolic.vip(LX, location, 0) -> whether there was one: no VIP.
int lVip(lua_State* L)
{
    const char* routine = "symbolic.vip";
    Engine& e = levelArgument(L, routine);
    DebuggerAllocationScope scope(L);
    // nil, or an execute_limit of 0: off until it is named again with one
    // above 0 (owner, 2026-10-14) -> whether one was on
    if (lua_isnoneornil(L, 1) || (lua_type(L, 2) == LUA_TNUMBER && lua_tonumber(L, 2) == 0))
    {
        const bool had = e.vip.declared;
        e.removeVip(L);
        lua_pushboolean(L, had);
        return 1;
    }
    ThreadState& ts = apiThread(L, e);
    const Location loc = parseLocation(L, 1, e, ts, true);
    if (loc.hasFingerprint)
        luaL_error(L, "%s: name the function (proto = fn); a fingerprint is not taken here", routine);
    if (loc.what < 0 || loc.what > 3 || ((loc.what == 0 || loc.what == 1) && !loc.proto))
        luaL_error(L, "%s: the location is a register ({register|local = ..., proto = fn}, or a number from a handler), "
                      "{upvalue = n, proto = fn}, {table, key} or {buffer, offset, width}", routine);
    if (loc.what == 2 && !ttistable(&loc.objectValue))
        luaL_error(L, "%s: {table, key}: the first value is not a table", routine);
    if (loc.what == 2 && ttisnil(&loc.keyValue))
        luaL_error(L, "%s: {table, key}: the key is nil", routine);
    if (loc.what == 3 && (loc.width < 1 || loc.width > 8))
        luaL_error(L, "%s: {buffer, offset, width}: width is 1 to 8 bytes, not %d", routine, static_cast<int>(loc.width));
    if (lua_type(L, 2) != LUA_TNUMBER)
        luaL_error(L, "%s: execute_limit (argument 3) is a number of instructions", routine);
    const lua_Integer limit = lua_tointeger(L, 2);
    if (limit < 1)
        luaL_error(L, "%s: execute_limit is a number of instructions (0 turns it off), not %d: a path's instructions are never "
                      "unlimited", routine, static_cast<int>(limit));
    const int jcc = nestArgument(L, 3, routine, "jcc_nested_max");
    const int cb = nestArgument(L, 4, routine, "callback_nested_max");
    const int nest = nestArgument(L, 5, routine, "vip_nested_max");
    if (lua_isnone(L, 6))
        luaL_error(L, "%s: the callback (argument 7) is missing", routine);
    if (!lua_isfunction(L, 6))
        luaL_error(L, "%s: the callback (argument 7) is a function, not a %s", routine, luaL_typename(L, 6));

    e.removeVip(L);
    Engine::Vip& v = e.vip;
    v.declared = true;
    v.what = loc.what;
    v.proto = loc.proto;
    v.index = loc.index;
    v.startpc = loc.what == 0 ? loc.startpc : -1;
    v.endpc = loc.what == 0 ? loc.endpc : -1;
    v.key = loc.key;
    v.keyValue = loc.keyValue;
    v.offset = loc.offset;
    v.width = loc.what == 3 ? loc.width : 1;
    v.limit = static_cast<int>(std::min<lua_Integer>(limit, std::numeric_limits<int>::max()));
    v.jcc = jcc;
    v.cb = cb;
    v.nest = nest;
    v.callbackRef = debuggerRef(L, 6);
    // the table or buffer, and a collectable key, stay alive while they hold
    // the VIP
    const auto hold = [&](const TValue& value) {
        lua_checkstack(L, 1);
        setobj2s(L, L->top, &value);
        L->top++;
        const int ref = debuggerRef(L, -1);
        lua_pop(L, 1);
        return ref;
    };
    if (loc.what == 2 || loc.what == 3)
    {
        v.objectValue = loc.objectValue;
        v.objectRef = hold(loc.objectValue);
    }
    if (loc.what == 2 && iscollectable(&loc.keyValue))
        v.keyRef = hold(loc.keyValue);
    lua_pushboolean(L, 1);
    return 1;
}

int lOptions(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.options");
    Options& o = e.opt;
    if (lua_istable(L, 1))
    {
        const auto boolean = [&](const char* name, bool& field) {
            lua_getfield(L, 1, name);
            if (!lua_isnil(L, -1))
                field = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        };
        boolean("moves", o.moves);
        boolean("returns", o.returns);
        boolean("skipimpure", o.skipImpure);
        boolean("userdatareads", o.userdataReads);
        boolean("instances", o.instances);
        // *** HISTORY IS THE EXTRACTION; IT CANNOT BE TURNED OFF. *** Without
        // it nothing past a T-sym is recovered. It starts when the engine is
        // enabled and is cleared when it is disabled.
        lua_getfield(L, 1, "history");
        const bool historyOff = lua_isboolean(L, -1) && !lua_toboolean(L, -1);
        lua_pop(L, 1);
        if (historyOff)
            luaL_error(L, "symbolic.options: history cannot be turned off -- it is the extraction; it runs while the engine "
                          "is enabled (symbolic.accelerate) and is cleared when it is disabled");
        boolean("spill", o.spill);
        lua_getfield(L, 1, "calls");
        if (lua_isstring(L, -1))
        {
            const char* mode = lua_tostring(L, -1);
            if (std::strcmp(mode, "all") == 0)
                o.callMode = 2;
            else if (std::strcmp(mode, "symbolic") == 0)
                o.callMode = 1;
            else if (std::strcmp(mode, "c") == 0)
                o.callMode = 0;
            else
                luaL_error(L, "symbolic.options: calls must be \"c\", \"symbolic\" or \"all\"");
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "autojcc");
        if (lua_isnumber(L, -1))
            o.autojcc = static_cast<int>(lua_tointeger(L, -1));
        else if (lua_isboolean(L, -1))
            o.autojcc = lua_toboolean(L, -1) ? 2000 : 0;
        lua_pop(L, 1);
        const auto integer = [&](const char* name, int& field, int minimum) {
            lua_getfield(L, 1, name);
            if (lua_isnumber(L, -1))
                field = std::max(minimum, static_cast<int>(lua_tointeger(L, -1)));
            lua_pop(L, 1);
        };
        // nesting maxima as the API reads them: -1 none, 0 no limit, n levels
        const auto nest = [&](const char* name, int& field) {
            lua_getfield(L, 1, name);
            if (lua_isnumber(L, -1))
            {
                const lua_Integer value = lua_tointeger(L, -1);
                if (value < -1)
                    luaL_error(L, "symbolic.options: %s is -1 (none), 0 (no limit) or a number of levels", name);
                field = nestIn(value);
            }
            lua_pop(L, 1);
        };
        nest("jccnest", o.jccNest);
        nest("jcccbnest", o.jccCbNest);
        nest("jccvipnest", o.jccVipNest);
        integer("callbacks", o.callbackCount, 0);
        nest("callbacknest", o.callbackNest);
        nest("callbackjccnest", o.callbackJccNest);
        nest("callbackvipnest", o.callbackVipNest);
        lua_getfield(L, 1, "maxoutput");
        if (lua_isnumber(L, -1))
            o.maxOutput = static_cast<std::size_t>(std::max<lua_Integer>(0, lua_tointeger(L, -1)));
        lua_pop(L, 1);
        lua_getfield(L, 1, "rendermax");
        if (lua_isnumber(L, -1))
            gQuoteLimit = static_cast<std::size_t>(std::max<lua_Integer>(16, lua_tointeger(L, -1)));
        lua_pop(L, 1);
        lua_getfield(L, 1, "maxhistory");
        if (lua_isnumber(L, -1))
            o.maxHistory = static_cast<std::uint32_t>(lua_tointeger(L, -1));
        lua_pop(L, 1);
        lua_getfield(L, 1, "pathmemory");
        if (lua_isnumber(L, -1))
            o.pathMemory = static_cast<std::uint64_t>(std::max<double>(0, lua_tonumber(L, -1)));
        lua_pop(L, 1);
        lua_getfield(L, 1, "horizon");
        if (lua_isnumber(L, -1))
            o.horizon = static_cast<std::uint64_t>(std::max<lua_Integer>(0, lua_tointeger(L, -1)));
        lua_pop(L, 1);
        lua_getfield(L, 1, "memory");
        if (lua_isnumber(L, -1))
            o.memory = static_cast<std::uint64_t>(std::max<double>(0, lua_tonumber(L, -1)));
        lua_pop(L, 1);
        lua_getfield(L, 1, "spillsegment");
        if (lua_isnumber(L, -1))
            o.spillSegment = static_cast<std::uint64_t>(std::max<double>(4096, lua_tonumber(L, -1)));
        lua_pop(L, 1);
        const auto bytes = [&](const char* name, std::uint64_t& field, double least) {
            lua_getfield(L, 1, name);
            if (lua_isnumber(L, -1))
                field = static_cast<std::uint64_t>(std::max<double>(least, lua_tonumber(L, -1)));
            lua_pop(L, 1);
        };
        bytes("readin", o.readIn, 4096);
        bytes("writebuffer", o.writeBuffer, 4096);
        bytes("outputwritebuffer", o.outputWriteBuffer, 0);
        bytes("outputmemory", o.outputMemory, 4096);
        bytes("outputsegment", o.outputSegment, 4096);
        bytes("outputreadin", o.outputReadIn, 4096);
        lua_getfield(L, 1, "spilldir");
        if (lua_isstring(L, -1))
            o.spillDir = lua_tostring(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 1, "maxexplorations");
        if (lua_isnumber(L, -1))
            o.maxExplorations = static_cast<std::size_t>(lua_tointeger(L, -1));
        lua_pop(L, 1);
        // a fresh T-symbol's limits (TsymState): 0 (or math.huge) is no limit
        const auto tsymLimit = [&](const char* name, std::uint32_t& field) {
            lua_getfield(L, 1, name);
            if (!lua_isnil(L, -1))
            {
                const double v = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : -1;
                if (!(v >= 0) || (v != std::floor(v) && !std::isinf(v)))
                    luaL_error(L, "symbolic.options: %s is a whole number >= 0 (0: no limit)", name);
                field = v >= static_cast<double>(kNoTsymLimit) ? 0 : static_cast<std::uint32_t>(v);
            }
            lua_pop(L, 1);
        };
        tsymLimit("tsym_transfers", o.tsymTransfers);
        tsymLimit("tsym_csymlimit", o.tsymCsyms);
        lua_getfield(L, 1, "tracepaths");
        if (lua_isnumber(L, -1))
            o.tracePaths = static_cast<int>(lua_tointeger(L, -1));
        else if (lua_isboolean(L, -1))
            o.tracePaths = lua_toboolean(L, -1) ? 256 : 0;
        lua_pop(L, 1);
        lua_getfield(L, 1, "only");
        if (lua_istable(L, -1) || (lua_isboolean(L, -1) && !lua_toboolean(L, -1)))
        {
            // the set is replaced; `only = false` (or {}) clears it
            e.onlyVfuncs.clear();
            if (e.onlyRef != LUA_NOREF)
                debuggerUnref(L, e.onlyRef);
            e.onlyRef = LUA_NOREF;
            if (lua_istable(L, -1))
            {
                DebuggerAllocationScope scope(L);
                const int t = lua_gettop(L);
                lua_createtable(L, 0, 0); // what holds them: the debugger's
                const int held = lua_gettop(L);
                for (int i = 1;; ++i)
                {
                    lua_rawgeti(L, t, i);
                    if (lua_isnil(L, -1))
                    {
                        lua_pop(L, 1);
                        break;
                    }
                    if (iscollectable(luaA_toobject(L, -1)))
                    {
                        e.onlyVfuncs.insert(luaA_toobject(L, -1)->value.gc);
                        lua_rawseti(L, held, i);
                    }
                    else
                    {
                        lua_pop(L, 1);
                    }
                }
                e.onlyRef = debuggerRef(L, held);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "pure");
        if (lua_istable(L, -1))
        {
            const int t = lua_gettop(L);
            for (int i = 1;; ++i)
            {
                lua_rawgeti(L, t, i);
                if (lua_isnil(L, -1))
                {
                    lua_pop(L, 1);
                    break;
                }
                if (lua_iscfunction(L, -1))
                    e.extraPure.insert(lua_tocfunction(L, -1));
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }
    DebuggerAllocationScope scope(L);
    lua_createtable(L, 0, 10);
    lua_pushboolean(L, o.moves);
    lua_setfield(L, -2, "moves");
    lua_pushboolean(L, o.returns);
    lua_setfield(L, -2, "returns");
    lua_pushstring(L, o.callMode == 2 ? "all" : o.callMode == 1 ? "symbolic" : "c");
    lua_setfield(L, -2, "calls");
    lua_pushinteger(L, o.autojcc);
    lua_setfield(L, -2, "autojcc");
    lua_pushinteger(L, nestOut(o.jccNest));
    lua_setfield(L, -2, "jccnest");
    lua_pushinteger(L, nestOut(o.jccCbNest));
    lua_setfield(L, -2, "jcccbnest");
    lua_pushinteger(L, nestOut(o.jccVipNest));
    lua_setfield(L, -2, "jccvipnest");
    lua_pushinteger(L, o.callbackCount);
    lua_setfield(L, -2, "callbacks");
    lua_pushinteger(L, nestOut(o.callbackNest));
    lua_setfield(L, -2, "callbacknest");
    lua_pushinteger(L, nestOut(o.callbackJccNest));
    lua_setfield(L, -2, "callbackjccnest");
    lua_pushinteger(L, nestOut(o.callbackVipNest));
    lua_setfield(L, -2, "callbackvipnest");
    lua_pushboolean(L, o.skipImpure);
    lua_setfield(L, -2, "skipimpure");
    lua_pushboolean(L, o.userdataReads);
    lua_setfield(L, -2, "userdatareads");
    lua_pushboolean(L, o.instances);
    lua_setfield(L, -2, "instances");
    lua_pushnumber(L, static_cast<double>(o.horizon));
    lua_setfield(L, -2, "horizon");
    lua_pushnumber(L, static_cast<double>(o.memory));
    lua_setfield(L, -2, "memory");
    lua_pushboolean(L, o.spill);
    lua_setfield(L, -2, "spill");
    lua_pushnumber(L, static_cast<double>(o.spillSegment));
    lua_setfield(L, -2, "spillsegment");
    lua_pushnumber(L, static_cast<double>(o.readIn));
    lua_setfield(L, -2, "readin");
    lua_pushnumber(L, static_cast<double>(o.writeBuffer));
    lua_setfield(L, -2, "writebuffer");
    lua_pushnumber(L, static_cast<double>(o.outputWriteBuffer));
    lua_setfield(L, -2, "outputwritebuffer");
    lua_pushnumber(L, static_cast<double>(o.outputMemory));
    lua_setfield(L, -2, "outputmemory");
    lua_pushnumber(L, static_cast<double>(o.outputSegment));
    lua_setfield(L, -2, "outputsegment");
    lua_pushnumber(L, static_cast<double>(o.outputReadIn));
    lua_setfield(L, -2, "outputreadin");
    lua_pushstring(L, o.spillDir.c_str());
    lua_setfield(L, -2, "spilldir");
    lua_pushnumber(L, static_cast<double>(o.maxOutput));
    lua_setfield(L, -2, "maxoutput");
    lua_pushnumber(L, static_cast<double>(gQuoteLimit));
    lua_setfield(L, -2, "rendermax");
    lua_pushinteger(L, static_cast<int>(e.onlyVfuncs.size()));
    lua_setfield(L, -2, "only");
    lua_pushnumber(L, static_cast<double>(o.maxHistory));
    lua_setfield(L, -2, "maxhistory");
    lua_pushnumber(L, static_cast<double>(o.pathMemory));
    lua_setfield(L, -2, "pathmemory");
    lua_pushnumber(L, static_cast<double>(o.maxExplorations));
    lua_setfield(L, -2, "maxexplorations");
    lua_pushnumber(L, static_cast<double>(o.tsymTransfers));
    lua_setfield(L, -2, "tsym_transfers");
    lua_pushnumber(L, static_cast<double>(o.tsymCsyms));
    lua_setfield(L, -2, "tsym_csymlimit");
    return 1;
}

void pushEntryInfo(lua_State* L, const Engine& e, const Entry& entry)
{
    lua_createtable(L, 0, 24);
    lua_pushnumber(L, static_cast<double>(entry.seq));
    lua_setfield(L, -2, "seq");
    lua_pushstring(L, kindName(entry.kind));
    lua_setfield(L, -2, "kind");
    lua_pushstring(L, opcodeName(entry.opcode));
    lua_setfield(L, -2, "opcode");
    lua_pushinteger(L, entry.pc);
    lua_setfield(L, -2, "pc");
    lua_pushstring(L, address(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(entry.address))).c_str());
    lua_setfield(L, -2, "address");
    lua_pushinteger(L, entry.line);
    lua_setfield(L, -2, "line");
    lua_pushstring(L, address(entry.proto).c_str());
    lua_setfield(L, -2, "proto");
    lua_pushnumber(L, static_cast<double>(entry.frame));
    lua_setfield(L, -2, "frame");
    // which thread's output table it is in (symbolic.decompile's index)
    lua_pushinteger(L, static_cast<lua_Integer>(entry.thread));
    lua_setfield(L, -2, "thread");
    // T-sym: a value the virtual program computed. A history entry is how a
    // concrete operand of something emitted came to be.
    lua_pushboolean(L, entry.kind != Kind::History);
    lua_setfield(L, -2, "virtual");
    if (entry.dest >= 0)
    {
        lua_pushstring(L, ("R" + std::to_string(entry.dest)).c_str());
        lua_setfield(L, -2, "dest");
        lua_pushinteger(L, entry.destVersion);
        lua_setfield(L, -2, "version");
    }
    if (entry.object)
    {
        // a write of a table or buffer slot: the object, the slot (T3[13];
        // a buffer's is the first bit it wrote, B4[96]) and its index there
        const std::string object = e.objectName(entry.object);
        lua_pushstring(L, object.c_str());
        lua_setfield(L, -2, "object");
        lua_pushstring(L, (object + "[" + entry.slot + "]").c_str());
        lua_setfield(L, -2, "slot");
        lua_pushinteger(L, entry.objectVersion);
        lua_setfield(L, -2, "slotversion");
    }
    if (entry.hasVpc)
    {
        lua_pushnumber(L, entry.vpc);
        lua_setfield(L, -2, "vpc");
    }
    if (entry.vfunc)
    {
        lua_pushstring(L, address(entry.vfunc).c_str());
        lua_setfield(L, -2, "vfunc");
        // the activation of the frame the vpc rule matched (its frame serial)
        lua_pushnumber(L, static_cast<double>(entry.vframe));
        lua_setfield(L, -2, "vframe");
    }
    lua_createtable(L, static_cast<int>(entry.operands.size()), 0);
    int depIndex = 0;
    lua_createtable(L, static_cast<int>(entry.operands.size()), 0);
    for (std::size_t i = 0; i < entry.operands.size(); ++i)
    {
        lua_createtable(L, 0, 4);
        if (entry.operands[i].first)
        {
            lua_pushnumber(L, static_cast<double>(entry.operands[i].first));
            lua_setfield(L, -2, "seq");
            if (i < entry.parts.size() && entry.parts[i])
            {
                lua_pushinteger(L, entry.parts[i] + 1);
                lua_setfield(L, -2, "result");
            }
            lua_pushnumber(L, static_cast<double>(entry.operands[i].first));
            lua_rawseti(L, -4, ++depIndex);
        }
        else
        {
            lua_pushstring(L, entry.operands[i].second.c_str());
            lua_setfield(L, -2, "value");
        }
        if (i < entry.hist.size())
        {
            const Entry::HistRef& ref = entry.hist[i];
            if (ref.seq)
            {
                // the history entry the concrete value came from
                lua_pushnumber(L, static_cast<double>(ref.seq));
                lua_setfield(L, -2, "history");
                lua_pushnumber(L, static_cast<double>(ref.seq));
                lua_rawseti(L, -4, ++depIndex);
            }
            if (ref.reg >= 0)
            {
                lua_pushstring(L, ("R" + std::to_string(ref.reg)).c_str());
                lua_setfield(L, -2, "register");
                if (ref.version >= 0)
                {
                    lua_pushinteger(L, ref.version);
                    lua_setfield(L, -2, "version");
                }
            }
            if (ref.role == 1)
            {
                // an object slot read: T1[12], at the index of its write
                lua_pushstring(L, entry.operands[i].second.c_str());
                lua_setfield(L, -2, "slot");
                if (ref.version >= 0)
                {
                    lua_pushinteger(L, ref.version);
                    lua_setfield(L, -2, "version");
                }
            }
        }
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    lua_setfield(L, -3, "operands");
    lua_setfield(L, -2, "deps");
    if (!entry.label.empty())
    {
        lua_pushstring(L, entry.label.c_str());
        lua_setfield(L, -2, entry.kind == Kind::VRead || entry.kind == Kind::VWrite ? "vreg" : "label");
    }
    if (entry.kind == Kind::VRead || entry.kind == Kind::VWrite)
    {
        // The context it read or wrote -- the table or buffer itself, while it
        // lives -- and the slot's key: what declaring something found there at
        // the next level takes (an inner VM's context lives in the outer's).
        if (e.containerObjects && entry.container >= 0)
        {
            const TValue* object = luaH_getnum(e.containerObjects, entry.container + 1);
            if (!ttisnil(object))
            {
                luaC_threadbarrier(L);
                setobj2s(L, L->top, object);
                L->top++;
                lua_setfield(L, -2, "object");
            }
        }
        std::uint8_t keyKind = entry.keyKind;
        double keyNumber = entry.keyNumber;
        const std::string* keyText = &entry.keyText;
        if (!keyKind && entry.container >= 0 && entry.container < static_cast<int>(e.containers.size()))
        {
            const Container& c = e.containers[static_cast<std::size_t>(entry.container)];
            keyKind = c.keyKind;
            keyNumber = c.keyNumber;
            keyText = &c.keyText;
        }
        if (keyKind == 1)
            lua_pushnumber(L, keyNumber);
        else if (keyKind == 3)
            lua_pushlstring(L, keyText->data(), keyText->size());
        else if (keyKind == 4)
            lua_pushboolean(L, keyNumber != 0);
        if (keyKind == 1 || keyKind == 3 || keyKind == 4)
            lua_setfield(L, -2, "key");
    }
    if (!entry.value.empty())
    {
        lua_pushstring(L, entry.value.c_str());
        lua_setfield(L, -2, "value");
    }
    if (entry.container >= 0)
    {
        lua_pushinteger(L, entry.container);
        lua_setfield(L, -2, "container");
    }
    if (entry.kind == Kind::Jcc)
    {
        if (entry.taken >= 0)
        {
            lua_pushboolean(L, entry.taken == 1);
            lua_setfield(L, -2, "taken");
        }
        lua_pushinteger(L, entry.target);
        lua_setfield(L, -2, "target");
        lua_pushinteger(L, entry.fallthrough);
        lua_setfield(L, -2, "fallthrough");
    }
    if (entry.calleeFrame)
    {
        lua_pushnumber(L, static_cast<double>(entry.calleeFrame));
        lua_setfield(L, -2, "calleeframe");
    }
    if (entry.flags & kReal)
    {
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, "real");
    }
    if (entry.flags & kSpeculative)
    {
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, "speculative");
        lua_pushnumber(L, static_cast<double>(entry.exploration));
        lua_setfield(L, -2, "exploration");
    }
    if (entry.flags & kPlumbing)
    {
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, "plumbing");
    }
    if (entry.flags & kSkipped)
    {
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, "skipped");
    }
    if (entry.flags & kHostStore)
    {
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, "hoststore");
    }
    if (entry.root)
    {
        // the C-symbolic event itself; the others are its history
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, "event");
    }
    if (entry.inverted)
    {
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, "inverted");
    }
    // an SC-symbolic event's entry: its id, and whether it is still a shadow
    // (symbolic.decompile leaves those out)
    if (!e.scBySeq.empty())
        if (const auto sc = e.scBySeq.find(entry.seq); sc != e.scBySeq.end())
        {
            lua_pushinteger(L, static_cast<int>(sc->second));
            lua_setfield(L, -2, "sc");
            lua_pushboolean(L, !e.scEvents[sc->second - 1].converted);
            lua_setfield(L, -2, "shadow");
        }
}

void pushEntry(lua_State* L, const Engine& e, const Entry& entry, int format)
{
    lua_createtable(L, 2, 0);
    pushEntryInfo(L, e, entry);
    lua_rawseti(L, -2, 1);
    if (format == 0)
    {
        const bool twoWords = Luau::getOpLength(static_cast<LuauOpcode>(entry.opcode)) == 2;
        lua_createtable(L, twoWords ? 8 : 4, 0);
        for (int i = 0; i < 4; ++i)
        {
            lua_pushinteger(L, (entry.insn >> (8 * i)) & 0xff);
            lua_rawseti(L, -2, i + 1);
        }
        if (twoWords)
            for (int i = 0; i < 4; ++i)
            {
                lua_pushinteger(L, (entry.aux >> (8 * i)) & 0xff);
                lua_rawseti(L, -2, i + 5);
            }
    }
    else
    {
        lua_pushstring(L, entry.text.c_str());
    }
    lua_rawseti(L, -2, 2);
}

int lSymbolized(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.symbolized");
    const int format = static_cast<int>(luaL_optinteger(L, 1, 1));
    const std::size_t from = static_cast<std::size_t>(std::max<lua_Integer>(1, luaL_optinteger(L, 2, 1)));
    // `count`: at most that many, so a large output can be read a page at a
    // time -- every entry handed out is a Lua table of its own, and the whole
    // of a run of millions is gigabytes of them
    const lua_Integer most = luaL_optinteger(L, 3, -1);
    DebuggerAllocationScope scope(L);
    std::size_t count = from <= e.output.size() ? e.output.size() - from + 1 : 0;
    if (most >= 0)
        count = std::min<std::size_t>(count, static_cast<std::size_t>(most));
    lua_createtable(L, static_cast<int>(std::min<std::size_t>(count, 1u << 24)), 0);
    int written = 0;
    for (std::size_t i = from - 1; i < from - 1 + count; ++i)
    {
        pushEntry(L, e, *e.output[i], format);
        lua_rawseti(L, -2, ++written);
    }
    return 1;
}

// ------------------------------------------------------------ decompile

bool isStatement(const Entry& e)
{
    // real mode: every instruction is one
    if (e.flags & kReal)
        return true;
    switch (e.kind)
    {
    case Kind::VWrite:
    case Kind::Call:
    case Kind::Jcc:
    case Kind::Return:
    case Kind::Origin:
        return !(e.flags & kPlumbing);
    case Kind::Store:
        return (e.flags & kHostStore) != 0;
    case Kind::VJump:
        return true;
    default:
        return false;
    }
}

// One thread's output table: the indices of its entries in the whole output,
// in the order they were made, each read back through the output (and its
// read-in region) when it is used -- never the thread's entries all at once.
class ThreadLog
{
public:
    explicit ThreadLog(const EntryLog* output = nullptr)
        : output_(output)
    {
    }
    void push_back(std::size_t index) { indices_.push_back(index); }
    std::size_t size() const { return indices_.size(); }
    bool empty() const { return indices_.empty(); }
    EntryPtr operator[](std::size_t i) const { return (*output_)[indices_[i]]; }
    EntryPtr at(std::size_t i) const { return (*output_)[indices_.at(i)]; }

private:
    const EntryLog* output_;
    std::vector<std::size_t> indices_;
};

struct Renderer
{
    Engine& e;
    const ThreadLog& log;
    std::unordered_map<std::uint64_t, std::size_t> bySeq;
    std::unordered_map<std::uint64_t, int> uses;
    std::unordered_map<std::string, int> functionNames; // vfunc address -> V number

    Renderer(Engine& engine, const ThreadLog& entries)
        : e(engine)
        , log(entries)
    {
        for (std::size_t i = 0; i < log.size(); ++i)
        {
            bySeq[log[i]->seq] = i;
            for (const auto& operand : log[i]->operands)
                if (operand.first)
                    ++uses[operand.first];
        }
    }

    // A call used exactly once is written where it is used.
    bool inlined(const Entry& n) const
    {
        if (n.kind != Kind::Call)
            return false;
        const auto it = uses.find(n.seq);
        return it != uses.end() && it->second == 1;
    }

    // A vreg of another virtual function's activation, e.g. a captured
    // variable a closure writes through its upvalue proxy: vfunc:<addr>.Stk[0],
    // which names() turns into V6.Stk[0].
    static std::string qualified(const Entry& n)
    {
        if (n.owner && n.vfunc && n.owner != n.vfunc)
            return "vfunc:" + address(n.owner) + "." + n.label;
        return n.label;
    }

    static std::string callName(const Entry& n)
    {
        return "r" + (n.hasVpc ? renderNumber(n.vpc) : std::to_string(n.seq)) + "_" + std::to_string(n.pc);
    }

    // vfunc:<address> -> V<n>
    std::string names(std::string text) const
    {
        std::size_t at = 0;
        while ((at = text.find("vfunc:", at)) != std::string::npos)
        {
            const std::string addr = text.substr(at + 6, 16);
            const auto found = functionNames.find(addr);
            const std::string name = found != functionNames.end() ? "V" + std::to_string(found->second) : "V?" + addr;
            text.replace(at, 6 + addr.size(), name);
            at += name.size();
        }
        return text;
    }
};

// =================================================================== decompile

// *** symbolic.decompile(): THE VIRTUAL PROGRAM, AS LUAU. ***
//
// A VM has no call depth. Everything is one dispatch loop, and a virtual call
// only moves the virtual pc to the start of the callee, so the program's
// structure is rebuilt AFTER the run, from the log alone (owner, 2026-10-11):
//
//   - The log is every emitted entry in execution order; each is one
//     instruction (history entries are not). A statement -- a vwrite, a call,
//     a jcc, a return -- together with the instructions made for it since the
//     statement before it is one step, weighing that many instructions.
//   - FUNCTIONS: a block of `minblock` (20) or more instructions that occurs
//     two or more times exactly the same is a function. It is printed once,
//     and every occurrence -- the printed one too -- becomes a call to it.
//     What the block reads from before it are its parameters; what is read
//     from it after it are its results. A block never starts with a jcc: one
//     just before the function's code stays above the call.
//   - LOOPS: the same block repeated back to back with a jcc splitting the
//     copies is one loop, `repeat ... until`, on that jcc's registers.
//   - JCCS: a symbolic jump may be the VM's own (an opaque predicate) or the
//     program's, and nothing tells the two apart, so the run's side is not an
//     `if`: it simply goes on. The side it did not take, when that was
//     explored, is `if not (<what the jcc evaluated to>) then <the code that
//     ran there> end` after a comment saying it is a jcc evaluation up to the
//     limit, nested as the explorations nested; an unexplored jump is a
//     comment saying where the run went.
//   - "Exactly the same" is the same operations on the same virtual registers
//     and constants; the values flowing in may differ.
//   - A callback handed to C is the function its probe ran.
//
// Nothing is merged by address, and nothing uses the call depth.
//
// The statements are built as decompiler AST, so the embedded decompiler
// declares the locals and formats the result.

namespace ast = medal;

std::string sanitizeIdentifier(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (char c : text)
        out += (std::isalnum(static_cast<unsigned char>(c)) || c == '_') ? c : '_';
    while (out.find("__") != std::string::npos)
        out.replace(out.find("__"), 2, "_");
    while (!out.empty() && out.back() == '_')
        out.pop_back();
    if (out.empty() || std::isdigit(static_cast<unsigned char>(out[0])))
        out = "v_" + out;
    if (!ast::isValidIdentifier(out))
        out = "v_" + out;
    return out;
}

// The engine's rendering of a string: "..." with \" \\ \n \r \t and \ddd
// escapes, and ".." after the closing quote when it was cut short.
std::optional<std::string> parseQuoted(const std::string& text)
{
    if (text.size() < 2 || text.front() != '"')
        return std::nullopt;
    std::size_t close = text.size() - 1;
    if (text.size() >= 4 && text.compare(text.size() - 3, 3, "\"..") == 0)
        close = text.size() - 3;
    if (close == 0 || text[close] != '"')
        return std::nullopt;
    std::string out;
    for (std::size_t i = 1; i < close; ++i)
    {
        const char c = text[i];
        if (c != '\\' || i + 1 >= close)
        {
            out += c;
            continue;
        }
        const char next = text[++i];
        switch (next)
        {
        case 'n':
            out += '\n';
            break;
        case 'r':
            out += '\r';
            break;
        case 't':
            out += '\t';
            break;
        default:
            if (std::isdigit(static_cast<unsigned char>(next)))
            {
                int value = next - '0';
                for (int digits = 1; digits < 3 && i + 1 < close && std::isdigit(static_cast<unsigned char>(text[i + 1])); ++digits)
                    value = value * 10 + (text[++i] - '0');
                out += static_cast<char>(value & 0xff);
            }
            else
                out += next; // \" and \\ and anything else: the character itself
        }
    }
    return out;
}

std::uint64_t mixHash(std::uint64_t h, std::uint64_t v)
{
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdULL;
}

std::uint64_t textHash(const std::string& text)
{
    std::uint64_t h = 1469598103934665603ULL;
    for (const unsigned char c : text)
    {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

// Suffix array by prefix doubling with a counting sort: O(n log n).
std::vector<int> suffixArray(const std::vector<std::uint32_t>& text)
{
    const int n = static_cast<int>(text.size());
    std::vector<int> sa(n), rank(n), next(n), second(n), count;
    for (int i = 0; i < n; ++i)
        sa[i] = i;
    std::sort(sa.begin(), sa.end(), [&](int a, int b) { return text[a] < text[b]; });
    if (n == 0)
        return sa;
    rank[sa[0]] = 0;
    for (int i = 1; i < n; ++i)
        rank[sa[i]] = rank[sa[i - 1]] + (text[sa[i]] != text[sa[i - 1]] ? 1 : 0);
    for (int k = 1; rank[sa[n - 1]] < n - 1 && k < n; k <<= 1)
    {
        int at = 0;
        for (int i = n - k; i < n; ++i)
            second[at++] = i;
        for (int i = 0; i < n; ++i)
            if (sa[i] >= k)
                second[at++] = sa[i] - k;
        count.assign(static_cast<std::size_t>(rank[sa[n - 1]]) + 1, 0);
        for (int i = 0; i < n; ++i)
            ++count[rank[i]];
        for (std::size_t c = 1; c < count.size(); ++c)
            count[c] += count[c - 1];
        for (int i = n - 1; i >= 0; --i)
            sa[--count[rank[second[i]]]] = second[i];
        next[sa[0]] = 0;
        for (int i = 1; i < n; ++i)
        {
            const int a = sa[i - 1];
            const int b = sa[i];
            const int ra = a + k < n ? rank[a + k] : -1;
            const int rb = b + k < n ? rank[b + k] : -1;
            next[b] = next[a] + (rank[a] != rank[b] || ra != rb ? 1 : 0);
        }
        rank.swap(next);
    }
    return sa;
}

// lcp[i]: how many tokens the suffixes at sa[i - 1] and sa[i] share (Kasai).
std::vector<int> lcpArray(const std::vector<std::uint32_t>& text, const std::vector<int>& sa)
{
    const int n = static_cast<int>(text.size());
    std::vector<int> rank(n), lcp(n, 0);
    for (int i = 0; i < n; ++i)
        rank[sa[i]] = i;
    int h = 0;
    for (int i = 0; i < n; ++i)
    {
        if (rank[i] == 0)
        {
            h = 0;
            continue;
        }
        const int j = sa[rank[i] - 1];
        while (i + h < n && j + h < n && text[i + h] == text[j + h])
            ++h;
        lcp[rank[i]] = h;
        if (h > 0)
            --h;
    }
    return lcp;
}

class Decompiler
{
public:
    Decompiler(Engine& engine, int minBlock, const ThreadLog& entries, std::size_t thread)
        : e(engine)
        , log(entries)
        , r(engine, entries)
        , minBlock(static_cast<std::uint64_t>(std::max(1, minBlock)))
        , threadNumber(thread)
    {
    }

    std::string run();
    // The reconstruction run() decompiled, as Luau assembly (after run()).
    std::string assembly();

private:
    // One step of a sequence: a statement with the instructions made for it,
    // or a loop standing for all of its iterations.
    struct Item
    {
        bool loop = false;
        std::size_t index = 0; // log index, or the loop's number
        std::uint32_t token = 0;
        std::uint64_t weight = 0; // instructions
    };
    // The run's statements, an explored path's, or the first iteration of a
    // loop.
    struct Sequence
    {
        std::vector<Item> items;
        std::uint64_t exploration = 0;
        bool loopBody = false;
        // the item it hangs off: a loop's, or the jcc / call a probe ran from
        int hostSequence = -1;
        std::size_t hostItem = 0;
        bool printed = false;
        std::size_t globalStart = 0;
    };
    struct Loop
    {
        int body = -1;
        std::vector<Item> covered; // every iteration, as the run went
        std::size_t iterations = 0;
        std::size_t control = 0; // log index of the first iteration's splitting jcc
        std::uint64_t lastSeq = 0;
    };
    struct Value
    {
        std::uint64_t seq = 0;
        std::uint16_t part = 0;
        std::string text;
    };
    struct Occurrence
    {
        int function = -1;
        int sequence = -1;
        std::size_t begin = 0;
        std::size_t end = 0;
        int parent = -1;        // the occurrence around it in its own sequence
        int logicalParent = -1; // ... or around the item its sequence hangs off
        bool printed = false;   // the copy its function is printed from
        std::uint64_t lo = 0;   // the seqs it owns: (lo, hi]
        std::uint64_t hi = 0;
        int call = 0;
        std::vector<std::size_t> statements; // log indices, every loop iteration included
        // Against the printed copy: what this copy passes for each entry from
        // before the block, the constants it has where the printed copy has
        // others, and which of its entries is which of the printed copy's.
        std::map<std::pair<std::uint64_t, std::uint16_t>, Value> external;
        std::map<std::pair<std::uint64_t, int>, Value> slots;
        std::unordered_map<std::uint64_t, std::uint64_t> toPrinted;
    };
    // A parameter: an entry from before the block (operand -1), or an operand
    // that is a different constant in another copy.
    struct ParamKey
    {
        std::uint64_t seq = 0;
        std::uint16_t part = 0;
        int operand = -1;
        bool operator<(const ParamKey& other) const
        {
            return std::tie(seq, part, operand) < std::tie(other.seq, other.part, other.operand);
        }
    };
    struct Function
    {
        std::vector<int> occurrences; // [0] is the printed one
        std::vector<ParamKey> params;
        std::map<ParamKey, ast::RcLocal> paramLocals;
        std::vector<std::pair<std::uint64_t, std::uint16_t>> returns;
        std::map<std::pair<std::uint64_t, std::uint16_t>, std::size_t> returnIndex;
        // operands of the printed copy that are another constant in another
        // copy: a parameter once the listing prints one
        std::set<std::pair<std::uint64_t, int>> differing;
        std::uint64_t weight = 0;
        int number = 0;
    };

    Engine& e;
    // the thread's output table it rebuilds: indices below are into it
    const ThreadLog& log;
    Renderer r;
    std::uint64_t minBlock;
    std::size_t threadNumber = 1;
    std::vector<Sequence> sequences;
    std::vector<Loop> loops;
    std::vector<Occurrence> occurrences;
    std::vector<Function> functions;
    std::vector<int> functionOrder;
    std::unordered_map<std::uint64_t, std::uint32_t> tokens;
    std::unordered_set<std::uint32_t> jumpTokens;
    std::unordered_map<std::uint64_t, std::uint64_t> shapes;
    std::unordered_map<std::uint64_t, int> probeSequence;
    std::unordered_map<std::uint64_t, const Exploration*> probeById;
    std::unordered_map<std::uint64_t, std::vector<const Exploration*>> jumpProbes;
    std::unordered_map<std::uint64_t, std::vector<const Exploration*>> callbackProbes;
    std::map<std::pair<int, std::size_t>, std::vector<int>> startsAt;
    std::vector<int> owner; // per log index: the innermost occurrence (-2: none painted)
    std::unordered_map<std::uint64_t, int> hostOwners;
    // register files printed in more than one place: one VM state, globals
    std::unordered_set<int> sharedFiles;
    std::size_t statementCount = 0;
    bool truncated = false;
    // per statement (its log index): the instructions of its step, itself
    // last -- what assembly() writes
    std::unordered_map<std::size_t, std::vector<std::size_t>> stepInstructions;
    std::string header;

    // *** REGIONS: WHICH LINES OF THE LISTING EACH PART BECAME. *** The listing
    // is rendered with a marker before and after each part of the
    // reconstruction -- a statement, a loop, a call of a function found, a
    // function, a side explored, a callback -- and the markers are taken out
    // of the text once their lines are known (formatBlock keeps them off every
    // other decision). assembly() writes those lines beside the instructions.
    enum RegionKind : int
    {
        kRegionStatement,
        kRegionLoop,
        kRegionCall,
        kRegionFunction,
        kRegionExplore,
        kRegionCallback,
    };
    struct Region
    {
        int first = 0; // lines of the listing, 1-based; last < first: none of its own
        int last = -1;
    };
    std::vector<Region> regions;
    std::map<std::pair<int, std::uint64_t>, int> regionOf;
    int currentRegion = -1;
    std::unordered_map<std::uint64_t, int> foldedInto; // a call written inside another statement
    std::vector<std::string> sourceLines;
    // per line of the listing: the innermost region it is in (-1: none), so
    // a jcc's region shows its own lines and not the side explored inside it
    std::vector<int> lineOwner;

    // rendering
    int context = -1; // the printed occurrence whose function is being built; -1 the run
    int scope = 0;    // whose registers: 0 the run, a function's number, or a callback's
    bool grew = false;
    std::unordered_set<std::uint64_t> pinned; // calls written where they ran, not where used
    // A name the listing gives a value: a local of the function being built,
    // or -- past kMaxLocals of them -- a global.
    using Name = std::variant<ast::RcLocal, ast::Global>;
    std::map<std::pair<int, std::string>, Name> registers;
    std::map<std::pair<std::uint64_t, std::uint16_t>, Name> results;
    std::map<std::pair<int, std::string>, Name> resultSites;
    std::map<std::pair<int, std::size_t>, Name> callResults;
    std::map<int, int> localsMade; // per scope
    // The highest result of each call anything reads, so `local a, b = f()`
    // names both before the second is used.
    std::unordered_map<std::uint64_t, std::uint16_t> lastPart;
    ast::LocalSet written;
    ast::LocalSet inputs;
    std::vector<std::pair<ast::FunctionPtr, std::vector<ast::RcLocal>>> built;
    std::map<const ast::Function*, ast::LocalSet> functionInputs;

    EntryPtr entry(std::uint64_t seq) const
    {
        const auto it = r.bySeq.find(seq);
        return it == r.bySeq.end() ? nullptr : log.at(it->second);
    }

    std::uint32_t intern(std::uint64_t hash)
    {
        const auto [it, inserted] = tokens.try_emplace(hash, static_cast<std::uint32_t>(tokens.size() + 1));
        return it->second;
    }

    bool isJump(const Item& item) const { return !item.loop && log[item.index]->kind == Kind::Jcc; }

    // An entry of the log: every one but a history entry -- how a concrete
    // operand came to be -- unless real mode made it an instruction as it ran.
    static bool isInstruction(const Entry& n) { return n.kind != Kind::History || (n.flags & kReal); }

    std::uint64_t lastSeq(const Item& item) const { return item.loop ? loops[item.index].lastSeq : log[item.index]->seq; }

    std::string functionName(const Function& f) const { return "F" + std::to_string(f.number); }

    // ------------------------------------------------------------- the log

    // A concrete operand without the identity of the object it names: each
    // activation has tables, closures and userdata of its own (T427[1] and
    // T430[1] are the same slot of two calls' argument tables), but which slot
    // and what kind of object it is stay part of the instruction.
    static std::string constantShape(const std::string& text, bool slot)
    {
        if (slot)
        {
            const std::size_t bracket = text.find('[');
            return "slot" + (bracket == std::string::npos ? std::string() : text.substr(bracket));
        }
        for (const char* kind : {"table:", "userdata:", "buffer:", "thread:", "lightuserdata:"})
            if (text.rfind(kind, 0) == 0)
                return kind;
        if (text.rfind("function:", 0) == 0)
            return text.substr(0, text.find('@'));
        return text;
    }

    // What an instruction does, without the values: its operation, the
    // virtual register it names, its constants, and the same of the
    // instructions it consumed. Another statement it consumed is only "a
    // statement"; a vararg is only which one -- both are values flowing in.
    std::uint64_t shape(const Entry& n, int depth)
    {
        if (const auto found = shapes.find(n.seq); found != shapes.end())
            return found->second;
        std::uint64_t h = mixHash(0x51, static_cast<std::uint64_t>(n.kind));
        h = mixHash(h, n.opcode);
        h = mixHash(h, n.flags & (kPlumbing | kSkipped | kHostStore | kReal));
        h = mixHash(h, textHash(n.label));
        // Every activation's register file is a container of its own; the
        // same register of another activation is the same register.
        if (n.container >= 0 && n.container < static_cast<int>(e.containers.size()))
        {
            const Container& c = e.containers[n.container];
            h = mixHash(mixHash(h, textHash(c.label)), static_cast<std::uint64_t>(c.kind * 4 + (c.shared ? 2 : 0) + (c.code ? 1 : 0)));
        }
        h = mixHash(h, static_cast<std::uint64_t>(n.argCount + 2));
        if (n.kind == Kind::Jcc)
            h = mixHash(h, n.aux);
        if (n.flags & kReal)
        {
            h = mixHash(h, n.insn);
            h = mixHash(h, n.aux);
            h = mixHash(h, reinterpret_cast<std::uintptr_t>(n.proto));
            h = mixHash(h, static_cast<std::uint64_t>(n.pc));
        }
        if (n.kind == Kind::Call && n.value.rfind("closure(vfunc:", 0) == 0)
            h = mixHash(h, textHash(n.value));
        const bool vararg = n.kind == Kind::Move && n.label.rfind("vararg ", 0) == 0;
        if (!vararg)
            for (std::size_t i = 0; i < n.operands.size(); ++i)
            {
                const auto& op = n.operands[i];
                h = mixHash(h, i < n.parts.size() ? n.parts[i] : 0);
                if (!op.first)
                {
                    h = mixHash(h, textHash(constantShape(op.second, i < n.hist.size() && n.hist[i].role == 1)));
                    continue;
                }
                const EntryPtr t = entry(op.first);
                if (!t)
                    h = mixHash(h, 0xdead);
                else if (isStatement(*t))
                    h = mixHash(mixHash(h, 0x57a7), static_cast<std::uint64_t>(t->kind));
                else if (depth >= 48)
                    h = mixHash(h, 0xdee9);
                else
                    h = mixHash(h, shape(*t, depth + 1));
            }
        shapes.emplace(n.seq, h);
        return h;
    }

    void buildSequences()
    {
        std::map<std::uint64_t, std::vector<std::size_t>> statements;
        std::map<std::uint64_t, std::vector<std::uint64_t>> instructions;
        for (std::size_t i = 0; i < log.size(); ++i)
        {
            const EntryPtr nHeld = log[i];
            const Entry& n = *nHeld;
            if (!isInstruction(n))
                continue;
            instructions[n.exploration].push_back(n.seq);
            if (isStatement(n))
                statements[n.exploration].push_back(i);
        }
        sequences.emplace_back(); // the run's, even when it has nothing
        for (auto& [exploration, list] : statements)
        {
            std::sort(list.begin(), list.end(), [&](std::size_t a, std::size_t b) { return log[a]->seq < log[b]->seq; });
            std::vector<std::uint64_t>& seqs = instructions[exploration];
            std::sort(seqs.begin(), seqs.end());
            std::vector<Item> items;
            std::size_t at = 0;
            for (const std::size_t index : list)
            {
                const EntryPtr nHeld = log[index];
                const Entry& n = *nHeld;
                std::uint64_t weight = 0;
                std::vector<std::size_t>& step = stepInstructions[index];
                while (at < seqs.size() && seqs[at] <= n.seq)
                {
                    if (const auto found = r.bySeq.find(seqs[at]); found != r.bySeq.end())
                        step.push_back(found->second);
                    ++weight;
                    ++at;
                }
                Item item;
                item.index = index;
                item.weight = std::max<std::uint64_t>(1, weight);
                item.token = intern(shape(n, 0));
                if (n.kind == Kind::Jcc)
                    jumpTokens.insert(item.token);
                items.push_back(item);
            }
            statementCount += list.size();
            if (exploration == 0)
                sequences[0].items = std::move(items);
            else
            {
                probeSequence[exploration] = static_cast<int>(sequences.size());
                sequences.emplace_back();
                sequences.back().exploration = exploration;
                sequences.back().items = std::move(items);
            }
        }
        // Loops in every sequence; their bodies are sequences of their own,
        // added as they are found.
        const std::size_t initial = sequences.size();
        for (std::size_t s = 0; s < initial; ++s)
        {
            std::vector<Item> collapsed = collapseLoops(sequences[s].items, sequences[s].exploration);
            sequences[s].items = std::move(collapsed);
        }
    }

    std::vector<Item> collapseLoops(std::vector<Item> items, std::uint64_t exploration)
    {
        // a loop of loops is found once the inner ones are single items
        for (int pass = 0; pass < 8; ++pass)
        {
            bool changed = false;
            items = loopPass(items, exploration, changed);
            if (!changed)
                break;
        }
        return items;
    }

    // *** THE SAME BLOCK BACK TO BACK, SPLIT BY A JCC, IS A LOOP. *** At each
    // step, the next places its statement recurs propose a period; the
    // smallest one the run repeats with a jcc in it, often enough to make two
    // blocks of `minblock` instructions, is fused into one loop item.
    std::vector<Item> loopPass(const std::vector<Item>& items, std::uint64_t exploration, bool& changed)
    {
        const std::size_t n = items.size();
        if (n < 4)
            return items;
        constexpr std::uint64_t kBase1 = 0x100000001b3ULL;
        constexpr std::uint64_t kBase2 = 0x9e3779b97f4a7c15ULL;
        std::vector<std::uint64_t> h1(n + 1, 0), h2(n + 1, 0), p1(n + 1, 1), p2(n + 1, 1), w(n + 1, 0);
        for (std::size_t i = 0; i < n; ++i)
        {
            h1[i + 1] = h1[i] * kBase1 + items[i].token + 1;
            h2[i + 1] = h2[i] * kBase2 + (items[i].token ^ 0x5bd1e995u) + 7;
            p1[i + 1] = p1[i] * kBase1;
            p2[i + 1] = p2[i] * kBase2;
            w[i + 1] = w[i] + items[i].weight;
        }
        const auto same = [&](std::size_t a, std::size_t b, std::size_t length) {
            return h1[a + length] - h1[a] * p1[length] == h1[b + length] - h1[b] * p1[length]
                && h2[a + length] - h2[a] * p2[length] == h2[b + length] - h2[b] * p2[length];
        };
        std::vector<std::ptrdiff_t> next(n, -1);
        {
            std::unordered_map<std::uint32_t, std::ptrdiff_t> last;
            for (std::size_t i = n; i-- > 0;)
            {
                const auto found = last.find(items[i].token);
                next[i] = found == last.end() ? -1 : found->second;
                last[items[i].token] = static_cast<std::ptrdiff_t>(i);
            }
        }
        std::vector<Item> out;
        out.reserve(n);
        std::size_t i = 0;
        while (i < n)
        {
            bool made = false;
            std::ptrdiff_t j = next[i];
            for (int tries = 0; j >= 0 && tries < 64 && !made; ++tries, j = next[j])
            {
                const std::size_t p = static_cast<std::size_t>(j) - i;
                if (i + 2 * p > n)
                    break;
                if (!same(i, static_cast<std::size_t>(j), p))
                    continue;
                std::size_t copies = 2;
                while (i + (copies + 1) * p <= n && same(i, i + copies * p, p))
                    ++copies;
                std::size_t partial = 0;
                while (partial < p && i + copies * p + partial < n && items[i + copies * p + partial].token == items[i + partial].token)
                    ++partial;
                // The jcc the copies split on: the one the run left the loop
                // at, else the last of an iteration. None: not a loop.
                std::ptrdiff_t split = -1;
                const std::size_t leftAt = (partial + p - 1) % p;
                if (isJump(items[i + leftAt]))
                    split = static_cast<std::ptrdiff_t>(leftAt);
                else
                    for (std::size_t t = p; t-- > 0;)
                        if (isJump(items[i + t]))
                        {
                            split = static_cast<std::ptrdiff_t>(t);
                            break;
                        }
                if (split < 0)
                    continue;
                // every iteration ends with that jcc
                const std::size_t start = i + (static_cast<std::size_t>(split) + 1) % p;
                const std::size_t runEnd = i + copies * p + partial;
                const std::size_t iterations = (runEnd - start) / p;
                const std::uint64_t block = w[start + p - 1] - w[start]; // an iteration without its jcc
                if (iterations < 2 || block == 0)
                    continue;
                // two blocks of minblock instructions: when one iteration is
                // shorter, a block is several of them
                const std::uint64_t perBlock = (minBlock + block - 1) / block;
                if (iterations < 2 * perBlock)
                    continue;
                bool exact = true;
                for (std::size_t t = start + p; t < start + iterations * p && exact; ++t)
                    exact = items[t].token == items[t - p].token;
                if (!exact)
                    continue;
                for (std::size_t t = i; t < start; ++t)
                    out.push_back(items[t]);
                const std::size_t end = start + iterations * p;
                Loop loop;
                loop.covered.assign(items.begin() + static_cast<std::ptrdiff_t>(start), items.begin() + static_cast<std::ptrdiff_t>(end));
                loop.iterations = iterations;
                loop.control = items[start + p - 1].index;
                for (const Item& c : loop.covered)
                    loop.lastSeq = std::max(loop.lastSeq, lastSeq(c));
                const int body = static_cast<int>(sequences.size());
                sequences.emplace_back();
                sequences[body].exploration = exploration;
                sequences[body].loopBody = true;
                std::vector<Item> unit(items.begin() + static_cast<std::ptrdiff_t>(start), items.begin() + static_cast<std::ptrdiff_t>(start + p));
                std::vector<Item> collapsed = collapseLoops(std::move(unit), exploration);
                sequences[body].items = std::move(collapsed);
                loop.body = body;
                Item item;
                item.loop = true;
                item.index = loops.size();
                item.weight = w[end] - w[start];
                std::uint64_t h = mixHash(0x100b, iterations);
                for (const Item& u : sequences[body].items)
                    h = mixHash(h, u.token);
                item.token = intern(h);
                loops.push_back(std::move(loop));
                out.push_back(item);
                i = end;
                changed = made = true;
            }
            if (!made)
                out.push_back(items[i++]);
        }
        return out;
    }

    void flatten(const Item& item, std::vector<std::size_t>& out) const
    {
        if (!item.loop)
        {
            out.push_back(item.index);
            return;
        }
        for (const Item& c : loops[item.index].covered)
            flatten(c, out);
    }

    // The last seq before the item at `index`: what the run did before it.
    std::uint64_t boundBefore(int s, std::size_t index) const
    {
        for (int guard = 0; guard < 256; ++guard)
        {
            if (index > 0)
                return lastSeq(sequences[s].items[index - 1]);
            const Sequence& sequence = sequences[s];
            if (!sequence.loopBody || sequence.hostSequence < 0)
                return 0;
            index = sequence.hostItem;
            s = sequence.hostSequence;
        }
        return 0;
    }

    // ---------------------------------------------------------- functions

    // *** TWO OR MORE COPIES OF A BLOCK OF `minblock` INSTRUCTIONS. *** Every
    // printed sequence goes into one string, each closed by a separator of its
    // own; the suffix array's lcp intervals are the repeats. Longest first,
    // each takes the copies of it that do not overlap one taken already,
    // lie wholly inside one (only the printed one: another copy is a call),
    // or hang off a copy that is not printed.
    void findFunctions()
    {
        for (std::size_t s = 0; s < sequences.size(); ++s)
            sequences[s].printed = s == 0;
        std::vector<int> queue{0};
        for (std::size_t q = 0; q < queue.size(); ++q)
        {
            const int s = queue[q];
            for (std::size_t k = 0; k < sequences[s].items.size(); ++k)
            {
                const Item item = sequences[s].items[k];
                const auto hang = [&](int child) {
                    sequences[child].hostSequence = s;
                    sequences[child].hostItem = k;
                    sequences[child].printed = true;
                    queue.push_back(child);
                };
                if (item.loop)
                {
                    hang(loops[item.index].body);
                    continue;
                }
                const EntryPtr nHeld = log[item.index];
                const Entry& n = *nHeld;
                for (const auto* probes : {&jumpProbes, &callbackProbes})
                    if (const auto it = probes->find(n.seq); it != probes->end())
                        for (const Exploration* probe : it->second)
                            if (const auto path = probeSequence.find(probe->id); path != probeSequence.end())
                                hang(path->second);
            }
        }

        std::vector<std::uint32_t> text;
        std::vector<int> sequenceAt; // per position: its sequence, -1 a separator
        std::vector<std::uint64_t> weights{0};
        const std::uint32_t separators = static_cast<std::uint32_t>(tokens.size()) + 2;
        for (std::size_t s = 0; s < sequences.size(); ++s)
        {
            sequences[s].globalStart = text.size();
            if (!sequences[s].printed)
                continue;
            for (const Item& item : sequences[s].items)
            {
                text.push_back(item.token);
                sequenceAt.push_back(static_cast<int>(s));
                weights.push_back(weights.back() + item.weight);
            }
            text.push_back(separators + static_cast<std::uint32_t>(s));
            sequenceAt.push_back(-1);
            weights.push_back(weights.back());
        }
        if (text.size() < 4)
            return;
        const std::vector<int> sa = suffixArray(text);
        const std::vector<int> lcp = lcpArray(text, sa);
        std::vector<int> rank(sa.size());
        for (std::size_t k = 0; k < sa.size(); ++k)
            rank[sa[k]] = static_cast<int>(k);

        // left-maximal repeats heavy enough: the copies do not all have the
        // same token before them (else the longer repeat is the one)
        struct Candidate
        {
            std::uint64_t weight;
            int length;
            int lb;
            int rb;
        };
        std::vector<Candidate> candidates;
        struct Frame
        {
            int lcp = 0;
            int lb = 0;
            bool mixed = false;
            bool has = false;
            std::uint32_t left = 0;
        };
        const auto leaf = [&](Frame& f, int j) {
            const int at = sa[j];
            if (at == 0 || sequenceAt[at - 1] < 0)
            {
                f.mixed = true;
                return;
            }
            const std::uint32_t left = text[at - 1];
            if (!f.has)
            {
                f.has = true;
                f.left = left;
            }
            else if (f.left != left)
                f.mixed = true;
        };
        const auto absorb = [](Frame& into, const Frame& from) {
            if (from.mixed)
                into.mixed = true;
            if (from.has)
            {
                if (!into.has)
                {
                    into.has = true;
                    into.left = from.left;
                }
                else if (into.left != from.left)
                    into.mixed = true;
            }
        };
        const auto report = [&](const Frame& f, int rb) {
            if (f.lcp <= 0 || !f.mixed || rb - f.lb + 1 < 2)
                return;
            const int at = sa[f.lb];
            const std::uint64_t weight = weights[at + f.lcp] - weights[at];
            if (weight >= minBlock)
                candidates.push_back({weight, f.lcp, f.lb, rb});
        };
        const int n = static_cast<int>(text.size());
        std::vector<Frame> stack(1);
        leaf(stack.back(), 0);
        for (int i = 1; i <= n; ++i)
        {
            const int current = i < n ? lcp[i] : 0;
            int lb = i - 1;
            bool popped = false;
            Frame child;
            while (current < stack.back().lcp)
            {
                const Frame top = stack.back();
                stack.pop_back();
                report(top, i - 1);
                lb = top.lb;
                if (current <= stack.back().lcp)
                    absorb(stack.back(), top);
                child = top;
                popped = true;
            }
            if (i == n)
                break;
            if (current > stack.back().lcp)
            {
                Frame f;
                f.lcp = current;
                f.lb = lb;
                if (popped)
                    absorb(f, child);
                else
                    leaf(f, i - 1);
                stack.push_back(f);
            }
            leaf(stack.back(), i);
        }
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
            return std::tie(b.weight, b.length, a.lb) < std::tie(a.weight, a.length, b.lb);
        });

        std::vector<int> cover(text.size(), -1);
        std::set<std::size_t> edges;
        const auto hiddenHost = [&](int s) {
            for (int guard = 0; s >= 0 && guard < 256; ++guard)
            {
                const Sequence& sequence = sequences[s];
                if (sequence.hostSequence < 0)
                    return false;
                const int c = cover[sequences[sequence.hostSequence].globalStart + sequence.hostItem];
                if (c >= 0 && !occurrences[c].printed)
                    return true;
                s = sequence.hostSequence;
            }
            return false;
        };
        std::uint64_t work = 0;
        for (const Candidate& candidate : candidates)
        {
            work += static_cast<std::uint64_t>(candidate.rb - candidate.lb + 1);
            if (work > 50000000)
            {
                truncated = true;
                break;
            }
            // a jcc before the function's code stays with the caller
            const std::size_t first = static_cast<std::size_t>(sa[candidate.lb]);
            std::size_t skip = 0;
            while (skip < static_cast<std::size_t>(candidate.length) && jumpTokens.count(text[first + skip]))
                ++skip;
            const std::size_t length = static_cast<std::size_t>(candidate.length) - skip;
            if (length == 0 || weights[first + skip + length] - weights[first + skip] < minBlock)
                continue;
            // Without its leading jcc the block may occur in more places
            // (where no jcc precedes it): every copy of the trimmed block is
            // the lcp interval around it, so its own candidate is not a second
            // function.
            int lo = candidate.lb;
            int hi = candidate.rb;
            if (skip > 0)
            {
                lo = hi = rank[first + skip];
                while (lo > 0 && static_cast<std::size_t>(lcp[lo]) >= length)
                    --lo;
                while (hi + 1 < n && static_cast<std::size_t>(lcp[hi + 1]) >= length)
                    ++hi;
                work += static_cast<std::uint64_t>(hi - lo + 1);
            }
            std::vector<std::size_t> positions;
            for (int k = lo; k <= hi; ++k)
                positions.push_back(static_cast<std::size_t>(sa[k]));
            std::sort(positions.begin(), positions.end());
            std::vector<std::size_t> chosen;
            for (const std::size_t s : positions)
            {
                const std::size_t end = s + length;
                if (!chosen.empty() && s < chosen.back() + length)
                    continue;
                const int c = cover[s];
                if (cover[end - 1] != c)
                    continue;
                if (const auto edge = edges.upper_bound(s); edge != edges.end() && *edge < end)
                    continue;
                if (c >= 0)
                {
                    const Occurrence& around = occurrences[c];
                    const std::size_t aroundStart = sequences[around.sequence].globalStart + around.begin;
                    if (!around.printed || (aroundStart == s && around.end - around.begin == length))
                        continue;
                }
                if (hiddenHost(sequenceAt[s]))
                    continue;
                chosen.push_back(s);
            }
            // *** ONLY THE RUN'S OWN LOG MAKES A FUNCTION. *** An explored path
            // re-runs the code after its jcc, so a block the run did once would
            // look repeated. A copy on an explored path is a call all the same,
            // and the printed copy is the run's first.
            std::size_t inRun = 0;
            std::size_t printedAt = chosen.size();
            for (std::size_t k = 0; k < chosen.size(); ++k)
                if (sequences[sequenceAt[chosen[k]]].exploration == 0)
                {
                    if (printedAt == chosen.size())
                        printedAt = k;
                    ++inRun;
                }
            if (inRun < 2)
                continue;
            const int function = static_cast<int>(functions.size());
            functions.emplace_back();
            functions.back().weight = weights[chosen[printedAt] + length] - weights[chosen[printedAt]];
            for (std::size_t k = 0; k < chosen.size(); ++k)
            {
                const std::size_t s = chosen[k];
                Occurrence o;
                o.function = function;
                o.sequence = sequenceAt[s];
                o.begin = s - sequences[o.sequence].globalStart;
                o.end = o.begin + length;
                o.parent = cover[s];
                o.printed = k == printedAt;
                o.call = static_cast<int>(k) + 1;
                const int id = static_cast<int>(occurrences.size());
                occurrences.push_back(std::move(o));
                functions[function].occurrences.push_back(id);
                for (std::size_t p = s; p < s + length; ++p)
                    cover[p] = id;
                edges.insert(s);
                edges.insert(s + length);
            }
            std::vector<int>& ids = functions[function].occurrences;
            std::rotate(ids.begin(), ids.begin() + static_cast<std::ptrdiff_t>(printedAt), ids.begin() + static_cast<std::ptrdiff_t>(printedAt) + 1);
        }

        const auto hostOccurrence = [&](int s) {
            for (int guard = 0; s >= 0 && guard < 256; ++guard)
            {
                const Sequence& sequence = sequences[s];
                if (sequence.hostSequence < 0)
                    return -1;
                const int c = cover[sequences[sequence.hostSequence].globalStart + sequence.hostItem];
                if (c >= 0)
                    return c;
                s = sequence.hostSequence;
            }
            return -1;
        };
        for (std::size_t id = 0; id < occurrences.size(); ++id)
        {
            Occurrence& o = occurrences[id];
            o.logicalParent = o.parent >= 0 ? o.parent : hostOccurrence(o.sequence);
            startsAt[{o.sequence, o.begin}].push_back(static_cast<int>(id));
            const std::vector<Item>& items = sequences[o.sequence].items;
            for (std::size_t k = o.begin; k < o.end; ++k)
                flatten(items[k], o.statements);
            o.hi = lastSeq(items[o.end - 1]);
            o.lo = boundBefore(o.sequence, o.begin);
        }
        for (auto& [where, ids] : startsAt)
            std::sort(ids.begin(), ids.end(), [&](int a, int b) {
                return occurrences[a].end - occurrences[a].begin > occurrences[b].end - occurrences[b].begin;
            });

        // F<n> in the order the run first did them
        functionOrder.resize(functions.size());
        for (std::size_t f = 0; f < functions.size(); ++f)
            functionOrder[f] = static_cast<int>(f);
        const auto firstSeq = [&](int f) { return log[occurrences[functions[f].occurrences[0]].statements.front()]->seq; };
        std::sort(functionOrder.begin(), functionOrder.end(), [&](int a, int b) { return firstSeq(a) < firstSeq(b); });
        for (std::size_t k = 0; k < functionOrder.size(); ++k)
            functions[functionOrder[k]].number = static_cast<int>(k) + 1;
    }

    // Which occurrence each entry belongs to: the innermost whose seqs hold it,
    // among those of the entry's own path; an explored path's entries outside
    // every occurrence of it belong where the jcc or call it ran from does.
    void paintOwners()
    {
        owner.assign(log.size(), -2);
        std::map<std::uint64_t, std::vector<std::pair<std::uint64_t, std::size_t>>> byExploration;
        for (std::size_t i = 0; i < log.size(); ++i)
            if (isInstruction(*log[i]))
                byExploration[log[i]->exploration].emplace_back(log[i]->seq, i);
        for (auto& [exploration, list] : byExploration)
            std::sort(list.begin(), list.end());
        std::vector<int> order(occurrences.size());
        for (std::size_t k = 0; k < order.size(); ++k)
            order[k] = static_cast<int>(k);
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            return occurrences[a].hi - occurrences[a].lo > occurrences[b].hi - occurrences[b].lo;
        });
        for (const int id : order)
        {
            const Occurrence& o = occurrences[id];
            const auto found = byExploration.find(sequences[o.sequence].exploration);
            if (found == byExploration.end())
                continue;
            auto it = std::upper_bound(found->second.begin(), found->second.end(), std::make_pair(o.lo, std::numeric_limits<std::size_t>::max()));
            for (; it != found->second.end() && it->first <= o.hi; ++it)
                owner[it->second] = id;
        }
    }

    // *** WHERE A REGISTER LIVES. *** A register file printed in one place
    // only -- a Luraph activation's own, inside the function it ran -- is that
    // place's locals. One printed in several -- a flat VM's single register
    // file, or a caller's that a function's block writes and the code after
    // its call reads -- is the VM's state, shared, so it is a global: a local
    // of the caller would not see what the function wrote.
    void findSharedFiles()
    {
        std::unordered_map<int, int> where;
        for (std::size_t i = 0; i < log.size(); ++i)
        {
            const EntryPtr nHeld = log[i];
            const Entry& n = *nHeld;
            if ((n.kind != Kind::VRead && n.kind != Kind::VWrite) || n.container < 0
                || n.container >= static_cast<int>(e.containers.size()) || e.containers[n.container].shared)
                continue;
            const int o = ownerOf(i);
            if (o >= 0 && !occurrences[o].printed)
                continue; // a copy that is a call: never printed
            const auto [it, inserted] = where.try_emplace(n.container, o);
            if (!inserted && it->second != o)
                sharedFiles.insert(n.container);
        }
    }

    int ownerOf(std::size_t index)
    {
        if (owner[index] != -2)
            return owner[index];
        const std::uint64_t exploration = log[index]->exploration;
        if (exploration == 0)
            return -1;
        if (const auto known = hostOwners.find(exploration); known != hostOwners.end())
            return known->second;
        hostOwners[exploration] = -1;
        int result = -1;
        if (const auto probe = probeById.find(exploration); probe != probeById.end())
        {
            const std::uint64_t host = probe->second->kind == 1 ? probe->second->callSeq : probe->second->jccSeq;
            if (const auto at = r.bySeq.find(host); at != r.bySeq.end())
                result = ownerOf(at->second);
        }
        hostOwners[exploration] = result;
        return result;
    }

    bool within(int o, int around) const
    {
        if (around < 0)
            return true;
        for (int guard = 0; o >= 0 && guard < 4096; ++guard)
        {
            if (o == around)
                return true;
            o = occurrences[o].logicalParent;
        }
        return false;
    }

    // the occurrence directly under `around` on o's chain
    int childOf(int o, int around) const
    {
        for (int guard = 0; o >= 0 && guard < 4096; ++guard)
        {
            if (occurrences[o].logicalParent == around)
                return o;
            o = occurrences[o].logicalParent;
        }
        return -1;
    }

    // Walk a copy against the printed copy, operand by operand.
    void pair(Occurrence& o, int printed, const Entry& a, const Entry& b, std::unordered_set<std::uint64_t>& seen, int depth)
    {
        if (depth > 200 || !seen.insert(a.seq).second)
            return;
        o.toPrinted[b.seq] = a.seq;
        const std::size_t count = std::min(a.operands.size(), b.operands.size());
        for (std::size_t i = 0; i < count; ++i)
        {
            const auto& ra = a.operands[i];
            const auto& rb = b.operands[i];
            const Value theirs{rb.first, i < b.parts.size() ? b.parts[i] : static_cast<std::uint16_t>(0), rb.second};
            if (!ra.first)
            {
                if (rb.first || rb.second != ra.second)
                    o.slots.try_emplace({a.seq, static_cast<int>(i)}, theirs);
                continue;
            }
            const auto at = r.bySeq.find(ra.first);
            if (at == r.bySeq.end())
                continue;
            const EntryPtr eaHeld = log[at->second];
            const Entry& ea = *eaHeld;
            if (within(ownerOf(at->second), printed))
            {
                if (!isStatement(ea) && rb.first)
                    if (const EntryPtr eb = entry(rb.first))
                        pair(o, printed, ea, *eb, seen, depth + 1);
            }
            else
                o.external.try_emplace({ra.first, i < a.parts.size() ? a.parts[i] : static_cast<std::uint16_t>(0)}, theirs);
        }
    }

    void pairOccurrences()
    {
        for (Function& f : functions)
        {
            const int printed = f.occurrences[0];
            for (const int id : f.occurrences)
            {
                Occurrence& o = occurrences[id];
                const std::vector<std::size_t>& mine = occurrences[printed].statements;
                std::unordered_set<std::uint64_t> seen;
                const std::size_t count = std::min(o.statements.size(), mine.size());
                for (std::size_t k = 0; k < count; ++k)
                    pair(o, printed, *log[mine[k]], *log[o.statements[k]], seen, 0);
            }
            for (const int id : f.occurrences)
                for (const auto& [key, value] : occurrences[id].slots)
                    f.differing.insert(key);
        }
    }

    void addParam(Function& f, const ParamKey& key)
    {
        if (f.paramLocals.count(key))
            return;
        f.params.push_back(key);
        f.paramLocals.emplace(key, ast::RcLocal::fresh("arg" + std::to_string(f.params.size())));
    }

    // ---------------------------------------------------------- rendering

    void pin(std::uint64_t seq)
    {
        if (const EntryPtr n = entry(seq); n && n->kind == Kind::Call && pinned.insert(seq).second)
            grew = true;
    }

    // A call used exactly once is written where it is used -- unless it has
    // to stay where it ran (it is a function's result or argument).
    bool inlineCall(const Entry& n) const { return r.inlined(n) && !pinned.count(n.seq); }

    // *** A FUNCTION HAS AT MOST 200 LOCALS. *** Luau refuses more ("Out of
    // local registers"), and with no activations to split it, a long run's
    // top level makes thousands (v15: every call's result). Past kMaxLocals a
    // scope's further names are globals.
    static constexpr int kMaxLocals = 160;

    Name fresh(const std::string& name)
    {
        if (localsMade[scope]++ >= kMaxLocals)
            return ast::Global(name);
        return ast::RcLocal::fresh(name);
    }

    static ast::RValue value(const Name& name)
    {
        return std::visit([](auto&& v) { return ast::RValue(v); }, name);
    }

    static ast::LValue target(const Name& name)
    {
        return std::visit([](auto&& v) { return ast::LValue(v); }, name);
    }

    Name named(std::map<std::pair<int, std::string>, Name>& table, const std::string& name)
    {
        auto [it, inserted] = table.try_emplace({scope, name});
        if (inserted)
            it->second = fresh(name);
        return it->second;
    }

    static ast::RValue global(const std::string& path)
    {
        // a.b.c -> a["b"]["c"]
        std::size_t dot = path.find('.');
        if (dot == std::string::npos)
            return ast::Global(sanitizeIdentifier(path));
        ast::RValue value = ast::Global(sanitizeIdentifier(path.substr(0, dot)));
        while (dot != std::string::npos)
        {
            const std::size_t next = path.find('.', dot + 1);
            const std::string field = path.substr(dot + 1, next == std::string::npos ? std::string::npos : next - dot - 1);
            value = ast::Index(std::move(value), ast::Literal::fromString(field));
            dot = next;
        }
        return value;
    }

    // A concrete operand, from the text the engine rendered it as.
    ast::RValue literal(const std::string& text) const
    {
        if (text == "nil" || text.empty() || text == "?")
            return ast::Literal::nil();
        if (text == "true" || text == "false")
            return ast::Literal::fromBool(text == "true");
        if (text == "math.huge")
            return global("math.huge");
        if (text == "-math.huge")
            return ast::Unary(global("math.huge"), ast::UnaryOperation::Negate);
        if (text == "0/0")
            return ast::Binary(ast::Literal::fromNumber(0), ast::Literal::fromNumber(0), ast::BinaryOperation::Div);
        if (text == "{}")
            return ast::Table{};
        // a register vreg written with a value nothing symbolic made
        if (text == "(computed)")
            return ast::Global("computed");
        if (auto quoted = parseQuoted(text))
            return ast::Literal::fromString(*quoted);
        {
            char* end = nullptr;
            const double number = std::strtod(text.c_str(), &end);
            if (end && *end == '\0' && end != text.c_str())
                return ast::Literal::fromNumber(number);
        }
        // a closure the VM built: V<n>, the virtual function by first appearance
        if (text.rfind("closure(vfunc:", 0) == 0 && text.size() > 15)
        {
            const std::string addr = text.substr(14, text.size() - 15);
            if (const auto found = r.functionNames.find(addr); found != r.functionNames.end())
                return ast::Global("V" + std::to_string(found->second));
            return ast::Global("V_" + addr.substr(addr.size() > 6 ? addr.size() - 6 : 0));
        }
        const std::size_t at = text.find('@');
        if (text.rfind("builtin:", 0) == 0 && at != std::string::npos)
        {
            const std::string name = text.substr(8, at - 8);
            if (name != "anonymous")
                return global(name);
            return ast::Global("cfunction_" + text.substr(text.size() > 6 ? text.size() - 6 : 0));
        }
        if (text.rfind("function:", 0) == 0 && at != std::string::npos)
        {
            const std::string name = text.substr(9, at - 9);
            if (name != "anonymous" && ast::isValidIdentifier(name))
                return ast::Global(name);
            return ast::Global("fn_" + text.substr(text.size() - 4));
        }
        const std::size_t colon = text.find(':');
        if (colon != std::string::npos && colon + 1 < text.size())
            return ast::Global(sanitizeIdentifier(text.substr(0, colon) + "_" + text.substr(text.size() > 4 ? text.size() - 4 : 0)));
        // a function by its library path (Instance.new): a field of a global
        if (text.find('.') != std::string::npos)
        {
            bool path = true;
            for (std::size_t start = 0; path;)
            {
                const std::size_t dot = text.find('.', start);
                path = ast::isValidIdentifier(text.substr(start, dot == std::string::npos ? std::string::npos : dot - start));
                if (dot == std::string::npos)
                    break;
                start = dot + 1;
            }
            if (path)
                return global(text);
        }
        return ast::Global(sanitizeIdentifier(text));
    }

    // A vreg, from its label: a numbered slot of a container is a register,
    // a local of whatever is being built; a named slot stays a field of the
    // container.
    std::variant<ast::RcLocal, ast::Index, ast::Global> vreg(const Entry& n)
    {
        const std::string label = Renderer::qualified(n);
        // { "global", "name" }: a real global, however the program reached it
        // (the container stays kind 5 after the registration moves or is voided)
        if (n.container >= 0 && n.container < static_cast<int>(e.containers.size()) && e.containers[n.container].kind == 5
            && ast::isValidIdentifier(label))
            return ast::Global(label);
        if (label.rfind("vfunc:", 0) == 0)
            return ast::Global(sanitizeIdentifier(r.names(label)));
        const std::size_t bracket = label.find('[');
        const std::size_t dot = label.find('.');
        if (dot != std::string::npos && (bracket == std::string::npos || dot < bracket))
        {
            const std::string field = label.substr(dot + 1);
            if (ast::isValidIdentifier(field))
                return ast::Index(ast::Global(sanitizeIdentifier(label.substr(0, dot))), ast::Literal::fromString(field));
        }
        const bool shared = n.container >= 0 && n.container < static_cast<int>(e.containers.size()) && e.containers[n.container].shared;
        if (bracket != std::string::npos && label.back() == ']')
        {
            const std::string base = label.substr(0, bracket);
            const std::string key = label.substr(bracket + 1, label.size() - bracket - 2);
            const bool number = !key.empty() && key.find_first_not_of("0123456789") == std::string::npos;
            if (number && shared)
                return ast::Index(ast::Global(sanitizeIdentifier(base)), ast::Literal::fromNumber(std::strtod(key.c_str(), nullptr)));
            if (number)
                return registerName(n, sanitizeIdentifier(base) + key);
            if (auto quoted = parseQuoted(key))
                return ast::Index(ast::Global(sanitizeIdentifier(base)), ast::Literal::fromString(*quoted));
        }
        if (shared)
            return ast::Global(sanitizeIdentifier(label));
        return registerName(n, sanitizeIdentifier(label));
    }

    std::variant<ast::RcLocal, ast::Index, ast::Global> registerName(const Entry& n, const std::string& name)
    {
        if (sharedFiles.count(n.container))
            return ast::Global(name);
        return std::visit([](auto&& v) -> std::variant<ast::RcLocal, ast::Index, ast::Global> { return v; }, named(registers, name));
    }

    ast::RValue vregValue(const Entry& n)
    {
        auto location = vreg(n);
        if (const ast::RcLocal* local = std::get_if<ast::RcLocal>(&location); local && !written.count(*local))
            inputs.insert(*local);
        return std::visit([](auto&& value) { return ast::RValue(value); }, location);
    }

    ast::LValue vregTarget(const Entry& n)
    {
        auto location = vreg(n);
        if (const ast::RcLocal* local = std::get_if<ast::RcLocal>(&location))
            written.insert(*local);
        return std::visit([](auto&& value) { return ast::LValue(value); }, location);
    }

    Name result(const Entry& n, std::uint16_t part)
    {
        auto [it, inserted] = results.try_emplace({n.seq, part});
        if (inserted)
        {
            // The same call site run again (an unrolled loop) assigns the
            // same local rather than declaring another of the same name.
            const std::string name = Renderer::callName(n) + (part ? "_" + std::to_string(part + 1) : "");
            it->second = named(resultSites, name);
        }
        return it->second;
    }

    Name callLocal(int id, std::size_t index)
    {
        auto [it, inserted] = callResults.try_emplace({id, index});
        if (inserted)
        {
            const Occurrence& o = occurrences[id];
            it->second = fresh(functionName(functions[o.function]) + "_" + std::to_string(o.call)
                               + (index ? "_" + std::to_string(index + 1) : ""));
        }
        return it->second;
    }

    ast::RValue parameter(Function& f, const ParamKey& key)
    {
        if (!f.paramLocals.count(key))
        {
            addParam(f, key);
            grew = true;
        }
        if (key.operand < 0)
            pin(key.seq);
        return f.paramLocals.at(key);
    }

    // What `child`, a call made here, hands back for one of its entries.
    std::optional<ast::RValue> callResult(int child, std::uint64_t seq, std::uint16_t part)
    {
        const Occurrence& d = occurrences[child];
        std::uint64_t key = seq;
        if (!d.printed)
        {
            const auto it = d.toPrinted.find(seq);
            if (it == d.toPrinted.end())
                return std::nullopt;
            key = it->second;
        }
        Function& f = functions[d.function];
        const auto [it, inserted] = f.returnIndex.try_emplace({key, part}, f.returns.size());
        if (inserted)
        {
            f.returns.push_back({key, part});
            grew = true;
        }
        pin(key);
        return value(callLocal(child, it->second));
    }

    // *** AN OPERAND THAT IS AN ENTRY. *** Inside the function being built it
    // is that entry; from before the block it is a parameter; from inside a
    // call this code makes it is that call's result.
    ast::RValue reference(std::uint64_t seq, std::uint16_t part, int budget)
    {
        const auto at = r.bySeq.find(seq);
        if (at == r.bySeq.end())
            return ast::Global("expr_" + std::to_string(seq));
        const int o = ownerOf(at->second);
        if (!within(o, context))
        {
            ParamKey key;
            key.seq = seq;
            key.part = part;
            return parameter(functions[occurrences[context].function], key);
        }
        if (o >= 0 && o != context)
            if (const int child = childOf(o, context); child >= 0)
                if (auto value = callResult(child, seq, part))
                    return *value;
        return expression(seq, part, budget);
    }

    ast::RValue value(const Value& v)
    {
        if (!v.seq)
            return literal(v.text);
        pin(v.seq);
        return reference(v.seq, v.part, 32);
    }

    ast::RValue at(const Entry& n, std::size_t i, int budget)
    {
        if (i >= n.operands.size())
            return ast::Literal::nil();
        const auto& op = n.operands[i];
        if (!op.first)
        {
            // a constant the copies of this function differ in
            if (context >= 0)
            {
                Function& f = functions[occurrences[context].function];
                if (f.differing.count({n.seq, static_cast<int>(i)}))
                {
                    ParamKey key;
                    key.seq = n.seq;
                    key.operand = static_cast<int>(i);
                    return parameter(f, key);
                }
            }
            return literal(op.second);
        }
        return reference(op.first, i < n.parts.size() ? n.parts[i] : 0, budget);
    }

    ast::RValue callValue(const Entry& n, int budget)
    {
        const std::size_t end = n.argCount >= 0 ? std::min(n.operands.size(), static_cast<std::size_t>(n.argCount) + 1)
                                                : n.operands.size();
        std::vector<const Exploration*> probes;
        if (const auto found = callbackProbes.find(n.seq); found != callbackProbes.end())
            probes = found->second;
        const auto argument = [&](std::size_t i) -> ast::RValue {
            for (const Exploration* probe : probes)
                if (static_cast<std::size_t>(probe->argument) == i)
                    return callback(*probe);
            return at(n, i, budget);
        };
        // obj:method(...) when the callee was looked up on the first argument
        if (!n.operands.empty() && n.operands[0].first && n.operands.size() >= 2 && n.operands[1].first)
            if (const EntryPtr load = entry(n.operands[0].first);
                load && load->kind == Kind::Load && load->label.size() > 1 && load->label[0] == ':' && !load->operands.empty()
                && load->operands[0].first == n.operands[1].first)
            {
                std::vector<ast::RValue> rest;
                for (std::size_t i = 2; i < end; ++i)
                    rest.push_back(argument(i));
                return ast::MethodCall(at(*load, 0, budget), load->label.substr(1), std::move(rest));
            }
        // obj:method(...) when the callee is the method by name: a userdata's
        // method (its __namecall finds it), an instance event
        if (n.operands.size() >= 2 && !n.operands[0].first && n.operands[0].second.size() > 1 && n.operands[0].second[0] == ':')
        {
            const std::string method = n.operands[0].second.substr(1);
            bool name = !std::isdigit(static_cast<unsigned char>(method[0]));
            for (const char c : method)
                name = name && (std::isalnum(static_cast<unsigned char>(c)) || c == '_');
            std::vector<ast::RValue> rest;
            for (std::size_t i = 2; i < end; ++i)
                rest.push_back(argument(i));
            if (name)
                return ast::MethodCall(at(n, 1, budget), method, std::move(rest));
            rest.insert(rest.begin(), at(n, 1, budget));
            return ast::Call(ast::Index(at(n, 1, budget), ast::Literal::fromString(method)), std::move(rest));
        }
        std::vector<ast::RValue> args;
        for (std::size_t i = 1; i < end; ++i)
            args.push_back(argument(i));
        return ast::Call(at(n, 0, budget), std::move(args));
    }

    ast::RValue binary(const std::string& label, ast::RValue left, ast::RValue right)
    {
        static const std::map<std::string, ast::BinaryOperation> kOperations = {{"+", ast::BinaryOperation::Add},
            {"-", ast::BinaryOperation::Sub}, {"*", ast::BinaryOperation::Mul}, {"/", ast::BinaryOperation::Div},
            {"%", ast::BinaryOperation::Mod}, {"^", ast::BinaryOperation::Pow}, {"//", ast::BinaryOperation::IDiv},
            {"..", ast::BinaryOperation::Concat}, {"and", ast::BinaryOperation::And}, {"or", ast::BinaryOperation::Or},
            {"==", ast::BinaryOperation::Equal}, {"~=", ast::BinaryOperation::NotEqual}, {"<", ast::BinaryOperation::LessThan},
            {"<=", ast::BinaryOperation::LessThanOrEqual}, {">", ast::BinaryOperation::GreaterThan},
            {">=", ast::BinaryOperation::GreaterThanOrEqual}};
        const auto it = kOperations.find(label);
        if (it == kOperations.end())
            return ast::Call(ast::Global(sanitizeIdentifier(label)), {std::move(left), std::move(right)});
        return ast::Binary(std::move(left), std::move(right), it->second);
    }

    ast::RValue expression(std::uint64_t seq, std::uint16_t part, int budget)
    {
        const EntryPtr found = entry(seq);
        if (!found || budget <= 0)
            return ast::Global("expr_" + std::to_string(seq));
        const Entry& n = *found;
        --budget;
        switch (n.kind)
        {
        case Kind::VRead:
            return vregValue(n);
        case Kind::Move:
            // a vararg is the value passed in; with nothing recorded for it,
            // the argument itself
            if (n.label.rfind("vararg ", 0) == 0 && n.operands.empty())
                return ast::Global("arg" + n.label.substr(7));
            return at(n, 0, budget);
        case Kind::Load:
            // A read of a table the VM built for itself (call results, the
            // argument pack) shows the value stored there; a read of the
            // virtual program's own memory -- the table came out of a vreg --
            // stays a read.
            if (n.operands.size() >= 3 && n.operands[2].first && !n.operands[0].first)
                return at(n, 2, budget);
            if (n.label.size() > 1 && n.label[0] == ':')
                return ast::Index(at(n, 0, budget), ast::Literal::fromString(n.label.substr(1)));
            return ast::Index(at(n, 0, budget), at(n, 1, budget));
        case Kind::Store:
            return at(n, 2, budget);
        case Kind::Op:
            if (n.label == "..")
            {
                ast::RValue out = at(n, n.operands.size() ? n.operands.size() - 1 : 0, budget);
                for (std::size_t i = n.operands.size(); i-- > 1;)
                    out = ast::Binary(at(n, i - 1, budget), std::move(out), ast::BinaryOperation::Concat);
                return out;
            }
            if (n.label == "not")
                return ast::Unary(at(n, 0, budget), ast::UnaryOperation::Not);
            if (n.label == "#")
                return ast::Unary(at(n, 0, budget), ast::UnaryOperation::Length);
            if (n.label == "-" && n.operands.size() == 1)
                return ast::Unary(at(n, 0, budget), ast::UnaryOperation::Negate);
            if (n.operands.size() == 2)
                return binary(n.label, at(n, 0, budget), at(n, 1, budget));
            {
                std::vector<ast::RValue> args;
                for (std::size_t i = 0; i < n.operands.size(); ++i)
                    args.push_back(at(n, i, budget));
                return ast::Call(ast::Global(sanitizeIdentifier(n.label)), std::move(args));
            }
        case Kind::Call:
            if (part == 0 && n.value.rfind("closure(vfunc:", 0) == 0 && !n.operands.empty() && !n.operands[0].first)
                return literal(n.value);
            if (inlineCall(n) && part == 0)
            {
                // written inside the statement being rendered
                if (currentRegion >= 0)
                    foldedInto[n.seq] = currentRegion;
                return callValue(n, budget);
            }
            return value(result(n, part));
        case Kind::Origin:
        {
            std::vector<ast::RValue> args;
            for (std::size_t i = 0; i < n.operands.size(); ++i)
                args.push_back(at(n, i, budget));
            return ast::Call(ast::Global("origin"), std::move(args));
        }
        default:
            return ast::Global("expr_" + std::to_string(seq));
        }
    }

    // The jump's condition: when it holds, the jump is taken.
    ast::RValue condition(const Entry& n)
    {
        const int budget = 32;
        const auto compare = [&](ast::BinaryOperation op) { return ast::RValue(ast::Binary(at(n, 0, budget), at(n, 1, budget), op)); };
        const auto negate = [](ast::RValue value) { return ast::RValue(ast::Unary(std::move(value), ast::UnaryOperation::Not)); };
        switch (n.opcode)
        {
        case LOP_JUMPIF: return at(n, 0, budget);
        case LOP_JUMPIFNOT: return negate(at(n, 0, budget));
        case LOP_JUMPIFEQ: return compare(ast::BinaryOperation::Equal);
        case LOP_JUMPIFNOTEQ: return compare(ast::BinaryOperation::NotEqual);
        case LOP_JUMPIFLT: return compare(ast::BinaryOperation::LessThan);
        case LOP_JUMPIFNOTLT: return negate(compare(ast::BinaryOperation::LessThan));
        case LOP_JUMPIFLE: return compare(ast::BinaryOperation::LessThanOrEqual);
        case LOP_JUMPIFNOTLE: return negate(compare(ast::BinaryOperation::LessThanOrEqual));
        case LOP_JUMPXEQKNIL:
            return ast::Binary(at(n, 0, budget), ast::Literal::nil(),
                LUAU_INSN_AUX_NOT(n.aux) ? ast::BinaryOperation::NotEqual : ast::BinaryOperation::Equal);
        case LOP_JUMPXEQKB:
            return ast::Binary(at(n, 0, budget), ast::Literal::fromBool(LUAU_INSN_AUX_KB(n.aux) != 0),
                LUAU_INSN_AUX_NOT(n.aux) ? ast::BinaryOperation::NotEqual : ast::BinaryOperation::Equal);
        case LOP_JUMPXEQKN:
        case LOP_JUMPXEQKS:
            return ast::Binary(at(n, 0, budget), at(n, 1, budget),
                LUAU_INSN_AUX_NOT(n.aux) ? ast::BinaryOperation::NotEqual : ast::BinaryOperation::Equal);
        case LOP_FORNPREP:
            return ast::Call(ast::Global("for_skips"), {at(n, 2, budget), at(n, 0, budget), at(n, 1, budget)});
        case LOP_FORNLOOP:
            return ast::Call(ast::Global("for_continues"), {at(n, 2, budget), at(n, 0, budget), at(n, 1, budget)});
        case LOP_FORGLOOP:
            return ast::Call(ast::Global("for_in_continues"), {at(n, 0, budget)});
        default:
            return at(n, 0, budget);
        }
    }

    // What held where the run went.
    ast::RValue held(const Entry& n)
    {
        ast::RValue value = condition(n);
        if (n.taken == 0)
            return ast::reduceCondition(ast::Unary(std::move(value), ast::UnaryOperation::Not));
        return ast::reduceCondition(std::move(value));
    }

    static std::string endingText(const Exploration& probe)
    {
        std::string text = "ended: " + probe.ended + " after " + std::to_string(probe.instructions) + " instruction(s)";
        if (!probe.error.empty())
            text += " (" + probe.error + ")";
        return text;
    }

    // An explored path, as statements; its last return is a return.
    ast::Block renderPath(int s) { return renderItems(s, 0, sequences[s].items.size(), true); }

    ast::RValue callback(const Exploration& probe)
    {
        auto function = std::make_shared<ast::Function>();
        function->isVariadic = true;
        if (const auto found = probeSequence.find(probe.id); found != probeSequence.end())
        {
            // a callback's registers are its own
            const int outerScope = scope;
            ast::LocalSet outerWritten = std::move(written);
            ast::LocalSet outerInputs = std::move(inputs);
            written.clear();
            inputs.clear();
            scope = -1 - static_cast<int>(probe.id % 1000000000);
            ast::Block body;
            const int region = openRegion(body, kRegionCallback, probe.id);
            ast::Block path = renderPath(found->second);
            // an empty callback stays `function(...) end`: no marker inside
            const bool real = std::any_of(path.begin(), path.end(), [](const ast::Statement& s) { return !isMarker(s); });
            if (real)
            {
                for (ast::Statement& statement : path)
                    body.push_back(std::move(statement));
                closeRegion(body, region);
                function->body = std::move(body);
            }
            functionInputs[function.get()] = std::move(inputs);
            scope = outerScope;
            written = std::move(outerWritten);
            inputs = std::move(outerInputs);
            if (probe.ended != "completed")
                function->body.push_back(ast::Comment{"callback probe ended: " + probe.ended + (probe.error.empty() ? "" : " (" + probe.error + ")")});
        }
        built.push_back({function, {}});
        ast::Closure closure;
        closure.function = function;
        return closure;
    }

    // *** THE SIDE A JCC DID NOT TAKE: `if not (<what it evaluated to>)`. ***
    // The run's own side is not an `if` -- it simply goes on -- since a jump may
    // be the VM's own (an opaque predicate) as well as the program's. The side
    // not taken, when explored, is the evaluation that ran there, up to the
    // probe's limit, under the negation of what the jcc evaluated to.
    void evaluation(ast::Block& block, const Exploration& probe, const ast::RValue& went)
    {
        ast::Block other;
        if (const auto found = probeSequence.find(probe.id); found != probeSequence.end())
            other = renderPath(found->second);
        const int region = openRegion(block, kRegionExplore, probe.id);
        block.push_back(ast::Comment{"jcc evaluation, up to the limit: the side not taken; " + endingText(probe)});
        block.push_back(ast::makeIf(ast::reduceCondition(ast::Unary(went, ast::UnaryOperation::Not)), std::move(other), ast::Block()));
        closeRegion(block, region);
    }

    void jump(ast::Block& block, const Entry& n)
    {
        const ast::RValue went = held(n);
        if (n.inverted)
        {
            block.push_back(ast::Comment{"jcc: inverted by the jcc callback: the run went where " + ast::toString(went)
                + " (the side the program chose was not run)"});
            return;
        }
        const auto probes = jumpProbes.find(n.seq);
        if (probes == jumpProbes.end())
        {
            block.push_back(ast::Comment{"jcc: the run went where " + ast::toString(went) + " (the other side was not explored)"});
            return;
        }
        for (const Exploration* probe : probes->second)
            evaluation(block, *probe, went);
    }

    // *** A WRITE TO THE VIP, EXPLORED: `if not (<the condition>)`. ***
    // (symbolic.vip) The run went on with what it wrote; the path the callback
    // asked for -- the VIP holding another value -- is the side not taken,
    // under the negation of the condition the callback gave, as it is.
    void virtualJump(ast::Block& block, const Entry& n)
    {
        const auto probes = jumpProbes.find(n.seq);
        if (probes == jumpProbes.end())
        {
            block.push_back(ast::Comment{"virtual jump: the VIP set to " + n.value + " (not explored)"});
            return;
        }
        for (const Exploration* probe : probes->second)
        {
            ast::Block other;
            if (const auto found = probeSequence.find(probe->id); found != probeSequence.end())
                other = renderPath(found->second);
            const int region = openRegion(block, kRegionExplore, probe->id);
            block.push_back(ast::Comment{"virtual jump: the VIP set to " + n.value + ", up to the limit; " + endingText(*probe)});
            ast::RValue condition = ast::Global("(" + n.label + ")", ast::GlobalOrigin::Verbatim);
            block.push_back(ast::makeIf(ast::Unary(std::move(condition), ast::UnaryOperation::Not), std::move(other), ast::Block()));
            closeRegion(block, region);
        }
    }

    // `repeat <one iteration> until not <what held at its jcc>`.
    void loopStatement(ast::Block& block, const Loop& loop)
    {
        const Sequence& body = sequences[loop.body];
        const EntryPtr splitHeld = log[loop.control];
        const Entry& split = *splitHeld;
        const bool endsWithSplit = !body.items.empty() && !body.items.back().loop && body.items.back().index == loop.control;
        ast::Block inner = renderItems(loop.body, 0, endsWithSplit ? body.items.size() - 1 : body.items.size(), false);
        const ast::RValue went = held(split);
        const std::string text = ast::toString(went);
        if (const auto probes = jumpProbes.find(split.seq); probes != jumpProbes.end())
            for (const Exploration* probe : probes->second)
                evaluation(inner, *probe, went);
        std::uint64_t weight = 0;
        for (const Item& item : body.items)
            weight += item.weight;
        block.push_back(ast::Comment{"loop: " + std::to_string(loop.iterations) + " iterations of the same " + std::to_string(weight)
                                     + " instructions, split by a jcc; it went on while " + text});
        block.push_back(ast::Repeat{ast::reduceCondition(ast::Unary(went, ast::UnaryOperation::Not)), ast::makeBlock(std::move(inner))});
    }

    // A call to a function found by repetition: its parameters as this copy
    // has them, its results into locals of this call.
    void callStatement(ast::Block& block, int id)
    {
        const Occurrence& o = occurrences[id];
        Function& f = functions[o.function];
        std::vector<ast::RValue> args;
        for (const ParamKey& key : f.params)
        {
            if (key.operand < 0)
            {
                const auto it = o.external.find({key.seq, key.part});
                args.push_back(it == o.external.end() ? ast::RValue(ast::Literal::nil()) : value(it->second));
                continue;
            }
            if (const auto it = o.slots.find({key.seq, key.operand}); it != o.slots.end())
                args.push_back(value(it->second));
            else if (const EntryPtr n = entry(key.seq); n && key.operand < static_cast<int>(n->operands.size()))
                args.push_back(literal(n->operands[key.operand].second));
            else
                args.push_back(ast::Literal::nil());
        }
        ast::Call call(ast::Global(functionName(f)), std::move(args));
        if (f.returns.empty())
        {
            block.push_back(std::move(call));
            return;
        }
        std::vector<ast::LValue> targets;
        for (std::size_t k = 0; k < f.returns.size(); ++k)
            targets.push_back(target(callLocal(id, k)));
        block.push_back(ast::Assign(std::move(targets), {ast::RValue(std::move(call))}));
    }

    int openRegion(ast::Block& block, int kind, std::uint64_t key)
    {
        const auto [it, inserted] = regionOf.try_emplace({kind, key}, static_cast<int>(regions.size()));
        if (inserted)
            regions.emplace_back();
        block.push_back(ast::Comment{std::string(1, '\x01') + "B" + std::to_string(it->second)});
        return it->second;
    }

    static void closeRegion(ast::Block& block, int id)
    {
        block.push_back(ast::Comment{std::string(1, '\x01') + "E" + std::to_string(id)});
    }

    static bool isMarker(const ast::Statement& statement)
    {
        const ast::Comment* comment = statement.as<ast::Comment>();
        return comment && !comment->text.empty() && comment->text[0] == '\x01';
    }

    const Region* regionFor(int kind, std::uint64_t key) const
    {
        const auto it = regionOf.find({kind, key});
        return it == regionOf.end() ? nullptr : &regions[static_cast<std::size_t>(it->second)];
    }

    // The listing's text without the markers, and the lines of every region.
    std::string stripRegions(const std::string& marked)
    {
        // A region spans its first to its last line that is not blank: the
        // blank line the formatter puts between two statements belongs to
        // neither.
        std::string out;
        sourceLines.clear();
        int line = 0;
        int lastFilled = 0;
        std::vector<int> opening; // regions begun, waiting for their first line
        std::size_t at = 0;
        while (at <= marked.size())
        {
            std::size_t end = marked.find('\n', at);
            const bool last = end == std::string::npos;
            if (last)
                end = marked.size();
            const std::string text = marked.substr(at, end - at);
            const std::size_t start = text.find_first_not_of(" \t");
            if (start != std::string::npos && text.compare(start, 4, std::string("-- ") + '\x01') == 0 && start + 5 < text.size() + 1)
            {
                const char edge = text[start + 4];
                const int id = std::atoi(text.c_str() + start + 5);
                if (id >= 0 && id < static_cast<int>(regions.size()))
                {
                    Region& region = regions[static_cast<std::size_t>(id)];
                    if (edge == 'B')
                    {
                        region.first = 0;
                        region.last = -1;
                        opening.push_back(id);
                    }
                    else if (const auto waiting = std::find(opening.begin(), opening.end(), id); waiting != opening.end())
                    {
                        opening.erase(waiting); // nothing of its own
                        region.first = 0;
                        region.last = -1;
                    }
                    else
                    {
                        region.last = lastFilled;
                    }
                }
            }
            else
            {
                if (!out.empty() || line > 0)
                    out += '\n';
                out += text;
                sourceLines.push_back(text);
                ++line;
                if (start != std::string::npos)
                {
                    lastFilled = line;
                    for (const int id : opening)
                        regions[static_cast<std::size_t>(id)].first = line;
                    opening.clear();
                }
            }
            if (last)
                break;
            at = end + 1;
        }
        return out;
    }

    int callAt(int s, std::size_t p) const
    {
        const auto it = startsAt.find({s, p});
        if (it == startsAt.end())
            return -1;
        for (const int id : it->second)
            if (id != context && occurrences[id].logicalParent == context)
                return id;
        return -1;
    }

    ast::Block renderItems(int s, std::size_t begin, std::size_t end, bool path)
    {
        ast::Block block;
        for (std::size_t p = begin; p < end;)
        {
            if (const int child = callAt(s, p); child >= 0)
            {
                const int region = openRegion(block, kRegionCall, static_cast<std::uint64_t>(child));
                callStatement(block, child);
                closeRegion(block, region);
                p = occurrences[child].end;
                continue;
            }
            const Item item = sequences[s].items[p];
            if (item.loop)
            {
                const int region = openRegion(block, kRegionLoop, item.index);
                loopStatement(block, loops[item.index]);
                closeRegion(block, region);
            }
            else
            {
                const int region = openRegion(block, kRegionStatement, item.index);
                const int outer = currentRegion;
                currentRegion = region;
                statement(block, *log[item.index], path && p + 1 == end);
                currentRegion = outer;
                closeRegion(block, region);
            }
            ++p;
        }
        return block;
    }

    void statement(ast::Block& block, const Entry& n, bool lastOfPath)
    {
        const int budget = 32;
        // Real mode: the instruction itself, as it ran.
        if (n.flags & kReal)
        {
            block.push_back(ast::Comment{"[real] " + n.text});
            return;
        }
        switch (n.kind)
        {
        case Kind::VWrite:
        {
            ast::RValue value = n.operands.empty() ? ast::RValue(ast::Literal::nil()) : at(n, n.operands.size() - 1, budget);
            // debug.setlocal(b) = v: a write the program made through the
            // debug library, as the call it was
            const std::string label = Renderer::qualified(n);
            if (label.rfind("debug.", 0) == 0 && label.back() == ')' && label.find('(') != std::string::npos)
            {
                const std::size_t open = label.find('(');
                const std::string where = label.substr(open + 1, label.size() - open - 2);
                block.push_back(ast::Call(global(label.substr(0, open)), {ast::RValue(ast::Global(sanitizeIdentifier(where))), std::move(value)}));
                break;
            }
            ast::LValue target = vregTarget(n);
            block.push_back(ast::Assign({std::move(target)}, {std::move(value)}));
            break;
        }
        case Kind::Store:
            block.push_back(ast::Assign({ast::LValue(ast::Index(at(n, 0, budget), at(n, 1, budget)))}, {at(n, 2, budget)}));
            break;
        case Kind::Call:
        {
            if (inlineCall(n))
                break; // written where its result is used
            ast::RValue call = callValue(n, budget);
            if (r.uses.count(n.seq) || pinned.count(n.seq))
            {
                const auto last = lastPart.find(n.seq);
                const std::uint16_t parts = last == lastPart.end() ? 0 : last->second;
                std::vector<ast::LValue> targets;
                for (std::uint16_t part = 0; part <= parts; ++part)
                    targets.push_back(target(result(n, part)));
                block.push_back(ast::Assign(std::move(targets), {std::move(call)}));
            }
            else if (const auto* plain = call.as<ast::Call>())
                block.push_back(*plain);
            else if (const auto* method = call.as<ast::MethodCall>())
                block.push_back(*method);
            if (n.flags & kSkipped)
                block.push_back(ast::Comment{"(probe: not performed)"});
            break;
        }
        case Kind::Return:
        {
            std::vector<ast::RValue> values;
            for (std::size_t i = 0; i < n.operands.size(); ++i)
                values.push_back(at(n, i, budget));
            // The end of an explored path or a callback is where it returned;
            // anywhere else the run went on past it.
            if (lastOfPath)
            {
                ast::Return ret;
                ret.values = std::move(values);
                block.push_back(std::move(ret));
                break;
            }
            std::string text;
            for (const ast::RValue& value : values)
                text += (text.empty() ? " " : ", ") + ast::toString(value);
            block.push_back(ast::Comment{"returns" + text});
            break;
        }
        case Kind::Jcc:
            jump(block, n);
            break;
        case Kind::VJump:
            virtualJump(block, n);
            break;
        case Kind::Origin:
            if (auto value = expression(n.seq, 0, budget); value.is<ast::Call>())
                block.push_back(*value.as<ast::Call>());
            break;
        default:
            break;
        }
    }

    // The whole listing: the run, then every function found (whose results
    // are what the code after their calls reads), assembled with the
    // functions first.
    ast::Block renderProgram()
    {
        built.clear();
        functionInputs.clear();
        regions.clear();
        regionOf.clear();
        foldedInto.clear();
        currentRegion = -1;
        context = -1;
        scope = 0;
        written.clear();
        inputs.clear();
        ast::Block run = renderItems(0, 0, sequences[0].items.size(), false);
        const ast::LocalSet runInputs = inputs;

        ast::Block chunk;
        std::size_t printedLoops = 0;
        for (const Loop& loop : loops)
            if (sequences[loop.body].printed)
                ++printedLoops;
        std::size_t probes = 0;
        for (const Exploration& probe : e.explorations)
            probes += r.bySeq.count(probe.kind == 1 ? probe.callSeq : probe.jccSeq) ? 1 : 0;
        header = "thread " + std::to_string(threadNumber) + ": " + std::to_string(log.size()) + " entries, "
            + std::to_string(statementCount) + " statements; " + std::to_string(functions.size()) + " function(s) and "
            + std::to_string(printedLoops) + " loop(s) rebuilt from blocks of " + std::to_string(minBlock)
            + "+ instructions repeated; " + std::to_string(probes) + " probe(s)"
            + (e.dropped ? ", " + std::to_string(e.dropped) + " dropped (maxoutput)" : std::string())
            + (truncated ? "; the search for repeats stopped early" : "");
        chunk.push_back(ast::Comment{"symbolic.decompile(): " + header});
        for (const int index : functionOrder)
        {
            Function& f = functions[index];
            const int printed = f.occurrences[0];
            const Occurrence& o = occurrences[printed];
            context = printed;
            scope = f.number;
            written.clear();
            inputs.clear();
            auto function = std::make_shared<ast::Function>();
            function->name = functionName(f);
            ast::Block body = renderItems(o.sequence, o.begin, o.end, false);
            if (!f.returns.empty())
            {
                ast::Return ret;
                for (std::size_t k = 0; k < f.returns.size(); ++k)
                    ret.values.push_back(reference(f.returns[k].first, f.returns[k].second, 32));
                body.push_back(std::move(ret));
            }
            function->body = std::move(body);
            std::vector<ast::RcLocal> parameters;
            for (const ParamKey& key : f.params)
                parameters.push_back(f.paramLocals.at(key));
            function->parameters = parameters;
            functionInputs[function.get()] = inputs;
            built.push_back({function, parameters});
            const int region = openRegion(chunk, kRegionFunction, static_cast<std::uint64_t>(index));
            chunk.push_back(ast::Comment{functionName(f) + ": " + std::to_string(f.weight) + " instructions, called "
                                         + std::to_string(f.occurrences.size()) + " times"});
            ast::Closure closure;
            closure.function = function;
            chunk.push_back(ast::Assign({ast::LValue(ast::Global(functionName(f)))}, {ast::RValue(std::move(closure))}));
            closeRegion(chunk, region);
        }
        context = -1;
        scope = 0;
        for (ast::Statement& statement : run)
            chunk.push_back(std::move(statement));
        inputs = runInputs;
        return chunk;
    }

    // ------------------------------------------------------------ assembly

    static std::string padded(std::string text, std::size_t width)
    {
        if (text.size() < width)
            text.append(width - text.size(), ' ');
        return text;
    }

    static void asmLine(std::string& out, int depth, const std::string& line)
    {
        out.append(static_cast<std::size_t>(depth) * 4, ' ');
        out += line;
        out += '\n';
    }

    std::string sourceLine(int line) const
    {
        if (line < 1 || line > static_cast<int>(sourceLines.size()))
            return std::string();
        const std::string& text = sourceLines[static_cast<std::size_t>(line - 1)];
        const std::size_t start = text.find_first_not_of(" \t");
        return start == std::string::npos ? std::string() : text.substr(start);
    }

    static std::string lineRange(const Region& region)
    {
        return region.last > region.first ? "[" + std::to_string(region.first) + "-" + std::to_string(region.last) + "]"
                                          : "[" + std::to_string(region.first) + "]";
    }

    // The listing's lines a statement or a call became, as comments above its
    // instructions: `; [12] print("out", R10)`.
    void computeLineOwners()
    {
        lineOwner.assign(sourceLines.size() + 1, -1);
        for (std::size_t id = 0; id < regions.size(); ++id)
        {
            const Region& region = regions[id];
            for (int line = std::max(1, region.first); line <= region.last && line < static_cast<int>(lineOwner.size()); ++line)
            {
                int& holder = lineOwner[static_cast<std::size_t>(line)];
                if (holder < 0)
                {
                    holder = static_cast<int>(id);
                    continue;
                }
                const Region& held = regions[static_cast<std::size_t>(holder)];
                if (region.last - region.first < held.last - held.first)
                    holder = static_cast<int>(id); // the inner one
            }
        }
    }

    void asmSource(std::string& out, int depth, int kind, std::uint64_t key, std::uint64_t seq)
    {
        const auto found = regionOf.find({kind, key});
        const Region* region = found == regionOf.end() ? nullptr : &regions[static_cast<std::size_t>(found->second)];
        if (region && region->last >= region->first)
        {
            // its own lines: not those of a part inside it (a side explored)
            std::vector<int> own;
            for (int line = region->first; line <= region->last; ++line)
                if (line < static_cast<int>(lineOwner.size()) && lineOwner[static_cast<std::size_t>(line)] == found->second)
                    own.push_back(line);
            if (own.empty())
            {
                asmLine(out, depth, "; " + asmSpan(kind, key));
                return;
            }
            constexpr std::size_t kShown = 8;
            for (std::size_t i = 0; i < own.size() && i < kShown; ++i)
                asmLine(out, depth, "; [" + std::to_string(own[i]) + "] " + sourceLine(own[i]));
            if (own.size() > kShown)
                asmLine(out, depth, "; ... " + std::to_string(own.size() - kShown) + " more line(s), to [" + std::to_string(own.back()) + "]");
            return;
        }
        if (const auto folded = foldedInto.find(seq); folded != foldedInto.end())
        {
            const Region& into = regions[static_cast<std::size_t>(folded->second)];
            if (into.last >= into.first)
            {
                asmLine(out, depth, "; written inside " + lineRange(into) + " " + sourceLine(into.first));
                return;
            }
        }
        // the jcc that splits a loop's iterations is its `until`
        if (kind == kRegionStatement)
            for (std::size_t l = 0; l < loops.size(); ++l)
                if (loops[l].control == key)
                    if (const Region* loop = regionFor(kRegionLoop, l); loop && loop->last >= loop->first)
                    {
                        asmLine(out, depth, "; [" + std::to_string(loop->last) + "] " + sourceLine(loop->last) + "    (the loop's condition)");
                        return;
                    }
        asmLine(out, depth, "; (no line of its own in the listing)");
    }

    // A container's opening line (`repeat`, `if not ... then`), past its
    // comments, with the lines it spans.
    std::string asmSpan(int kind, std::uint64_t key) const
    {
        const Region* region = regionFor(kind, key);
        if (!region || region->last < region->first)
            return kind == kRegionCallback ? "(no statements: `function(...) end` in the listing)" : "(no lines in the listing)";
        // past its comments and, for an explored side, the declaration of
        // the registers hoisted above its `if`
        int line = region->first;
        while (line < region->last
               && (sourceLine(line).rfind("--", 0) == 0
                   || (kind == kRegionExplore && sourceLine(line).rfind("local ", 0) == 0 && sourceLine(line).find('=') == std::string::npos)))
            ++line;
        return std::string(kind == kRegionCallback ? "its body " : "") + lineRange(*region) + " " + sourceLine(line);
    }

    // An instruction of the log: its seq (what the #n of other operands name),
    // its opcode, its operands and its note, in columns.
    void asmInstruction(std::string& out, int depth, const Entry& n)
    {
        std::string instruction = n.text;
        std::string note;
        if (const std::size_t semicolon = n.text.find(" ; "); semicolon != std::string::npos)
        {
            instruction = n.text.substr(0, semicolon);
            note = n.text.substr(semicolon + 3);
        }
        const std::size_t space = instruction.find(' ');
        const std::string opcode = instruction.substr(0, space);
        const std::string operands = space == std::string::npos ? std::string() : instruction.substr(space + 1);
        std::string line = padded("#" + std::to_string(n.seq), 9) + padded(opcode, 14) + padded(operands, 22) + "; " + note;
        if (n.flags & kReal)
            line += " [real]";
        if (n.flags & kSkipped)
            line += " [not performed]";
        asmLine(out, depth, line);
    }

    // A statement: the lines it became, the instructions of its step, then --
    // for a jcc -- the sides it explored, and -- for a call -- the callbacks it
    // was handed.
    void asmStatement(std::string& out, std::size_t index, int depth)
    {
        const EntryPtr nHeld = log[index];
        const Entry& n = *nHeld;
        asmSource(out, depth, kRegionStatement, index, n.seq);
        if (const auto step = stepInstructions.find(index); step != stepInstructions.end())
            for (const std::size_t at : step->second)
                asmInstruction(out, depth, *log[at]);
        else
            asmInstruction(out, depth, n);
        if (n.kind == Kind::Jcc)
        {
            if (n.inverted)
            {
                asmLine(out, depth, "; inverted by the jcc callback: the run took the side the program would not");
                return;
            }
            const auto probes = jumpProbes.find(n.seq);
            if (probes == jumpProbes.end())
            {
                asmLine(out, depth, "; the other side was not explored");
                return;
            }
            for (const Exploration* probe : probes->second)
            {
                const int target = probe->direction == 1 ? n.target : n.fallthrough;
                asmLine(out, depth, "EXPLORE " + std::string(probe->direction == 1 ? "taken" : "fallthrough") + " (pc " + std::to_string(target)
                                        + ")    ; " + asmSpan(kRegionExplore, probe->id));
                asmLine(out, depth, "; jcc evaluation, up to the limit: the side not taken; " + endingText(*probe));
                if (const auto path = probeSequence.find(probe->id); path != probeSequence.end())
                    asmItems(out, path->second, 0, sequences[path->second].items.size(), depth + 1);
                asmLine(out, depth, "END");
            }
            return;
        }
        if (n.kind == Kind::VJump)
        {
            const auto probes = jumpProbes.find(n.seq);
            if (probes == jumpProbes.end())
                return;
            for (const Exploration* probe : probes->second)
            {
                asmLine(out, depth, "EXPLORE vip = " + n.value + "    ; " + asmSpan(kRegionExplore, probe->id));
                asmLine(out, depth, "; virtual jump, up to the limit: the side not taken; " + endingText(*probe));
                if (const auto path = probeSequence.find(probe->id); path != probeSequence.end())
                    asmItems(out, path->second, 0, sequences[path->second].items.size(), depth + 1);
                asmLine(out, depth, "END");
            }
            return;
        }
        if (n.kind == Kind::Call)
            if (const auto probes = callbackProbes.find(n.seq); probes != callbackProbes.end())
                for (const Exploration* probe : probes->second)
                {
                    asmLine(out, depth, "CALLBACK argument " + std::to_string(probe->argument) + "    ; " + asmSpan(kRegionCallback, probe->id));
                    asmLine(out, depth, "; callback probe; " + endingText(*probe));
                    if (const auto path = probeSequence.find(probe->id); path != probeSequence.end())
                        asmItems(out, path->second, 0, sequences[path->second].items.size(), depth + 1);
                    asmLine(out, depth, "END");
                }
    }

    void asmLoop(std::string& out, std::size_t index, int depth)
    {
        const Loop& loop = loops[index];
        std::uint64_t weight = 0;
        for (const Item& item : sequences[loop.body].items)
            weight += item.weight;
        const std::string control = "#" + std::to_string(log[loop.control]->seq);
        asmLine(out, depth, "LOOP    ; " + asmSpan(kRegionLoop, index));
        asmLine(out, depth, "; " + std::to_string(loop.iterations) + " iterations of the same " + std::to_string(weight)
                                + " instructions, split by the jcc " + control + "; one iteration:");
        asmItems(out, loop.body, 0, sequences[loop.body].items.size(), depth + 1);
        const Region* region = regionFor(kRegionLoop, index);
        asmLine(out, depth, "ENDLOOP    ; until the jcc " + control + " goes the other way"
                                + (region && region->last >= region->first ? "; [" + std::to_string(region->last) + "] " + sourceLine(region->last)
                                                                           : std::string()));
    }

    void asmItems(std::string& out, int s, std::size_t begin, std::size_t end, int depth)
    {
        for (std::size_t p = begin; p < end;)
        {
            if (const int child = callAt(s, p); child >= 0)
            {
                const Occurrence& o = occurrences[child];
                asmSource(out, depth, kRegionCall, static_cast<std::uint64_t>(child), 0);
                asmLine(out, depth, "CALL " + functionName(functions[o.function]) + "    ; a copy of it: " + std::to_string(o.statements.size())
                                        + " statement(s), instructions #" + std::to_string(o.lo + 1) + " to #" + std::to_string(o.hi));
                p = o.end;
                continue;
            }
            const Item item = sequences[s].items[p];
            if (item.loop)
                asmLoop(out, item.index, depth);
            else
                asmStatement(out, item.index, depth);
            ++p;
        }
    }
};

// *** THE RECONSTRUCTION, AS LUAU ASSEMBLY. *** What decompile() turns into
// Luau, before it does: the same functions (printed once, a CALL at every
// copy), loops, explored sides and callback probes, each statement as the
// instructions C-symbolized for it, in execution order, each with its seq --
// and above each part, the lines of the listing it became.
std::string Decompiler::assembly()
{
    computeLineOwners();
    std::string out = "; symbolic.decompile() assembly: " + header + "\n";
    out += "; [n] is line n of the decompiled listing (the first result); #n is the entry of seq n, what an operand's #n names.\n";
    out += "; " + padded("#seq", 9) + padded("opcode", 14) + padded("operands", 22) + "; note\n";
    for (const int index : functionOrder)
    {
        const Function& f = functions[index];
        const Occurrence& o = occurrences[f.occurrences[0]];
        context = f.occurrences[0];
        out += "\n; " + std::string(70, '=') + "\n";
        out += "; " + functionName(f) + "  " + asmSpan(kRegionFunction, static_cast<std::uint64_t>(index)) + "\n";
        out += "; " + std::to_string(f.weight) + " instructions, called " + std::to_string(f.occurrences.size()) + " times; "
            + std::to_string(f.params.size()) + " parameter(s), " + std::to_string(f.returns.size()) + " result(s)\n";
        out += "; " + std::string(70, '=') + "\n";
        out += functionName(f) + ":\n";
        asmItems(out, o.sequence, o.begin, o.end, 1);
        out += "END " + functionName(f) + "\n";
    }
    context = -1;
    out += "\n; " + std::string(70, '=') + "\n; main: the run\n; " + std::string(70, '=') + "\nmain:\n";
    asmItems(out, 0, 0, sequences[0].items.size(), 1);
    out += "END main\n";
    return out;
}

std::string Decompiler::run()
{
    for (std::size_t index = 0; index < log.size(); ++index)
    {
        const EntryPtr held = log.at(index);
        const Entry& n = *held;
        for (std::size_t i = 0; i < n.operands.size() && i < n.parts.size(); ++i)
            if (n.operands[i].first && n.parts[i])
            {
                std::uint16_t& last = lastPart[n.operands[i].first];
                last = std::max(last, n.parts[i]);
            }
    }
    // V<n>: a virtual function (what a vpc rule names), by first appearance
    {
        std::vector<std::size_t> bySeq(log.size());
        for (std::size_t i = 0; i < bySeq.size(); ++i)
            bySeq[i] = i;
        std::sort(bySeq.begin(), bySeq.end(), [&](std::size_t a, std::size_t b) { return log[a]->seq < log[b]->seq; });
        for (const std::size_t index : bySeq)
            if (const void* vfunc = log[index]->vfunc)
                r.functionNames.try_emplace(address(vfunc), static_cast<int>(r.functionNames.size()) + 1);
    }
    for (const Exploration& probe : e.explorations)
    {
        probeById[probe.id] = &probe;
        if (probe.kind == 1)
            callbackProbes[probe.callSeq].push_back(&probe);
        else if (probe.jccSeq)
            jumpProbes[probe.jccSeq].push_back(&probe);
    }
    for (auto& [key, probes] : jumpProbes)
        std::sort(probes.begin(), probes.end(), [](const Exploration* a, const Exploration* b) { return a->id < b->id; });

    buildSequences();
    findFunctions();
    paintOwners();
    pairOccurrences();
    findSharedFiles();

    // What a function takes and hands back is found while printing the code
    // around its calls and its own body; print until nothing new turns up.
    for (int pass = 0; pass < 16; ++pass)
    {
        grew = false;
        renderProgram();
        if (!grew)
            break;
    }
    ast::Block chunk = renderProgram();
    const ast::LocalSet chunkInputs = inputs;

    // The decompiler's own pass: each function declares its locals where
    // they are first used.
    for (auto& [function, parameters] : built)
    {
        ast::BlockPtr body = ast::makeBlock(std::move(function->body));
        ast::LocalSet visible(parameters.begin(), parameters.end());
        if (const auto found = functionInputs.find(function.get()); found != functionInputs.end())
            visible.insert(found->second.begin(), found->second.end());
        ast::declareLocals(body, visible);
        function->body = std::move(*body);
    }
    {
        ast::BlockPtr body = ast::makeBlock(std::move(chunk));
        ast::declareLocals(body, chunkInputs);
        chunk = std::move(*body);
    }
    // Names are set where the locals are made. The naming pass is not run:
    // it keeps names unique across nested functions, and a callback's R1 is
    // not its caller's R1.
    // The region markers come out here, their lines kept.
    return stripRegions(ast::formatBlock(chunk)) + "\n";
}

// One thread's listing, and the reconstruction it was made from as Luau
// assembly.
std::pair<std::string, std::string> decompile(Engine& e, int minBlock, const ThreadLog& entries, std::size_t thread)
{
    try
    {
        Decompiler decompiler(e, minBlock, entries, thread);
        std::string source = decompiler.run();
        std::string assembly = decompiler.assembly();
        return {std::move(source), std::move(assembly)};
    }
    catch (const std::exception& error)
    {
        return {std::string("-- symbolic.decompile() failed: ") + error.what() + "\n",
            std::string("; symbolic.decompile() failed: ") + error.what() + "\n"};
    }
}

// *** THE OUTPUT, SPLIT BY THREAD. *** (owner, 2026-10-12) Each thread has an
// output table of its own (Entry::thread, numbered in the order the threads
// first wrote one); together they are the whole output. Rebuilding one log of
// every thread interleaved two programs instruction by instruction wherever
// two threads ran in turn -- coroutines, task.spawn, handlers -- so no block
// repeated and no order held. Thread n's entries, in order; at least one
// table, empty when nothing was output.
std::vector<ThreadLog> threadLogs(const Engine& e)
{
    std::vector<ThreadLog> logs(std::max<std::size_t>(1, e.outputThreads), ThreadLog(&e.output));
    for (std::size_t i = 0; i < e.output.size(); ++i)
    {
        // an SC-symbolic event never C-symbolized is not in the final output
        if (e.scHidden(i))
            continue;
        const std::size_t n = e.output.threadOf(i) ? e.output.threadOf(i) : 1;
        if (n > logs.size())
            logs.resize(n, ThreadLog(&e.output));
        logs[n - 1].push_back(i);
    }
    return logs;
}

// symbolic.decompile(LX [, { minblock = n }]) -> sources, assemblies: per
// thread, its listing and the reconstruction it was decompiled from as Luau
// assembly, {[1] = thread 1's, [2] = thread 2's, ...}; minblock (default 20)
// is how many instructions a block needs before two copies of it make a
// function, or a loop.
int lDecompile(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.decompile");
    int minBlock = 20;
    if (lua_istable(L, 1))
    {
        lua_getfield(L, 1, "minblock");
        if (lua_isnumber(L, -1))
            minBlock = std::max(1, static_cast<int>(lua_tointeger(L, -1)));
        lua_pop(L, 1);
    }
    DebuggerAllocationScope scope(L);
    // local sources, assemblies = symbolic.decompile(LX)
    const std::vector<ThreadLog> logs = threadLogs(e);
    lua_createtable(L, static_cast<int>(logs.size()), 0);
    lua_createtable(L, static_cast<int>(logs.size()), 0);
    for (std::size_t i = 0; i < logs.size(); ++i)
    {
        const auto [source, assembly] = decompile(e, minBlock, logs[i], i + 1);
        lua_pushlstring(L, source.data(), source.size());
        lua_rawseti(L, -3, static_cast<int>(i + 1));
        lua_pushlstring(L, assembly.data(), assembly.size());
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 2;
}

int lClear(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.clear");
    e.output.clear();
    e.scByIndex.clear();
    e.dropped = 0;
    e.explorations.clear();
    // the thread numbering starts again with the next output
    e.outputThreads = 0;
    e.orphanThread = 0;
    for (auto& [thread, ts] : e.threads)
        ts.outputThread = 0;
    e.delivered = 0;
    e.droppedDelivered = 0;
    return 0;
}

int lStats(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.stats");
    // stats(LX, true): what each store holds too; stats(LX, "heap"): and a walk
    // of the heaps
    const bool breakdown = lua_toboolean(L, 1) != 0;
    const bool walkHeaps = lua_type(L, 1) == LUA_TSTRING && std::string_view(lua_tostring(L, 1)) == "heap";
    DebuggerAllocationScope scope(L);
    lua_createtable(L, 0, 32);
    lua_pushinteger(L, e.vmLevel);
    lua_setfield(L, -2, "level");
    lua_pushboolean(L, e.enabled);
    lua_setfield(L, -2, "enabled");
    lua_pushnumber(L, static_cast<double>(e.voided));
    lua_setfield(L, -2, "voided");
    // history_void and history_forget declarations
    std::size_t poisons = 0;
    std::size_t forgets = 0;
    const auto countMark = [&](const Poison& mark) { ++(mark.mode == kForget ? forgets : poisons); };
    for (const auto& [where, list] : e.regPoisons)
        for (const Poison& mark : list)
            countMark(mark);
    for (const auto& [where, list] : e.slotPoisons)
        for (const Poison& mark : list)
            countMark(mark);
    for (const auto& [object, list] : e.bufferPoisons)
        for (const BufferPoison& mark : list)
            countMark(mark.poison);
    lua_pushnumber(L, static_cast<double>(poisons));
    lua_setfield(L, -2, "poisons");
    lua_pushnumber(L, static_cast<double>(forgets));
    lua_setfield(L, -2, "forgotten");
    lua_pushnumber(L, static_cast<double>(e.historyCuts));
    lua_setfield(L, -2, "historycuts");
    lua_pushnumber(L, static_cast<double>(e.tsymStates.size()));
    lua_setfield(L, -2, "tsymstates");
    lua_pushnumber(L, static_cast<double>(e.exemptSlots.size() + e.exemptBytes.size()));
    lua_setfield(L, -2, "removed");
    lua_pushnumber(L, static_cast<double>(e.instructions));
    lua_setfield(L, -2, "instructions");
    lua_pushnumber(L, static_cast<double>(e.nodesCreated));
    lua_setfield(L, -2, "nodes");
    lua_pushnumber(L, static_cast<double>(e.nodes.empty() ? 0 : e.nodes.size() - 1 - e.freeNodes.size()));
    lua_setfield(L, -2, "live");
    lua_pushnumber(L, static_cast<double>(e.output.size()));
    lua_setfield(L, -2, "symbolized");
    lua_pushnumber(L, static_cast<double>(e.dropped));
    lua_setfield(L, -2, "dropped");
    lua_pushnumber(L, static_cast<double>(e.heap.size()));
    lua_setfield(L, -2, "heapshadows");
    lua_pushnumber(L, static_cast<double>(e.containers.size()));
    lua_setfield(L, -2, "containers");
    lua_pushnumber(L, static_cast<double>(e.explorations.size()));
    lua_setfield(L, -2, "explorations");
    // instance tracing: the events it made, the SC-symbolic ones among them
    // and how many of those were C-symbolized, the instances it watches
    lua_pushnumber(L, static_cast<double>(e.instanceEvents));
    lua_setfield(L, -2, "instance_events");
    lua_pushnumber(L, static_cast<double>(e.scEvents.size()));
    lua_setfield(L, -2, "sc_events");
    lua_pushnumber(L, static_cast<double>(e.scConvertedCount));
    lua_setfield(L, -2, "sc_converted");
    lua_pushnumber(L, static_cast<double>(e.traced.size()));
    lua_setfield(L, -2, "traced_instances");
    // symbolic.vip, since it was declared: the writes found (on the run and
    // on paths), put to its callback, and explored
    if (e.vip.declared)
    {
        lua_createtable(L, 0, 3);
        lua_pushnumber(L, static_cast<double>(e.vip.writes));
        lua_setfield(L, -2, "writes");
        lua_pushnumber(L, static_cast<double>(e.vip.asked));
        lua_setfield(L, -2, "asked");
        lua_pushnumber(L, static_cast<double>(e.vip.explored));
        lua_setfield(L, -2, "explored");
        lua_setfield(L, -2, "vip");
    }
    lua_pushnumber(L, static_cast<double>(e.threads.size()));
    lua_setfield(L, -2, "threads");
    lua_pushnumber(L, static_cast<double>(e.historyNodes));
    lua_setfield(L, -2, "historynodes");
    lua_pushnumber(L, e.gcSeconds);
    lua_setfield(L, -2, "gctime");
    lua_pushnumber(L, static_cast<double>(e.rcFreed));
    lua_setfield(L, -2, "rcfreed");
    lua_pushboolean(L, e.realMode);
    lua_setfield(L, -2, "realmode");
    lua_pushnumber(L, static_cast<double>(e.realInstructions));
    lua_setfield(L, -2, "realinstructions");
    lua_pushnumber(L, static_cast<double>(e.reclaims));
    lua_setfield(L, -2, "reclaims");
    lua_pushnumber(L, static_cast<double>(e.heldLast));
    lua_setfield(L, -2, "held");
    lua_pushnumber(L, static_cast<double>(e.liveBytes));
    lua_setfield(L, -2, "livebytes");
    lua_pushnumber(L, static_cast<double>(e.store.records));
    lua_setfield(L, -2, "spilled");
    lua_pushnumber(L, static_cast<double>(e.store.bytes));
    lua_setfield(L, -2, "spilledbytes");
    lua_pushnumber(L, static_cast<double>(e.store.segments.size()));
    lua_setfield(L, -2, "segments");
    lua_pushnumber(L, static_cast<double>(e.store.readIn.loads()));
    lua_setfield(L, -2, "segmentloads");
    lua_pushnumber(L, static_cast<double>(e.store.readIn.bytes()));
    lua_setfield(L, -2, "loadedbytes");
    lua_pushnumber(L, static_cast<double>(e.slotWrites.size()));
    lua_setfield(L, -2, "slots");
    lua_pushnumber(L, static_cast<double>(e.bufferHist.size()));
    lua_setfield(L, -2, "buffers");
    lua_pushnumber(L, static_cast<double>(e.bufferRuns));
    lua_setfield(L, -2, "bufferruns");
    // the C-symbolic output's segments: how many, how many on disk and their
    // bytes, segments read back, and the bytes in memory and read in
    lua_pushnumber(L, static_cast<double>(e.output.segments()));
    lua_setfield(L, -2, "outputsegments");
    lua_pushnumber(L, static_cast<double>(e.output.storedSegments()));
    lua_setfield(L, -2, "outputstored");
    lua_pushnumber(L, static_cast<double>(e.output.storedBytes()));
    lua_setfield(L, -2, "outputstoredbytes");
    lua_pushnumber(L, static_cast<double>(e.output.loads()));
    lua_setfield(L, -2, "outputloads");
    lua_pushnumber(L, static_cast<double>(e.output.inMemory()));
    lua_setfield(L, -2, "outputbytes");
    lua_pushnumber(L, static_cast<double>(e.output.readInMemory()));
    lua_setfield(L, -2, "outputreadinbytes");
    lua_pushnumber(L, static_cast<double>(e.output.indexMemory()));
    lua_setfield(L, -2, "outputindexbytes");
    if (breakdown)
    {
        // stats(LX, true): what each store holds, in bytes (an estimate,
        // heap blocks included), and the process's committed private bytes
        lua_createtable(L, 0, 16);
        std::uint64_t sum = 0;
        for (const auto& [name, bytes] : e.memoryBreakdown())
        {
            lua_pushnumber(L, static_cast<double>(bytes));
            lua_setfield(L, -2, name);
            sum += bytes;
        }
        lua_pushnumber(L, static_cast<double>(sum));
        lua_setfield(L, -2, "total");
        lua_pushnumber(L, static_cast<double>(custom_luau::processPrivateBytes()));
        lua_setfield(L, -2, "process");
        // the Luau heap, the host's part of it (the debugger and its script),
        // and the host's own collections (src/HostCollector.cpp)
        lua_pushnumber(L, static_cast<double>(L->global->totalbytes));
        lua_setfield(L, -2, "luaheap");
        lua_pushnumber(L, static_cast<double>(L->global->memcatbytes[kDebuggerMemoryCategory]));
        lua_setfield(L, -2, "luahost");
        const HostCollectorStats host = hostCollectorStats();
        lua_pushnumber(L, static_cast<double>(host.collections));
        lua_setfield(L, -2, "hostcollections");
        lua_pushnumber(L, static_cast<double>(host.freedBytes));
        lua_setfield(L, -2, "hostfreed");
        lua_pushnumber(L, host.seconds);
        lua_setfield(L, -2, "hostgctime");
        // the guest's buffers: in memory, in the file, and how often the file's
        // pages in memory were let go
        const custom_luau::BufferUse buffers = custom_luau::bufferUse();
        lua_pushnumber(L, static_cast<double>(buffers.inMemory));
        lua_setfield(L, -2, "buffersmemory");
        lua_pushnumber(L, static_cast<double>(buffers.onDisk));
        lua_setfield(L, -2, "buffersdisk");
        lua_pushnumber(L, static_cast<double>(buffers.views));
        lua_setfield(L, -2, "bufferviews");
        lua_pushnumber(L, static_cast<double>(buffers.stored));
        lua_setfield(L, -2, "bufferstored");
        lua_pushnumber(L, static_cast<double>(buffers.trims));
        lua_setfield(L, -2, "buffertrims");
        // every other allocation of the Luau state, the same way
        const custom_luau::BufferUse luauHeap = custom_luau::heapUse();
        lua_pushnumber(L, static_cast<double>(luauHeap.inMemory));
        lua_setfield(L, -2, "luaumemory");
        lua_pushnumber(L, static_cast<double>(luauHeap.onDisk));
        lua_setfield(L, -2, "luaudisk");
        lua_pushnumber(L, static_cast<double>(luauHeap.views));
        lua_setfield(L, -2, "luauviews");
        lua_pushnumber(L, static_cast<double>(luauHeap.stored));
        lua_setfield(L, -2, "luaustored");
        lua_pushnumber(L, static_cast<double>(luauHeap.trims));
        lua_setfield(L, -2, "luautrims");
        if (walkHeaps)
        {
            // stats(LX, "heap"): also walk the heaps (slow)
            const custom_luau::HeapUse heap = custom_luau::processHeapUse();
            lua_pushnumber(L, static_cast<double>(heap.busy));
            lua_setfield(L, -2, "heapbusy");
            lua_pushnumber(L, static_cast<double>(heap.free));
            lua_setfield(L, -2, "heapfree");
            lua_pushnumber(L, static_cast<double>(heap.blocks));
            lua_setfield(L, -2, "heapblocks");
            lua_pushnumber(L, static_cast<double>(heap.committed));
            lua_setfield(L, -2, "heapcommitted");
            lua_pushstring(L, heap.sizes.c_str());
            lua_setfield(L, -2, "heapsizes");
        }
        lua_setfield(L, -2, "memory");
    }
    return 1;
}

int lOrigin(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.origin");
    ThreadState& ts = apiThread(L, e);
    if (!ts.cur.valid)
        luaL_error(L, "symbolic.origin: call it from a handler");
    const int reg = static_cast<int>(luaL_checkinteger(L, 1));
    const SymId s = e.slotSym(ts, L, ts.cur.baseOff + reg);
    if (!s)
    {
        lua_pushnil(L);
        return 1;
    }
    const Node& n = e.nodes[s];
    DebuggerAllocationScope scope(L);
    lua_createtable(L, 0, 6);
    lua_pushnumber(L, static_cast<double>(n.seq));
    lua_setfield(L, -2, "seq");
    lua_pushstring(L, kindName(n.kind));
    lua_setfield(L, -2, "kind");
    lua_pushstring(L, n.label.c_str());
    lua_setfield(L, -2, "label");
    lua_pushstring(L, n.value.c_str());
    lua_setfield(L, -2, "value");
    lua_pushboolean(L, n.concrete);
    lua_setfield(L, -2, "concrete");
    lua_pushinteger(L, static_cast<int>(n.history));
    lua_setfield(L, -2, "history");
    return 1;
}

int lExplored(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.explored");
    DebuggerAllocationScope scope(L);
    lua_createtable(L, static_cast<int>(e.explorations.size()), 0);
    int i = 0;
    for (const Exploration& x : e.explorations)
    {
        lua_createtable(L, 0, 14);
        lua_pushnumber(L, static_cast<double>(x.id));
        lua_setfield(L, -2, "id");
        // a vip path's `jcc` is its vjump entry
        lua_pushstring(L, x.kind == 1 ? "callback" : x.kind == 2 ? "vip" : "jcc");
        lua_setfield(L, -2, "kind");
        lua_pushinteger(L, x.level);
        lua_setfield(L, -2, "level");
        lua_pushnumber(L, static_cast<double>(x.parent));
        lua_setfield(L, -2, "parent");
        // the output table what it symbolized is in (0: it symbolized nothing
        // on a thread that had output nothing yet)
        lua_pushinteger(L, static_cast<lua_Integer>(x.thread));
        lua_setfield(L, -2, "thread");
        if (x.kind == 1)
        {
            lua_pushnumber(L, static_cast<double>(x.callSeq));
            lua_setfield(L, -2, "call");
            lua_pushinteger(L, x.argument);
            lua_setfield(L, -2, "argument");
        }
        lua_pushnumber(L, static_cast<double>(x.jccSeq));
        lua_setfield(L, -2, "jcc");
        lua_pushstring(L, address(x.proto).c_str());
        lua_setfield(L, -2, "proto");
        lua_pushinteger(L, x.pc);
        lua_setfield(L, -2, "pc");
        if (x.hasVpc)
        {
            lua_pushnumber(L, x.vpc);
            lua_setfield(L, -2, "vpc");
        }
        lua_pushstring(L, x.direction == 1 ? "taken" : x.direction == 2 ? "fallthrough" : "none");
        lua_setfield(L, -2, "explored");
        lua_pushstring(L, x.ended.c_str());
        lua_setfield(L, -2, "ended");
        if (!x.error.empty())
        {
            lua_pushstring(L, x.error.c_str());
            lua_setfield(L, -2, "error");
        }
        lua_pushinteger(L, x.instructions);
        lua_setfield(L, -2, "instructions");
        if (x.endPc >= 0)
        {
            lua_pushinteger(L, x.endPc);
            lua_setfield(L, -2, "endpc");
            lua_pushinteger(L, x.endLine);
            lua_setfield(L, -2, "endline");
            lua_pushstring(L, x.endOpcode.c_str());
            lua_setfield(L, -2, "endopcode");
            lua_pushstring(L, address(x.endProto).c_str());
            lua_setfield(L, -2, "endproto");
        }
        lua_pushnumber(L, static_cast<double>(x.emitted));
        lua_setfield(L, -2, "symbolized");
        if (!x.trace.empty())
        {
            lua_createtable(L, static_cast<int>(x.trace.size()), 0);
            for (std::size_t t = 0; t < x.trace.size(); ++t)
            {
                lua_pushstring(L, x.trace[t].c_str());
                lua_rawseti(L, -2, static_cast<int>(t) + 1);
            }
            lua_setfield(L, -2, "trace");
        }
        lua_rawseti(L, -2, ++i);
    }
    return 1;
}

int lProfile(lua_State* L)
{
    Engine& e = engine();
    const bool previous = e.profiling;
    if (!lua_isnoneornil(L, 1))
    {
        e.profiling = lua_toboolean(L, 1) != 0;
        if (e.profiling)
        {
            e.buildBuiltins(L);
            debuggerEnsureStepping(L);
        }
    }
    lua_pushboolean(L, previous);
    return 1;
}

int lProfiled(lua_State* L)
{
    Engine& e = engine();
    const int limit = static_cast<int>(luaL_optinteger(L, 1, 40));
    DebuggerAllocationScope scope(L);
    std::vector<std::pair<const void*, const TableProfile*>> tables;
    for (const auto& [t, prof] : e.tableProfiles)
        tables.emplace_back(t, &prof);
    std::sort(tables.begin(), tables.end(), [](const auto& a, const auto& b) {
        return a.second->reads + a.second->writes > b.second->reads + b.second->writes;
    });
    lua_createtable(L, 0, 2);
    lua_createtable(L, limit, 0);
    int written = 0;
    for (const auto& [t, prof] : tables)
    {
        if (written >= limit)
            break;
        lua_createtable(L, 0, 12);
        if (e.profileObjects)
        {
            const TValue* object = luaH_getnum(e.profileObjects, prof->id);
            if (ttistable(object))
            {
                luaC_threadbarrier(L);
                setobj(L, L->top, object);
                L->top++;
                lua_setfield(L, -2, "table");
            }
        }
        lua_pushstring(L, address(t).c_str());
        lua_setfield(L, -2, "address");
        lua_pushnumber(L, static_cast<double>(prof->reads));
        lua_setfield(L, -2, "reads");
        lua_pushnumber(L, static_cast<double>(prof->writes));
        lua_setfield(L, -2, "writes");
        lua_pushnumber(L, static_cast<double>(prof->numKeys));
        lua_setfield(L, -2, "numkeys");
        lua_pushnumber(L, static_cast<double>(prof->strKeys));
        lua_setfield(L, -2, "strkeys");
        if (prof->haveRange)
        {
            lua_pushnumber(L, prof->minKey);
            lua_setfield(L, -2, "minkey");
            lua_pushnumber(L, prof->maxKey);
            lua_setfield(L, -2, "maxkey");
        }
        const auto pushPairs = [&](const WhereCounts& counts, const char* field) {
            std::vector<std::pair<std::pair<const Proto*, int>, std::uint64_t>> sorted(counts.begin(), counts.end());
            std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
            lua_createtable(L, static_cast<int>(std::min<std::size_t>(sorted.size(), 8)), 0);
            int k = 0;
            for (const auto& [where, count] : sorted)
            {
                if (k >= 8)
                    break;
                lua_createtable(L, 0, 3);
                const std::string proto = address(where.first);
                e.knownProtos[proto] = where.first;
                lua_pushstring(L, proto.c_str());
                lua_setfield(L, -2, "proto");
                lua_pushinteger(L, where.second);
                lua_setfield(L, -2, "register");
                lua_pushnumber(L, static_cast<double>(count));
                lua_setfield(L, -2, "count");
                lua_rawseti(L, -2, ++k);
            }
            lua_setfield(L, -2, field);
        };
        pushPairs(prof->holders, "holders");
        pushPairs(prof->keyRegs, "keyregisters");
        {
            // pushPairs names the second field "register"; for upvalues it is
            // the 1-based upvalue index.
            std::vector<std::pair<std::pair<const Proto*, int>, std::uint64_t>> sorted(prof->upvalues.begin(), prof->upvalues.end());
            std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
            lua_createtable(L, static_cast<int>(std::min<std::size_t>(sorted.size(), 8)), 0);
            int k = 0;
            for (const auto& [where, count] : sorted)
            {
                if (k >= 8)
                    break;
                lua_createtable(L, 0, 3);
                const std::string proto = address(where.first);
                e.knownProtos[proto] = where.first;
                lua_pushstring(L, proto.c_str());
                lua_setfield(L, -2, "proto");
                lua_pushinteger(L, where.second);
                lua_setfield(L, -2, "upvalue");
                lua_pushnumber(L, static_cast<double>(count));
                lua_setfield(L, -2, "count");
                lua_rawseti(L, -2, ++k);
            }
            lua_setfield(L, -2, "upvalues");
        }
        lua_rawseti(L, -2, ++written);
    }
    lua_setfield(L, -2, "tables");

    std::vector<std::pair<const Proto*, ProtoProfile>> protos(e.protoProfiles.begin(), e.protoProfiles.end());
    std::sort(protos.begin(), protos.end(), [](const auto& a, const auto& b) {
        return a.second.instructions > b.second.instructions;
    });
    lua_createtable(L, limit, 0);
    written = 0;
    for (const auto& [p, prof] : protos)
    {
        if (written >= limit)
            break;
        lua_createtable(L, 0, 6);
        const std::string proto = address(p);
        e.knownProtos[proto] = p;
        lua_pushstring(L, proto.c_str());
        lua_setfield(L, -2, "proto");
        lua_pushstring(L, p->debugname ? getstr(p->debugname) : "");
        lua_setfield(L, -2, "name");
        lua_pushinteger(L, p->linedefined);
        lua_setfield(L, -2, "linedefined");
        lua_pushinteger(L, p->numparams);
        lua_setfield(L, -2, "params");
        lua_pushnumber(L, static_cast<double>(prof.instructions));
        lua_setfield(L, -2, "instructions");
        lua_pushnumber(L, static_cast<double>(prof.tableOps));
        lua_setfield(L, -2, "tableops");
        // Stable across runs, unlike the address: pass it back as proto = {...}.
        lua_createtable(L, 0, 7);
        lua_pushinteger(L, p->sizecode);
        lua_setfield(L, -2, "sizecode");
        lua_pushinteger(L, p->maxstacksize);
        lua_setfield(L, -2, "maxstack");
        lua_pushinteger(L, p->numparams);
        lua_setfield(L, -2, "params");
        lua_pushboolean(L, p->is_vararg);
        lua_setfield(L, -2, "vararg");
        lua_pushinteger(L, p->nups);
        lua_setfield(L, -2, "nups");
        lua_pushinteger(L, p->sizek);
        lua_setfield(L, -2, "sizek");
        lua_pushinteger(L, p->sizep);
        lua_setfield(L, -2, "sizep");
        lua_setfield(L, -2, "fingerprint");
        lua_rawseti(L, -2, ++written);
    }
    lua_setfield(L, -2, "protos");
    return 1;
}

// Luau's thread callback: (parent, L) on creation, (nullptr, L) as L is freed.
void (*gPreviousUserThread)(lua_State*, lua_State*) = nullptr;

void onUserThread(lua_State* parent, lua_State* L)
{
    if (!parent)
        for (const auto& level : levels())
            level->forgetThread(L);
    if (gPreviousUserThread)
        gPreviousUserThread(parent, L);
}

int lSkippedCall(lua_State* L)
{
    (void)L;
    return 0;
}

// The sink's every member: its level's stub, held as the upvalue.
int lSinkIndex(lua_State* L)
{
    lua_pushvalue(L, lua_upvalueindex(1));
    return 1;
}

// *** symbolic.csymlist(LX, {from, to} | last) ***
//
// The C-symbolized instructions of level LX in the order they were
// C-symbolized: positions from..to of that order (0 is the first, both
// included), or the last `last` of them, oldest first. The result counts from
// 0; each entry is { address, string, bytearray, extra } -- by index 1..4 and
// by those names: the instruction's address, its text, its bytes (4, or 8 with
// an aux word) and its symbolic data (the info table symbolized() hands out).
// For a callback that has to see exactly what an event just C-symbolized.
int lCsymlist(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.csymlist");
    const std::size_t total = e.output.size();
    std::size_t from = 0;
    std::size_t to = 0; // one past the last
    if (lua_istable(L, 1))
    {
        lua_rawgeti(L, 1, 1);
        lua_rawgeti(L, 1, 2);
        if (!lua_isnumber(L, -2) || !lua_isnumber(L, -1))
            luaL_error(L, "symbolic.csymlist: expected {from, to}: two positions, 0 being the first C-symbolized instruction");
        const lua_Integer first = lua_tointeger(L, -2);
        const lua_Integer last = lua_tointeger(L, -1);
        lua_pop(L, 2);
        if (first < 0 || last < first)
            luaL_error(L, "symbolic.csymlist: expected 0 <= from <= to");
        from = std::min<std::size_t>(static_cast<std::size_t>(first), total);
        to = std::min<std::size_t>(static_cast<std::size_t>(last) + 1, total);
    }
    else if (lua_type(L, 1) == LUA_TNUMBER)
    {
        const lua_Integer count = lua_tointeger(L, 1);
        if (count < 0)
            luaL_error(L, "symbolic.csymlist: `last` is how many, not %d", static_cast<int>(count));
        to = total;
        from = total - std::min<std::size_t>(static_cast<std::size_t>(count), total);
    }
    else
    {
        luaL_error(L, "symbolic.csymlist: expected (LX, {from, to}) or (LX, last)");
    }
    DebuggerAllocationScope scope(L);
    lua_createtable(L, static_cast<int>(to > from ? to - from - 1 : 0), 1);
    const int result = lua_gettop(L);
    for (std::size_t i = from; i < to; ++i)
    {
        const EntryPtr entryHeld = e.output[i];
        const Entry& entry = *entryHeld;
        lua_createtable(L, 4, 4);
        lua_pushstring(L, address(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(entry.address))).c_str());
        lua_pushvalue(L, -1);
        lua_rawseti(L, -3, 1);
        lua_setfield(L, -2, "address");
        lua_pushlstring(L, entry.text.data(), entry.text.size());
        lua_pushvalue(L, -1);
        lua_rawseti(L, -3, 2);
        lua_setfield(L, -2, "string");
        const bool twoWords = Luau::getOpLength(static_cast<LuauOpcode>(entry.opcode)) == 2;
        lua_createtable(L, twoWords ? 8 : 4, 0);
        int at = 0;
        for (const std::uint32_t word : {entry.insn, entry.aux})
        {
            for (int b = 0; b < 4; ++b)
            {
                lua_pushinteger(L, static_cast<int>((word >> (8 * b)) & 0xff));
                lua_rawseti(L, -2, ++at);
            }
            if (!twoWords)
                break;
        }
        lua_pushvalue(L, -1);
        lua_rawseti(L, -3, 3);
        lua_setfield(L, -2, "bytearray");
        pushEntryInfo(L, e, entry);
        lua_pushlstring(L, entry.text.data(), entry.text.size());
        lua_setfield(L, -2, "text");
        lua_pushnumber(L, static_cast<double>(i));
        lua_setfield(L, -2, "position");
        lua_pushvalue(L, -1);
        lua_rawseti(L, -3, 4);
        lua_setfield(L, -2, "extra");
        lua_rawseti(L, result, static_cast<int>(i - from));
    }
    return 1;
}

// symbolic.levels() -> how many VM levels there are: 1 until symbolic.vregs
// or symbolic.vcontext makes the next.
int lLevels(lua_State* L)
{
    lua_pushinteger(L, (engine(), static_cast<int>(levels().size())));
    return 1;
}

// A location tsym_remove and rh_poison take: a register of the stopped frame
// (its number, or the name of a local of the stopped function), {table, key},
// {buffer, offset, width}, or {function, upvalue}.
struct SlotArgument
{
    int what = -1; // 0 register, 1 table slot, 2 buffer bytes, 3 upvalue
    int reg = 0;
    std::string local;
    TValue object{};
    TValue key{};
    std::uint32_t offset = 0;
    std::uint32_t width = 0;
    Closure* closure = nullptr;
    int upvalue = 0;
};

SlotArgument slotArgument(lua_State* L, int index, const char* routine, bool upvalues)
{
    SlotArgument out;
    if (lua_type(L, index) == LUA_TNUMBER)
    {
        out.what = 0;
        out.reg = static_cast<int>(lua_tointeger(L, index));
        return out;
    }
    if (lua_type(L, index) == LUA_TSTRING)
    {
        out.what = 0;
        out.local = lua_tostring(L, index);
        return out;
    }
    if (lua_istable(L, index))
    {
        lua_rawgeti(L, index, 1);
        lua_rawgeti(L, index, 2);
        lua_rawgeti(L, index, 3);
        const int first = lua_gettop(L) - 2;
        if (lua_istable(L, first) && !lua_isnil(L, first + 1))
        {
            out.what = 1;
            out.object = *luaA_toobject(L, first);
            out.key = *luaA_toobject(L, first + 1);
        }
        else if (lua_isbuffer(L, first) && lua_isnumber(L, first + 1))
        {
            out.what = 2;
            out.object = *luaA_toobject(L, first);
            out.offset = static_cast<std::uint32_t>(std::max<lua_Integer>(0, lua_tointeger(L, first + 1)));
            out.width = static_cast<std::uint32_t>(std::max<lua_Integer>(1, lua_isnumber(L, first + 2) ? lua_tointeger(L, first + 2) : 1));
        }
        else if (upvalues && lua_isfunction(L, first) && !lua_iscfunction(L, first) && lua_isnumber(L, first + 1))
        {
            out.what = 3;
            out.closure = const_cast<Closure*>(static_cast<const Closure*>(lua_topointer(L, first)));
            out.upvalue = static_cast<int>(lua_tointeger(L, first + 1)) - 1;
            if (out.upvalue < 0 || out.upvalue >= out.closure->nupvalues)
                luaL_error(L, "%s: upvalue %d out of range", routine, out.upvalue + 1);
        }
        lua_pop(L, 3);
    }
    if (out.what < 0)
        luaL_error(L, "%s: argument %d: expected a register (its number or a local's name), {table, key} or {buffer, offset, "
                      "width}", routine, index);
    return out;
}

// The register a register location names in the stopped frame: a local by
// name is its binding live at the stopped instruction, or else its first.
int stoppedRegisterOf(lua_State* L, const ThreadState& ts, const SlotArgument& where, const char* routine)
{
    if (!ts.cur.valid || !ts.cur.proto)
        luaL_error(L, "%s: a register needs a stopped frame; call it from a handler", routine);
    if (where.local.empty())
        return where.reg;
    const Proto* p = ts.cur.proto;
    int found = -1;
    for (int i = 0; i < p->sizelocvars; ++i)
    {
        const LocVar& v = p->locvars[i];
        if (!v.varname || where.local != getstr(v.varname))
            continue;
        if (ts.cur.pc >= v.startpc && ts.cur.pc < v.endpc)
            return v.reg;
        if (found < 0)
            found = v.reg;
    }
    if (found < 0)
        luaL_error(L, "%s: no local named '%s' in the stopped function (debug info needs -g2)", routine, where.local.c_str());
    return found;
}

// *** symbolic.tsym_remove(LX, location, ...) ***
//
// The location stops being T-sym at level LX. The value it holds now is
// concrete there, and if it is that level's virtual context -- a register
// declared a vreg, a declared slot, a slot of a declared container, bytes of a
// declared buffer -- it stops being so: reading it starts no T-sym and writing
// it is no event, while the rest of a container's declaration stays (its other
// slots are still context). Other levels are not touched: a T-sym of L1 is not
// one of L2. Returns how many of the locations were T-sym or context there.
int lTsymRemove(lua_State* L)
{
    const char* routine = "symbolic.tsym_remove";
    Engine& e = levelArgument(L, routine);
    ThreadState& ts = apiThread(L, e);
    DebuggerAllocationScope scope(L);
    const int n = lua_gettop(L);
    int removed = 0;
    for (int i = 1; i <= n; ++i)
    {
        const SlotArgument where = slotArgument(L, i, routine, true);
        bool changed = false;
        switch (where.what)
        {
        case 0:
        {
            const int reg = stoppedRegisterOf(L, ts, where, routine);
            const std::ptrdiff_t slot = ts.cur.baseOff + reg;
            if (slot >= 0 && static_cast<std::size_t>(slot) < ts.stack.size() && ts.stack[slot].sym)
            {
                e.setSlot(ts, L, slot, 0);
                changed = true;
            }
            // a register declared a vreg in this function is one no more
            if (const auto it = e.protoRules.find(ts.cur.proto); it != e.protoRules.end())
            {
                std::vector<ProtoRule>& rules = it->second;
                const std::size_t before = rules.size();
                rules.erase(std::remove_if(rules.begin(), rules.end(),
                                [&](const ProtoRule& r) { return r.what == 2 && r.index == reg; }),
                    rules.end());
                changed = changed || rules.size() != before;
            }
            break;
        }
        case 1:
        {
            HeapKey k;
            if (!makeKey(where.object.value.gc, &where.key, k))
                luaL_error(L, "%s: that key cannot index a table", routine);
            if (e.heap.count(k))
            {
                e.heapSet(k, 0, nullptr, nullptr);
                changed = true;
            }
            changed = e.slotVregs.erase(k) > 0 || changed;
            const LuaTable* t = hvalue(&where.object);
            if (ttisstring(&where.key) && (t == L->gt || e.isEnvironment(L, ts, t)))
                changed = e.globalVregs.erase(std::string(getstr(tsvalue(&where.key)), tsvalue(&where.key)->len)) > 0 || changed;
            if (e.containerOf(L, ts, &where.object) >= 0)
                changed = e.exemptSlots.insert(k).second || changed;
            break;
        }
        case 2:
        {
            const void* b = where.object.value.gc;
            bool declared = e.containerOf(L, ts, &where.object) >= 0;
            for (const auto& [at, range] : e.bufferVregs)
                declared = declared
                    || (at.first == b && at.second < where.offset + where.width && where.offset < at.second + range.first);
            if (declared)
            {
                auto& ranges = e.exemptBytes[b];
                const std::pair<std::uint32_t, std::uint32_t> range{where.offset, where.width};
                if (std::find(ranges.begin(), ranges.end(), range) == ranges.end())
                {
                    ranges.push_back(range);
                    changed = true;
                }
            }
            break;
        }
        case 3:
        {
            const HeapKey k = Engine::upvalueKey(where.closure, where.upvalue);
            const TValue* ur = &where.closure->l.uprefs[where.upvalue];
            if (ttisupval(ur) && upvalue(ur)->v != &upvalue(ur)->u.value)
            {
                // open: a register of the frame that owns it
                const std::ptrdiff_t slot = upvalue(ur)->v - L->stack;
                if (slot >= 0 && slot < L->stacksize && static_cast<std::size_t>(slot) < ts.stack.size() && ts.stack[slot].sym)
                {
                    e.setSlot(ts, L, slot, 0);
                    changed = true;
                }
            }
            if (e.heap.count(k))
            {
                e.heapSet(k, 0, nullptr, nullptr);
                changed = true;
            }
            changed = e.upvalVregs.erase(k) > 0 || changed;
            if (const auto it = e.protoRules.find(where.closure->l.p); it != e.protoRules.end())
            {
                std::vector<ProtoRule>& rules = it->second;
                const std::size_t before = rules.size();
                rules.erase(std::remove_if(rules.begin(), rules.end(),
                                [&](const ProtoRule& r) { return r.what == 3 && r.index == where.upvalue; }),
                    rules.end());
                changed = changed || rules.size() != before;
            }
            break;
        }
        default:
            break;
        }
        removed += changed ? 1 : 0;
    }
    lua_pushinteger(L, removed);
    return 1;
}

// symbolic.tsym_reset(LX) -> count: the calling thread's T-symbols at that
// level cleared (Engine::resetTsyms). For a VM that runs another nested VM
// after the first one is done: the vregs/vcontext of the next are declared on
// a clean slate.
int lTsymReset(lua_State* L)
{
    Engine& e = levelArgument(L, "symbolic.tsym_reset");
    ThreadState& ts = apiThread(L, e);
    DebuggerAllocationScope scope(L);
    lua_pushinteger(L, static_cast<lua_Integer>(e.resetTsyms(ts)));
    return 1;
}

// *** WHICH WRITE: symbolic.history_void / symbolic.history_forget. ***
//
// `index` > 0 is that exact history index; 0 the location's latest write; -n
// the write n before it. A relative index is resolved against what the level
// holds now: a register's writes in the stopped activation, a table slot's,
// and each written bit-slot of a buffer range on its own (a buffer's history
// is kept by the first bit each write wrote). An exact index may be one not
// written yet. Returns how many slot histories were marked, and why none was.
struct HistoryMark
{
    int marked = 0;
    std::string missing;
};

HistoryMark markHistory(lua_State* L, Engine& e, ThreadState& ts, const SlotArgument& where, std::uint8_t mode,
    lua_Integer index, const char* routine)
{
    HistoryMark out;
    const auto exact = [&] {
        return static_cast<std::int32_t>(std::min<lua_Integer>(index, std::numeric_limits<std::int32_t>::max()));
    };
    const auto resolve = [&](std::int32_t latest, std::int32_t& at) {
        if (index > 0)
        {
            at = exact();
            return true;
        }
        if (latest < 0)
        {
            out.missing = "it has not been written yet; give an exact index (>= 1)";
            return false;
        }
        if (static_cast<lua_Integer>(latest) + index < 0)
        {
            out.missing = "its latest write is index " + std::to_string(latest) + ", so " + std::to_string(index)
                + " is before its first";
            return false;
        }
        at = static_cast<std::int32_t>(latest + index);
        return true;
    };
    switch (where.what)
    {
    case 0:
    {
        const int reg = stoppedRegisterOf(L, ts, where, routine);
        // the register's activation, as this level tracks it
        const int depth = ts.cur.depth;
        if (!e.enabled || depth < 0 || depth >= static_cast<int>(ts.frames.size()) || ts.frames[depth].closure != ts.cur.closure
            || ts.frames[depth].base != ts.cur.baseOff || !ts.frames[depth].serial)
        {
            out.missing = "the level is not tracking the stopped activation";
            break;
        }
        const std::uint64_t frame = ts.frames[depth].serial;
        const std::ptrdiff_t slot = ts.cur.baseOff + reg;
        const Shadow* sh = slot >= 0 && static_cast<std::size_t>(slot) < ts.stack.size() ? &ts.stack[slot] : nullptr;
        std::int32_t at = 0;
        if (!resolve(sh && sh->frame == frame ? sh->version : -1, at))
            break;
        e.regPoisons[{frame, reg}].push_back({at, at, mode});
        if (sh && sh->hist && sh->frame == frame && sh->version == at && e.nodes[sh->hist].live)
            Engine::setPoison(e.nodes[sh->hist], mode);
        ++out.marked;
        break;
    }
    case 1:
    {
        const std::uint32_t id = e.objectFor(&where.object).id;
        HeapKey k;
        const bool keyed = makeKey(where.object.value.gc, &where.key, k);
        const auto it = keyed ? e.slotWrites.find(k) : e.slotWrites.end();
        const bool current = it != e.slotWrites.end() && it->second.object == id;
        std::int32_t at = 0;
        if (!resolve(current ? it->second.version : -1, at))
            break;
        e.slotPoisons[{id, e.slotKeyText(&where.key)}].push_back({at, at, mode});
        if (current && it->second.node && it->second.version == at && e.nodes[it->second.node].live)
            Engine::setPoison(e.nodes[it->second.node], mode);
        ++out.marked;
        break;
    }
    case 2:
    {
        const std::uint32_t id = e.objectFor(&where.object).id;
        const std::uint64_t first = static_cast<std::uint64_t>(where.offset) * 8;
        const std::uint64_t end = first + static_cast<std::uint64_t>(where.width) * 8;
        BufferHist* h = e.bufferHistFor(L, &where.object, false);
        const auto declare = [&](std::uint64_t from, std::uint64_t to, std::int32_t at) {
            BufferPoison b;
            b.first = from;
            b.end = to;
            b.poison = {at, at, mode};
            e.bufferPoisons[id].push_back(b);
            if (h)
                for (const auto& [runFirst, run] : h->runs)
                    if (run.slot >= from && run.slot < to && run.version == at && run.node && e.nodes[run.node].live)
                        Engine::setPoison(e.nodes[run.node], mode);
            ++out.marked;
        };
        if (index > 0)
        {
            declare(first, end, exact());
            break;
        }
        if (h)
            for (const auto& [slotBit, latest] : h->versions)
            {
                std::int32_t at = 0;
                if (slotBit >= first && slotBit < end && resolve(latest, at))
                    declare(slotBit, slotBit + 1, at);
            }
        if (!out.marked && out.missing.empty())
            out.missing = "no byte of it has been written";
        break;
    }
    default:
        break;
    }
    if (out.marked)
        e.anyPoison = true;
    return out;
}

// *** symbolic.history_void(location, mode, index) *** (owner, 2026-10-12,
// replacing rh_poison)
//
// Voids one history index of a location -- a register of the stopped frame
// (its number or a local's name), {table, key}, or {buffer, offset, width}:
// `index` as markHistory takes it. A C-sym walk that reaches the voided write
// still walks everything behind it and uses it up, and surfaces nothing of the
// walk (mode 0), the history before the voided write without the event (mode
// 1), or the same with the event (mode 2); see Engine::concretizePoisoned.
// History is native, so every level takes it, each in its own history (a
// register needs the level to be tracking its activation). Returns how many
// levels took it.
int lHistoryVoid(lua_State* L)
{
    const char* routine = "symbolic.history_void";
    const SlotArgument where = slotArgument(L, 1, routine, false);
    const lua_Integer mode = luaL_checkinteger(L, 2);
    const lua_Integer index = luaL_checkinteger(L, 3);
    if (mode < 0 || mode > 2)
        luaL_error(L, "%s: mode is 0 (void the whole walk), 1 (the history before the voided write, without the event) or 2 "
                      "(the same, with the event)", routine);
    DebuggerAllocationScope scope(L);
    int applied = 0;
    std::string missing;
    const std::size_t count = (engine(), levels().size());
    for (std::size_t i = 0; i < count; ++i)
    {
        Engine& e = *levels()[i];
        const HistoryMark marked = markHistory(L, e, apiThread(L, e), where, static_cast<std::uint8_t>(mode + 1), index, routine);
        if (marked.marked)
            ++applied;
        else if (missing.empty())
            missing = marked.missing;
    }
    if (!applied)
        luaL_error(L, "%s: no write to void: %s", routine, missing.c_str());
    lua_pushinteger(L, applied);
    return 1;
}

// *** symbolic.history_forget(LX, location, index) *** (owner, 2026-10-12)
//
// Forgets one history index of a location at level LX, `index` as
// markHistory takes it: a walk that reaches that write sees it as voided and
// goes no further back on that branch -- for a chain an anti-symbolic-
// execution script fills with junk. Returns how many slot histories were
// marked (one, but for a buffer range given a relative index: each written
// bit-slot of it).
int lHistoryForget(lua_State* L)
{
    const char* routine = "symbolic.history_forget";
    Engine& e = levelArgument(L, routine);
    ThreadState& ts = apiThread(L, e);
    const SlotArgument where = slotArgument(L, 1, routine, false);
    const lua_Integer index = luaL_checkinteger(L, 2);
    DebuggerAllocationScope scope(L);
    const HistoryMark marked = markHistory(L, e, ts, where, kForget, index, routine);
    if (!marked.marked)
        luaL_error(L, "%s: no write to forget: %s", routine, marked.missing.c_str());
    lua_pushinteger(L, marked.marked);
    return 1;
}

// *** symbolic.tsym_status(LX, container [, limits]) -> limits | nil ***
// (owner, 2026-10-12)
//
// The T-symbol a container holds at level LX -- a register of the stopped
// frame, {table, key} or {function, upvalue} -- and its limits:
// { tsym_csymlimit, tsym_transferlimit } (also [1], [2]), how many C-symbolic
// events and transfers it has left, math.huge for no limit. Given a table,
// sets the ones it names first (a count, 0 included, or math.huge); a
// tsym_csymlimit of 0 takes its T-symbol status away. nil when the container
// holds no T-symbol.
int lTsymStatus(lua_State* L)
{
    const char* routine = "symbolic.tsym_status";
    Engine& e = levelArgument(L, routine);
    ThreadState& ts = apiThread(L, e);
    const SlotArgument where = slotArgument(L, 1, routine, true);
    if (!lua_isnoneornil(L, 2) && !lua_istable(L, 2))
        luaL_error(L, "%s: expected a table of limits or nil", routine);
    SymId sym = 0;
    switch (where.what)
    {
    case 0:
        sym = e.slotSym(ts, L, ts.cur.baseOff + stoppedRegisterOf(L, ts, where, routine));
        break;
    case 1:
        sym = e.heapTableRead(hvalue(&where.object), &where.key);
        break;
    case 3:
        sym = e.upvalueSym(ts, L, where.closure, where.upvalue);
        break;
    default:
        luaL_error(L, "%s: a buffer's bytes keep history, not a T-symbol; give a register, {table, key} or {function, upvalue}",
            routine);
    }
    if (!sym)
    {
        lua_pushnil(L);
        return 1;
    }
    DebuggerAllocationScope scope(L);
    TsymState state = e.tsymStateOf(sym);
    if (lua_istable(L, 2))
    {
        const auto field = [&](int index, const char* name, std::uint32_t& out) {
            lua_rawgeti(L, 2, index);
            if (lua_isnil(L, -1))
            {
                lua_pop(L, 1);
                lua_getfield(L, 2, name);
            }
            if (!lua_isnil(L, -1))
            {
                const double v = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : -1;
                if (!(v >= 0) || (v != std::floor(v) && !std::isinf(v)))
                    luaL_error(L, "%s: %s is a count >= 0, or math.huge for no limit", routine, name);
                out = v >= static_cast<double>(kNoTsymLimit) ? kNoTsymLimit : static_cast<std::uint32_t>(v);
            }
            lua_pop(L, 1);
        };
        field(1, "tsym_csymlimit", state.csyms);
        field(2, "tsym_transferlimit", state.transfers);
        state.placed = true;
        state.off = state.csyms == 0;
        e.tsymPut(sym, state);
    }
    lua_createtable(L, 2, 2);
    const auto put = [&](std::uint32_t v, int index, const char* name) {
        lua_pushnumber(L, v == kNoTsymLimit ? HUGE_VAL : static_cast<double>(v));
        lua_pushvalue(L, -1);
        lua_rawseti(L, -3, index);
        lua_setfield(L, -2, name);
    };
    put(state.csyms, 1, "tsym_csymlimit");
    put(state.transfers, 2, "tsym_transferlimit");
    return 1;
}

// What a level's callback gets: everything C-symbolized at that level since
// its last call, as text, as bytes and as the entry tables symbolized() hands
// out.
void pushDelivery(lua_State* L, const Engine& e, std::size_t from, std::size_t to, std::size_t dropped,
    const std::vector<Engine::Walk>& walks)
{
    const int count = static_cast<int>(to - from);
    lua_createtable(L, 0, 10);
    lua_pushinteger(L, e.vmLevel);
    lua_setfield(L, -2, "level");
    // where they are in symbolized(LX)
    lua_pushnumber(L, static_cast<double>(from + 1));
    lua_setfield(L, -2, "first");
    lua_pushnumber(L, static_cast<double>(to));
    lua_setfield(L, -2, "last");
    lua_pushinteger(L, count);
    lua_setfield(L, -2, "count");
    // past maxoutput since the last call: made, but not kept
    lua_pushnumber(L, static_cast<double>(dropped));
    lua_setfield(L, -2, "dropped");

    lua_createtable(L, count, 0);
    for (std::size_t i = from; i < to; ++i)
    {
        lua_pushlstring(L, e.output[i]->text.data(), e.output[i]->text.size());
        lua_rawseti(L, -2, static_cast<int>(i - from) + 1);
    }
    lua_setfield(L, -2, "strings");

    // each one's own bytes (its instruction word, then its aux word when it
    // has one), as symbolized(LX, 0) gives them; and all of them back to back
    // in one buffer, `code`, each entry saying where its own start
    std::vector<std::uint8_t> code;
    std::vector<std::pair<std::size_t, std::size_t>> spans;
    lua_createtable(L, count, 0);
    for (std::size_t i = from; i < to; ++i)
    {
        const EntryPtr entryHeld = e.output[i];
        const Entry& entry = *entryHeld;
        const bool twoWords = Luau::getOpLength(static_cast<LuauOpcode>(entry.opcode)) == 2;
        const std::size_t start = code.size();
        lua_createtable(L, twoWords ? 8 : 4, 0);
        int at = 0;
        for (const std::uint32_t word : {entry.insn, entry.aux})
        {
            for (int b = 0; b < 4; ++b)
            {
                const std::uint8_t byte = static_cast<std::uint8_t>((word >> (8 * b)) & 0xff);
                code.push_back(byte);
                lua_pushinteger(L, byte);
                lua_rawseti(L, -2, ++at);
            }
            if (!twoWords)
                break;
        }
        spans.emplace_back(start, code.size() - start);
        lua_rawseti(L, -2, static_cast<int>(i - from) + 1);
    }
    lua_setfield(L, -2, "bytes");
    void* data = lua_newbuffer(L, code.size());
    if (!code.empty())
        std::memcpy(data, code.data(), code.size());
    lua_setfield(L, -2, "code");

    lua_createtable(L, count, 0);
    const int entriesTable = lua_gettop(L);
    for (std::size_t i = from; i < to; ++i)
    {
        pushEntryInfo(L, e, *e.output[i]);
        // a vread's or vwrite's value itself, when this instruction made it
        // (a vwrite's has not been stored yet: the store runs after this)
        if (e.liveHeld && e.liveValues)
        {
            TValue key;
            setnvalue(&key, static_cast<double>(e.output[i]->seq));
            const TValue* value = luaH_get(e.liveValues, &key);
            if (!ttisnil(value))
            {
                luaC_threadbarrier(L);
                setobj2s(L, L->top, value);
                L->top++;
                lua_setfield(L, -2, "rawvalue");
            }
        }
        lua_pushinteger(L, static_cast<int>(spans[i - from].first));
        lua_setfield(L, -2, "codeoffset");
        lua_pushinteger(L, static_cast<int>(spans[i - from].second));
        lua_setfield(L, -2, "codesize");
        lua_pushstring(L, e.output[i]->text.c_str());
        lua_setfield(L, -2, "text");
        lua_rawseti(L, -2, static_cast<int>(i - from) + 1);
    }

    // *** THE EVENTS, EACH WITH THE EXACT PATHWAY ITS WALK TOOK. *** Every
    // entry the walk went through, in walk order, with its status: surfaced
    // (the same table as in `entries`), voided or the voided write itself
    // ("poisoned": by history_void, walked and used up, not surfaced),
    // surfaced past maxoutput, or forgotten (history_forget: the walk went no
    // further on that branch). The history behind them is still there while
    // the callback runs.
    static const char* const kStatus[] = {"surfaced", "voided", "poisoned", "dropped", "forgotten"};
    lua_createtable(L, static_cast<int>(walks.size()), 0);
    int eventNumber = 0;
    for (const Engine::Walk& walk : walks)
    {
        lua_createtable(L, 0, 4);
        const int event = lua_gettop(L);
        lua_pushnumber(L, static_cast<double>(walk.root));
        lua_setfield(L, event, "seq");
        lua_createtable(L, static_cast<int>(walk.steps.size()), 0);
        const int pathway = lua_gettop(L);
        int stepNumber = 0;
        for (const Engine::PathStep& step : walk.steps)
        {
            const bool inOutput = step.output < e.output.size() && e.output[step.output]->seq == step.seq;
            if (inOutput && step.output >= from && step.output < to)
            {
                lua_rawgeti(L, entriesTable, static_cast<int>(step.output - from) + 1);
                if (step.seq == walk.root)
                {
                    lua_pushinteger(L, static_cast<int>(step.output - from) + 1);
                    lua_setfield(L, event, "index");
                }
            }
            else
            {
                const EntryPtr held = inOutput ? e.output.at(step.output) : EntryPtr();
                const Entry& entry = held ? *held : step.entry;
                pushEntryInfo(L, e, entry);
                lua_pushstring(L, entry.text.c_str());
                lua_setfield(L, -2, "text");
            }
            lua_pushstring(L, kStatus[step.status < 5 ? step.status : 0]);
            lua_setfield(L, -2, "status");
            if (step.seq == walk.root)
            {
                lua_pushvalue(L, -1);
                lua_setfield(L, event, "entry");
            }
            lua_rawseti(L, pathway, ++stepNumber);
        }
        lua_setfield(L, event, "pathway");
        lua_rawseti(L, -2, ++eventNumber);
    }
    lua_setfield(L, -3, "events");
    lua_setfield(L, -2, "entries");
}

// *** symbolic.vip's ARGUMENTS: AN EVENT, AS A LEVEL'S CALLBACK HAS IT. ***
// symbolic_data is what pushDelivery hands a csymcb callback for one event --
// `level`, `count`, `strings`, `bytes`, `code`, `entries` (each entry's info,
// `text`, `codeoffset`, `codesize`) and `events` (this one, with its
// `pathway`) -- built from the captured walk, its entries in the order the
// output would have had them. register_history is that pathway: every step of
// the walk in walk order, the surfaced ones the same tables as in `entries`,
// each with its `status`. On top, each entry says where it is in
// register_history (`history`), the local its register is (`name`, where the
// debug info has one), and each operand the step it came from (`index`) and
// its register's local. Leaves exactly the two arguments.
int pushVipEvent(lua_State* L, Engine& e, const Engine::Capture& c, const std::unordered_set<const Proto*>& live)
{
    lua_checkstack(L, 24);
    const int base = lua_gettop(L);
    const int count = static_cast<int>(c.entries.size());
    std::unordered_map<std::uint64_t, int> stepOf;
    for (std::size_t i = 0; i < c.walk.steps.size(); ++i)
        stepOf.emplace(c.walk.steps[i].seq, static_cast<int>(i) + 1);
    // a register's local at the entry's instruction (one it writes: also the
    // local that starts there)
    const auto localName = [&](const Entry& en, int reg, bool written) -> const char* {
        if (!en.proto || reg < 0 || !live.count(en.proto))
            return nullptr;
        const Proto* p = en.proto;
        for (int i = 0; i < p->sizelocvars; ++i)
        {
            const LocVar& v = p->locvars[i];
            if (!v.varname || v.reg != reg)
                continue;
            const int startpc = static_cast<int>(v.startpc);
            const int endpc = static_cast<int>(v.endpc);
            if ((en.pc >= startpc && en.pc < endpc) || (written && en.pc + 1 == startpc))
                return getstr(v.varname);
        }
        return nullptr;
    };
    // what pushEntryInfo writes, plus where it is in register_history and
    // its registers' locals
    const auto pushEntry = [&](const Entry& entry) {
        pushEntryInfo(L, e, entry);
        lua_pushstring(L, entry.text.c_str());
        lua_setfield(L, -2, "text");
        if (const auto step = stepOf.find(entry.seq); step != stepOf.end())
        {
            lua_pushinteger(L, step->second);
            lua_setfield(L, -2, "history");
        }
        if (entry.dest >= 0)
            if (const char* name = localName(entry, entry.dest, true))
            {
                lua_pushstring(L, name);
                lua_setfield(L, -2, "name");
            }
        lua_getfield(L, -1, "operands");
        if (lua_istable(L, -1))
            for (std::size_t i = 0; i < entry.operands.size(); ++i)
            {
                lua_rawgeti(L, -1, static_cast<int>(i) + 1);
                if (lua_istable(L, -1))
                {
                    const bool known = i < entry.hist.size();
                    const std::uint64_t link = entry.operands[i].first ? entry.operands[i].first : (known ? entry.hist[i].seq : 0);
                    if (const auto step = link ? stepOf.find(link) : stepOf.end(); step != stepOf.end())
                    {
                        lua_pushinteger(L, step->second);
                        lua_setfield(L, -2, "index");
                    }
                    if (known && entry.hist[i].reg >= 0 && entry.hist[i].role != 1)
                        if (const char* name = localName(entry, entry.hist[i].reg, false))
                        {
                            lua_pushstring(L, name);
                            lua_setfield(L, -2, "name");
                        }
                }
                lua_pop(L, 1);
            }
        lua_pop(L, 1);
    };

    lua_createtable(L, 0, 8);
    const int data = lua_gettop(L);
    lua_pushinteger(L, e.vmLevel);
    lua_setfield(L, data, "level");
    lua_pushinteger(L, count);
    lua_setfield(L, data, "count");
    lua_createtable(L, count, 0);
    for (int i = 0; i < count; ++i)
    {
        const std::string& text = c.entries[static_cast<std::size_t>(i)].text;
        lua_pushlstring(L, text.data(), text.size());
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, data, "strings");

    // each one's own bytes, and all of them back to back in `code`
    std::vector<std::uint8_t> code;
    std::vector<std::pair<std::size_t, std::size_t>> spans;
    lua_createtable(L, count, 0);
    for (int i = 0; i < count; ++i)
    {
        const Entry& entry = c.entries[static_cast<std::size_t>(i)];
        const bool twoWords = Luau::getOpLength(static_cast<LuauOpcode>(entry.opcode)) == 2;
        const std::size_t start = code.size();
        lua_createtable(L, twoWords ? 8 : 4, 0);
        int at = 0;
        for (const std::uint32_t word : {entry.insn, entry.aux})
        {
            for (int b = 0; b < 4; ++b)
            {
                const std::uint8_t byte = static_cast<std::uint8_t>((word >> (8 * b)) & 0xff);
                code.push_back(byte);
                lua_pushinteger(L, byte);
                lua_rawseti(L, -2, ++at);
            }
            if (!twoWords)
                break;
        }
        spans.emplace_back(start, code.size() - start);
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, data, "bytes");
    void* buffer = lua_newbuffer(L, code.size());
    if (!code.empty())
        std::memcpy(buffer, code.data(), code.size());
    lua_setfield(L, data, "code");

    lua_createtable(L, count, 0);
    const int entries = lua_gettop(L);
    for (int i = 0; i < count; ++i)
    {
        const Entry& entry = c.entries[static_cast<std::size_t>(i)];
        pushEntry(entry);
        // a vread's or vwrite's value itself, when this instruction made it
        if (e.liveHeld && e.liveValues)
        {
            TValue key;
            setnvalue(&key, static_cast<double>(entry.seq));
            const TValue* value = luaH_get(e.liveValues, &key);
            if (!ttisnil(value))
            {
                luaC_threadbarrier(L);
                setobj2s(L, L->top, value);
                L->top++;
                lua_setfield(L, -2, "rawvalue");
            }
        }
        lua_pushinteger(L, static_cast<int>(spans[static_cast<std::size_t>(i)].first));
        lua_setfield(L, -2, "codeoffset");
        lua_pushinteger(L, static_cast<int>(spans[static_cast<std::size_t>(i)].second));
        lua_setfield(L, -2, "codesize");
        lua_rawseti(L, entries, i + 1);
    }

    // the pathway: register_history
    static const char* const kStatus[] = {"surfaced", "voided", "poisoned", "dropped", "forgotten"};
    lua_createtable(L, static_cast<int>(c.walk.steps.size()), 0);
    const int pathway = lua_gettop(L);
    lua_createtable(L, 0, 4);
    const int event = lua_gettop(L);
    lua_pushnumber(L, static_cast<double>(c.walk.root));
    lua_setfield(L, event, "seq");
    int stepNumber = 0;
    for (const Engine::PathStep& step : c.walk.steps)
    {
        const bool captured = step.output < c.entries.size() && c.entries[step.output].seq == step.seq;
        if (captured)
        {
            lua_rawgeti(L, entries, static_cast<int>(step.output) + 1);
            if (step.seq == c.walk.root)
            {
                lua_pushinteger(L, static_cast<int>(step.output) + 1);
                lua_setfield(L, event, "index");
            }
        }
        else
        {
            pushEntry(step.entry);
        }
        lua_pushstring(L, kStatus[step.status < 5 ? step.status : 0]);
        lua_setfield(L, -2, "status");
        if (step.seq == c.walk.root)
        {
            lua_pushvalue(L, -1);
            lua_setfield(L, event, "entry");
        }
        lua_rawseti(L, pathway, ++stepNumber);
    }
    lua_pushvalue(L, pathway);
    lua_setfield(L, event, "pathway");
    lua_createtable(L, 1, 0);
    lua_pushvalue(L, event);
    lua_rawseti(L, -2, 1);
    lua_setfield(L, data, "events");
    lua_pushvalue(L, entries);
    lua_setfield(L, data, "entries");

    // the two arguments, nothing else
    lua_pushvalue(L, data);
    lua_pushvalue(L, pathway);
    lua_replace(L, base + 2);
    lua_replace(L, base + 1);
    lua_settop(L, base + 2);
    return 2;
}

// *** A LEVEL'S CALLBACK: AFTER THE C-SYM WALKS, BEFORE THE HISTORY GOES. ***
//
// Called at the end of the level's work on an instruction (its before(), its
// after() once the probes are over): what it C-symbolized since the last call,
// each walk with its pathway, while the history those walks used up is still
// in place. Then that history is let go and the engine goes on.
void deliver(lua_State* L, Engine& e)
{
    if (e.callbackRef == LUA_NOREF)
    {
        e.walks.clear();
        e.flushUnlinks();
        e.dropLive();
        e.delivered = e.output.size();
        e.droppedDelivered = e.dropped;
        return;
    }
    if (e.delivered > e.output.size())
        e.delivered = e.output.size();
    if (e.droppedDelivered > e.dropped)
        e.droppedDelivered = e.dropped;
    const std::size_t from = e.delivered;
    const std::size_t to = e.output.size();
    const std::size_t dropped = e.dropped - e.droppedDelivered;
    if (from == to && dropped == 0 && e.walks.empty())
    {
        e.flushUnlinks();
        e.dropLive();
        return;
    }
    const std::size_t droppedBefore = e.droppedDelivered;
    // Taken before the call: what the callback itself causes is the next
    // call's, and a symbolic.clear() in it starts over from nothing.
    std::vector<Engine::Walk> walks = std::move(e.walks);
    e.walks.clear();
    e.delivered = to;
    e.droppedDelivered = e.dropped;
    SymbolicCall call;
    call.callbackRef = e.callbackRef;
    call.level = e.vmLevel;
    call.pushArguments = [&](lua_State* state) {
        pushDelivery(state, e, from, to, dropped, walks);
        return 1;
    };
    const bool fired = debuggerCallSymbolic(L, call);
    if (!fired)
    {
        // no stop can be made on this thread yet: the next call has them
        e.delivered = from;
        e.droppedDelivered = droppedBefore;
        walks.insert(walks.end(), std::make_move_iterator(e.walks.begin()), std::make_move_iterator(e.walks.end()));
        e.walks = std::move(walks);
    }
    e.flushUnlinks();
    e.dropLive();
}

// The Lua objects a level keeps for itself.
void initLevel(lua_State* L, Engine& e)
{
    const auto weakTable = [&](const char* mode, LuaTable*& out, int& ref) {
        lua_newtable(L);
        lua_newtable(L);
        lua_pushstring(L, mode);
        lua_setfield(L, -2, "__mode");
        lua_setmetatable(L, -2);
        out = hvalue(luaA_toobject(L, -1));
        ref = debuggerRef(L, -1);
        lua_pop(L, 1);
    };
    // The container identity table: weak keys, so a table the VM drops does
    // not stay registered (or get confused with a new table at its address).
    weakTable("k", e.weak, e.weakRef);
    weakTable("k", e.freshTable, e.freshRef);
    weakTable("k", e.liveBuffers, e.liveBuffersRef);
    weakTable("v", e.profileObjects, e.profileRef);
    weakTable("v", e.containerObjects, e.containerObjectsRef);
    // strong: what it holds goes after every instruction's callbacks
    lua_newtable(L);
    e.liveValues = hvalue(luaA_toobject(L, -1));
    e.liveRef = debuggerRef(L, -1);
    lua_pop(L, 1);

    // What an impure call becomes on a speculative path, and the receiver a
    // namecall is redirected to so its method resolves to that stub.
    lua_pushcfunction(L, &lSkippedCall, "");
    e.stub = clvalue(luaA_toobject(L, -1));
    e.stubRef = debuggerRef(L, -1);
    lua_newtable(L);
    lua_newtable(L);
    lua_pushvalue(L, -3);
    lua_pushcclosure(L, &lSinkIndex, "", 1);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
    e.sink = hvalue(luaA_toobject(L, -1));
    e.sinkRef = debuggerRef(L, -1);
    lua_pop(L, 2);
}

int gApiRef = 0;
bool gInstalled = false;
} // namespace

bool enabled() noexcept
{
    for (const auto& level : levels())
        if (level->enabled)
            return true;
    return false;
}

bool speculating() noexcept
{
    return speculatingLevel() != nullptr;
}

void setInstanceOracle(const InstanceOracle* oracle) noexcept
{
    gOracle = oracle;
    if (!oracle)
    {
        gModelLog.clear();
        gModelLogBase = 0;
    }
}

void noteModelEvent(int type, const std::shared_ptr<void>& instance, const std::shared_ptr<void>& related)
{
    // *** NO SYMBOLIC EVENT COMES FROM HOST STATE. *** (owner, 2026-10-16) A
    // change the debugger makes -- in a setup, a callback, an added method's
    // host body -- is not the guest's: noted, it made a guest query the
    // debugger stopped at read as a call that changed `workspace`.
    if (!gOracle || !enabled() || debuggerInCallback())
        return;
    if (type == kModelAncestryChanged)
        ++gAncestryNotes;
    gModelLog.push_back(ModelNote{type, instance, related});
    if (gModelLog.size() > 65536)
    {
        const std::size_t drop = gModelLog.size() / 2;
        gModelLog.erase(gModelLog.begin(), gModelLog.begin() + static_cast<std::ptrdiff_t>(drop));
        gModelLogBase += drop;
    }
}

bool isConditionalJump(int opcode) noexcept
{
    switch (opcode)
    {
    case LOP_JUMPIF: case LOP_JUMPIFNOT: case LOP_JUMPIFEQ: case LOP_JUMPIFLE: case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTEQ: case LOP_JUMPIFNOTLE: case LOP_JUMPIFNOTLT: case LOP_JUMPXEQKNIL: case LOP_JUMPXEQKB:
    case LOP_JUMPXEQKN: case LOP_JUMPXEQKS: case LOP_FORNPREP: case LOP_FORNLOOP: case LOP_FORGLOOP: case LOP_CMPPROTO:
        return true;
    default:
        return false;
    }
}

JccView currentJcc(lua_State* L)
{
    JccView view;
    CallInfo* ci = L->ci;
    // From a handler the stopped frame is below the callback's own frames;
    // the engine remembers which one it was.
    for (const auto& level : levels())
    {
        const auto it = level->threads.find(L);
        if (it != level->threads.end() && it->second.cur.valid && it->second.cur.depth >= 0
            && it->second.cur.depth <= static_cast<int>(L->ci - L->base_ci))
        {
            ci = L->base_ci + it->second.cur.depth;
            break;
        }
    }
    if (ci == L->base_ci || !ttisfunction(ci->func) || clvalue(ci->func)->isC || !ci->savedpc)
        return view;
    Proto* p = clvalue(ci->func)->l.p;
    if (ci->savedpc <= p->code)
        return view;
    const int index = static_cast<int>(ci->savedpc - 1 - p->code);
    if (index < 0 || index >= p->sizecode)
        return view;
    const JumpShape shape = jumpShape(p->code, index);
    if (!shape.conditional)
        return view;
    view.conditional = true;
    view.pc = index;
    view.target = shape.target;
    view.fallthrough = shape.fallthrough;
    // predictJump reads registers through L->base; use the stopped frame's.
    const StkId savedBase = L->base;
    L->base = ci->base;
    view.predicted = predictJump(L, p, index);
    L->base = savedBase;
    // symbolic at a level: its condition reads a T-sym of that level
    for (const auto& level : levels())
    {
        const auto it = level->threads.find(L);
        if (level->enabled && it != level->threads.end() && it->second.cur.valid && it->second.cur.pc == index
            && it->second.cur.symbolicJcc && level->vmLevel <= 32)
            view.levels |= 1u << (level->vmLevel - 1);
    }
    view.symbolic = view.levels != 0;
    return view;
}

void markPathRoots(void* collector, HostValueMark mark);

void install(lua_State* L)
{
    Engine& e = engine();
    DebuggerAllocationScope scope(L);
    initLevel(L, e);

    lua_Callbacks* callbacks = lua_callbacks(L);
    if (callbacks->userthread != &onUserThread)
    {
        gPreviousUserThread = callbacks->userthread;
        callbacks->userthread = &onUserThread;
    }

    lua_createtable(L, 0, 32);
    const auto set = [&](const char* name, lua_CFunction function) {
        lua_pushcfunction(L, function, name);
        lua_setfield(L, -2, name);
    };
    set("levels", &lLevels);
    set("accelerate", &lAccelerate);
    set("vcontext", &lVcontext);
    set("vregs", &lVregs);
    set("vregs_update", &lVregsUpdate);
    set("vcontext_update", &lVcontextUpdate);
    set("history", &lHistory);
    set("forget", &lForget);
    set("csymcb", &lCsymcb);
    set("csymlist", &lCsymlist);
    set("tsym_remove", &lTsymRemove);
    set("tsym_reset", &lTsymReset);
    set("history_void", &lHistoryVoid);
    set("history_forget", &lHistoryForget);
    set("tsym_status", &lTsymStatus);
    set("vpc", &lVpc);
    set("symbolize", &lSymbolize);
    set("jcc", &lJcc);
    set("callbacks", &lCallbacks);
    set("vip", &lVip);
    set("vmexit", &lVmExit);
    set("vmenter", &lVmEnter);
    set("options", &lOptions);
    set("symbolized", &lSymbolized);
    set("decompile", &lDecompile);
    // the earlier name of the same routine
    set("compile", &lDecompile);
    set("clear", &lClear);
    set("stats", &lStats);
    set("origin", &lOrigin);
    set("explored", &lExplored);
    set("profile", &lProfile);
    set("profiled", &lProfiled);
    lua_setfield(L, LUA_REGISTRYINDEX, kApiRegistryKey);
    setHostRootProvider(&markPathRoots);
    gInstalled = true;
    (void)gApiRef;
}

void pushApi(lua_State* L)
{
    lua_getfield(L, LUA_REGISTRYINDEX, kApiRegistryKey);
}

// *** WHAT A PATH WILL PUT BACK IS IN USE. *** (owner, 2026-10-14) The host's
// collector (src/HostCollector.cpp) frees the debugger's unreachable objects;
// on a path it runs after a symbolic callback (debuggerCallSymbolic) -- else a
// callback asked at every write to the VIP left ~13 KB of tables per call until
// the path ended, and a path asking a million times died of `pathmemory`. What
// the open snapshots and the paths' journals hold is reachable to it: the
// stack as it was (stale callback values above the top included), the tables,
// buffers and upvalues a path changed and what they held, a probe's function's
// upvalues and constants as they were.
void markPathRoots(void* collector, HostValueMark mark)
{
    const auto object = [&](GCObject* o, int type) {
        if (!o)
            return;
        TValue v{};
        v.value.gc = o;
        v.tt = type;
        mark(collector, &v);
    };
    for (const auto& level : levels())
    {
        const Engine& e = *level;
        for (const Snapshot* snap : e.openSnapshots)
        {
            for (const TValue& v : snap->stack)
                mark(collector, &v);
            object(snap->namecall ? obj2gco(snap->namecall) : nullptr, LUA_TSTRING);
            for (UpVal* uv : snap->open)
                object(obj2gco(uv), LUA_TUPVAL);
        }
        const auto journal = [&](const Spec& s) {
            for (const auto& [t, saved] : s.tables)
            {
                object(obj2gco(t), LUA_TTABLE);
                object(saved.metatable ? obj2gco(saved.metatable) : nullptr, LUA_TTABLE);
                for (const TValue& v : saved.array)
                    mark(collector, &v);
                for (const LuaNode& n : saved.node)
                {
                    mark(collector, &n.val);
                    if (n.key.tt == LUA_TDEADKEY)
                        continue;
                    TValue key{};
                    key.value = n.key.value;
                    std::memcpy(key.extra, n.key.extra, sizeof(key.extra));
                    key.tt = n.key.tt;
                    mark(collector, &key);
                }
            }
            for (const auto& [b, bytes] : s.buffers)
                object(obj2gco(b), LUA_TBUFFER);
            for (const auto& [uv, v] : s.upvals)
            {
                object(obj2gco(uv), LUA_TUPVAL);
                mark(collector, &v);
            }
            for (const auto& [slot, saved] : s.uprefs)
            {
                object(saved.first ? obj2gco(saved.first) : nullptr, LUA_TFUNCTION);
                mark(collector, &saved.second);
            }
        };
        if (e.spec.active)
            journal(e.spec);
        for (const Spec& s : e.specStack)
            journal(s);
        for (const std::vector<TValue>* held : e.pinnedValues)
            for (const TValue& v : *held)
                mark(collector, &v);
    }
}

void beforeInstruction(lua_State* L)
{
    // a jump the jcc callback inverted has run: its word goes back first
    restoreInversion();
    auto& list = levels();
    if (list.empty() || gCallbackOnPath)
        return;
    // A probe belongs to the level that started it: only that level sees its
    // instructions, and they are all put back before the others run again.
    if (Engine* probing = speculatingLevel())
    {
        probing->before(L);
        return;
    }
    // Profiling without the engine: the profiler (L1's) counts and looks at
    // table traffic itself. With L1 on, its before() does both.
    Engine& base = *list.front();
    if (!base.enabled && base.profiling && !debuggerInCallback())
        base.profileStep(L);
    for (std::size_t i = 0; i < list.size(); ++i)
        if (list[i]->enabled)
            list[i]->before(L);
}

void afterInstruction(lua_State* L)
{
    auto& list = levels();
    if (gCallbackOnPath)
        return;
    if (Engine* probing = speculatingLevel())
    {
        // the probe's own jumps and callbacks, as deep as its level nests them
        probing->after(L);
        return;
    }
    // Each level's probes, then its callback, one level at a time (a callback
    // may make a level, so the list is read again on every turn).
    for (std::size_t i = 0; i < list.size(); ++i)
        list[i]->after(L);
}
} // namespace roblox::symbolic
