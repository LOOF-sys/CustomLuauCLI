#include "LuauSymbolizer.hpp"
#include "lstate.h"
#include "Luau/Bytecode.h"

#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

static lua_Callbacks callbacks{};
lua_Callbacks* lua_callbacks(lua_State*) { return &callbacks; }
void lua_singlestep(lua_State* L, int enabled) { L->singlestep = enabled != 0; }

static TString* makeString(const char* s)
{
    const size_t n = std::strlen(s);
    auto* p = reinterpret_cast<TString*>(new char[sizeof(TString) + n + 1]);
    std::memset(p, 0, sizeof(TString) + n + 1);
    p->len = unsigned(n);
    std::memcpy(p->data, s, n + 1);
    return p;
}

static uint32_t abc(int op, int a = 0, int b = 0, int c = 0)
{
    return uint32_t(op) | (uint32_t(a) << 8) | (uint32_t(b) << 16) | (uint32_t(c) << 24);
}


static TValue stringValue(const char* text)
{
    TValue v{};
    auto* object = new GCObject{};
    object->ts = *makeString(text);
    v.tt = LUA_TSTRING;
    v.value.gc = object;
    return v;
}

static TValue numberValue(double n)
{
    TValue v{};
    v.tt = LUA_TNUMBER;
    v.value.n = n;
    return v;
}

static TValue functionValue(const char* name)
{
    TValue v{};
    auto* object = new GCObject{};
    object->cl.isC = 1;
    object->cl.c.debugname = name;
    v.tt = LUA_TFUNCTION;
    v.value.gc = object;
    return v;
}

static TValue tableValue()
{
    TValue v{};
    auto* object = new GCObject{};
    v.tt = LUA_TTABLE;
    v.value.gc = object;
    return v;
}

static std::string slurp(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

struct Harness
{
    std::vector<TValue> stack{16};
    std::vector<TValue> constants;
    std::vector<Instruction> code;
    Proto proto{};
    GCObject* scriptFunction = nullptr;
    TValue scriptValue{};
    CallInfo ci{};
    LuaTable gt{};
    lua_State L{};
    lua_Debug debug{};

    Harness(std::vector<TValue> k, std::vector<Instruction> bytecode)
        : constants(std::move(k)), code(std::move(bytecode))
    {
        for (TValue& value : stack)
            value.tt = LUA_TNIL;
        proto.maxstacksize = 10;
        proto.k = constants.data();
        proto.sizek = int(constants.size());
        proto.code = code.data();
        proto.sizecode = int(code.size());
        proto.source = makeString("@v5-test.luau");
        scriptFunction = new GCObject{};
        scriptFunction->cl.isC = 0;
        scriptFunction->cl.l.p = &proto;
        scriptValue.tt = LUA_TFUNCTION;
        scriptValue.value.gc = scriptFunction;
        ci.base = stack.data();
        ci.func = &scriptValue;
        ci.top = stack.data() + 10;
        ci.p = &proto;
        ci.savedpc = code.data();
        L.stack = stack.data();
        L.top = stack.data() + 10;
        L.base = stack.data();
        L.stack_last = stack.data() + stack.size();
        L.base_ci = &ci;
        L.ci = &ci;
        L.gt = &gt;
        debug.source = reinterpret_cast<const char*>(uintptr_t(1));
        debug.currentline = 3;
    }

    void before(LuauSymbolizer& symbolizer, int pc)
    {
        ci.savedpc = code.data() + pc + 1;
        symbolizer.onStep(&L, &debug);
    }
};

static int testPureAndAccesses(bool noPure, bool includeFullContext)
{
    const std::string output = includeFullContext
        ? "/mnt/data/v5-instrument.txt"
        : (noPure ? "/mnt/data/v5-no-pure.txt" : "/mnt/data/v5-pure.txt");
    Harness h({stringValue("source"), numberValue(1)}, {
        abc(LOP_GETGLOBAL, 0), 0,
        abc(LOP_MOVE, 1, 0),
        abc(LOP_ADDK, 1, 1, 1),
        abc(LOP_MOVE, 2, 1),
        abc(LOP_ADD, 5, 0, 0),
        abc(LOP_RETURN, 0, 1),
    });

    SymbolizerConfig config;
    config.outputPath = output;
    config.requirePureTransfers = !noPure;
    config.includeFullContext = includeFullContext;
    config.maxEvents = 1000;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v5-test.luau", {}, error)) return 1;

    h.before(z, 0);                  // pre GETGLOBAL
    h.stack[0] = numberValue(10);
    h.before(z, 2);                  // post GETGLOBAL / pre MOVE
    h.stack[1] = h.stack[0];
    h.before(z, 3);                  // post MOVE / pre ADDK
    h.stack[1] = numberValue(11);
    h.before(z, 4);                  // post ADDK / pre MOVE
    h.stack[2] = h.stack[1];
    h.before(z, 5);                  // post second MOVE / pre ADD R0,R0
    h.stack[5] = numberValue(20);
    h.before(z, 6);                  // post ADD / pre RETURN
    z.finish(0, {});

    const std::string text = slurp(output);
    const auto countText = [&](std::string_view needle) {
        std::size_t count = 0;
        for (std::size_t pos = 0; (pos = text.find(needle, pos)) != std::string::npos; pos += needle.size())
            ++count;
        return count;
    };
    const std::size_t eventCount = countText("=== event ");
    if (eventCount == 0)
        return 16;
    if (includeFullContext)
    {
        if (text.find("format_version: 16") == std::string::npos ||
            countText("\ncontext:\n") != eventCount ||
            countText("\n  frames:\n") != eventCount || countText("\n  raw_stack:\n") != eventCount ||
            countText("\n  recent_instructions:\n") != eventCount)
            return 17;
    }
    else if (text.find("format_version: 15") == std::string::npos || text.find("\ncontext:\n") != std::string::npos)
    {
        return 18;
    }
    if (text.find("NATIVE_GLOBAL_READ \"source\" -> R0") == std::string::npos) return 2;
    // Primitive arithmetic records the post-instruction concrete value and is
    // transferable when every symbolic operand is pure and the runtime types
    // rule out metamethods.  This verifies both the stale-value and
    // over-conservative-purity fixes.
    if (text.find("MODIFIED_VALUE ADDK -> R1 pure=true") == std::string::npos) return 3;
    if (text.find("label=\"ADDK#") == std::string::npos || text.find("original=\"number:11\" pure=true") == std::string::npos) return 8;
    if (text.find("DIRECT_TRANSFER R1 -> R2 rejected") != std::string::npos) return 4;
    if (text.find("writes: R2=new=S2[ADDK#2,pure=true,vreg=false") == std::string::npos) return 9;

    // ADD reads R0 twice in the bytecode operands, but the compact access list must list it once.
    const std::size_t addPos = text.find("MODIFIED_VALUE ADD -> R5");
    if (addPos == std::string::npos) return 6;
    const std::size_t eventStart = text.rfind("=== event", addPos);
    const std::size_t eventEnd = text.find("=== event", addPos);
    const std::string block = text.substr(eventStart, eventEnd == std::string::npos ? std::string::npos : eventEnd - eventStart);
    const std::size_t reads = block.find("reads: R0=");
    if (reads == std::string::npos) return 7;
    const std::size_t readsEnd = block.find('\n', reads);
    const std::string readsLine = block.substr(reads, readsEnd - reads);
    if (readsLine.find(", R0=") != std::string::npos) return 7;
    return 0;
}

static int testPersistentTableAndBacktrace()
{
    const std::string output = "/mnt/data/v5-backtrace-symbolization.txt";
    const std::string control = "/mnt/data/v5-control-flow.txt";
    Harness h({stringValue("print"), stringValue("source")}, {
        abc(LOP_GETGLOBAL, 0), 0,
        abc(LOP_GETGLOBAL, 1), 1,
        abc(LOP_SETTABLEN, 1, 3, 0),
        abc(LOP_GETTABLEN, 2, 3, 0),
        abc(LOP_MOVE, 4, 2),
        abc(LOP_CALL, 0, 5, 1),
        abc(LOP_RETURN, 0, 1),
    });
    h.stack[3] = tableValue();

    SymbolizerConfig config;
    config.outputPath = output;
    config.writeBacktrace = true;
    config.backtraceOutputPath = control;
    config.invalidateLocalsAfter = 100;
    config.maxEvents = 1000;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v5-test.luau", {}, error)) return 10;

    h.before(z, 0);
    h.stack[0] = functionValue("print");
    h.before(z, 2);
    h.stack[1] = numberValue(77);
    h.before(z, 4);
    h.before(z, 5);                 // table store
    h.stack[2] = h.stack[1];
    h.before(z, 6);                 // table load
    h.stack[4] = h.stack[2];
    h.before(z, 7);                 // move
    h.before(z, 8);                 // call
    z.finish(0, {});

    const std::string text = slurp(output);
    const std::string flow = slurp(control);
    if (text.find("TABLE_WRITE") == std::string::npos || text.find("TABLE_READ") == std::string::npos) return 11;
    if (flow.find("GLOBAL_FUNCTION_CALL") == std::string::npos) return 12;
    if (flow.find("arg[1] R1") == std::string::npos || flow.find("arg[2] R2") == std::string::npos || flow.find("arg[4] R4") == std::string::npos) return 13;
    if (flow.find("table:") == std::string::npos || flow.find("value_path: global:source") == std::string::npos) return 14;
    if (flow.find("destination_chain:") == std::string::npos) return 15;
    if (flow.find("vreg=true") == std::string::npos) return 16;
    return 0;
}


static int testFastcall()
{
    const std::string output = "/mnt/data/v5-fastcall.txt";
    const std::string control = "/mnt/data/v5-fastcall-control.txt";
    Harness h({stringValue("source"), numberValue(1)}, {
        abc(LOP_GETGLOBAL, 0), 0,
        abc(LOP_FASTCALL1, 62, 0, 2),
        abc(LOP_MOVE, 2, 0),
        abc(LOP_CALL, 1, 2, 2),
        abc(LOP_ADDK, 3, 1, 1),
        abc(LOP_RETURN, 0, 1),
    });
    SymbolizerConfig config;
    config.outputPath = output;
    config.writeBacktrace = true;
    config.captureReassembly = true;
    config.backtraceOutputPath = control;
    config.maxEvents = 1000;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v5-fastcall.luau", {}, error)) return 30;
    h.before(z, 0);
    h.stack[0] = numberValue(21);
    h.before(z, 2);
    // Optimized tonumber returns through the CALL descriptor's R1 destination.
    h.stack[1] = numberValue(21);
    h.before(z, 5);
    h.stack[3] = numberValue(22);
    h.before(z, 6);
    z.finish(0, {});
    const std::string text = slurp(output);
    const std::string flow = slurp(control);
    if (text.find("FASTCALL tonumber optimized=true") == std::string::npos) return 31;
    if (text.find("fastcallret:tonumber") == std::string::npos) return 32;
    if (flow.find("GLOBAL_FUNCTION_CALL") == std::string::npos || flow.find("arg[1] R0") == std::string::npos) return 33;
    if (flow.find("global:source") == std::string::npos) return 34;

    const RuntimeDecompileSnapshot snapshot = z.decompileSnapshot();
    if (snapshot.callHints.size() != 1) return 35;
    const RuntimeCallHintRecord& hint = snapshot.callHints.front();
    if (hint.functionIndex != 0 || hint.pc != 4 || hint.argumentCount != 1 ||
        hint.returnCount != 1 || hint.observations != 1)
        return 36;
    return 0;
}


static int testSetList()
{
    const std::string output = "/mnt/data/v5-setlist.txt";
    const std::string control = "/mnt/data/v5-setlist-control.txt";
    Harness h({stringValue("source")}, {
        abc(LOP_GETGLOBAL, 1), 0,
        abc(LOP_SETLIST, 3, 1, 2), 124,
        abc(LOP_GETTABLEN, 2, 3, 123),
        abc(LOP_RETURN, 0, 1),
    });
    h.stack[3] = tableValue();
    SymbolizerConfig config;
    config.outputPath = output;
    config.writeBacktrace = true;
    config.backtraceOutputPath = control;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v5-setlist.luau", {}, error)) return 40;
    h.before(z, 0);
    h.stack[1] = numberValue(88);
    h.before(z, 2);
    h.before(z, 4);
    h.stack[2] = h.stack[1];
    h.before(z, 5);
    z.finish(0, {});
    const std::string text = slurp(output);
    const std::string flow = slurp(control);
    if (text.find("LIST_WRITE R3 start=124 count=1") == std::string::npos) return 41;
    if (flow.find("[124]") == std::string::npos || flow.find("global:source") == std::string::npos) return 42;
    return 0;
}


static int testTransferAge()
{
    const std::string output = "/mnt/data/v5-transfer-age.txt";
    Harness h({stringValue("source")}, {
        abc(LOP_GETGLOBAL, 0), 0,
        abc(LOP_NOP),
        abc(LOP_NOP),
        abc(LOP_MOVE, 1, 0),
        abc(LOP_RETURN, 0, 1),
    });
    SymbolizerConfig config;
    config.outputPath = output;
    config.transferLimit = 1;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v5-transfer-age.luau", {}, error)) return 50;
    h.before(z, 0);
    h.stack[0] = numberValue(4);
    h.before(z, 2);
    h.before(z, 3);
    h.before(z, 4);
    h.stack[1] = h.stack[0];
    h.before(z, 5);
    z.finish(0, {});
    const std::string text = slurp(output);
    if (text.find("rejected=transfer-age") == std::string::npos) return 51;
    return 0;
}

static int testPersistentSurvivesLocalExpiry()
{
    const std::string output = "/mnt/data/v5-persistent-expiry.txt";
    Harness h({stringValue("source")}, {
        abc(LOP_GETGLOBAL, 0), 0,
        abc(LOP_SETTABLEN, 0, 3, 0),
        abc(LOP_NOP),
        abc(LOP_NOP),
        abc(LOP_NOP),
        abc(LOP_GETTABLEN, 1, 3, 0),
        abc(LOP_RETURN, 0, 1),
    });
    h.stack[3] = tableValue();
    SymbolizerConfig config;
    config.outputPath = output;
    config.invalidateLocalsAfter = 1;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v5-persistent-expiry.luau", {}, error)) return 60;
    h.before(z, 0);
    h.stack[0] = numberValue(91);
    h.before(z, 2);
    h.before(z, 3);
    h.before(z, 4);
    h.before(z, 5);
    h.before(z, 6);
    h.stack[1] = h.stack[0];
    h.before(z, 7);
    z.finish(0, {});
    const std::string text = slurp(output);
    if (text.find("TABLE_READ") == std::string::npos || text.find("writes: R1=new=S1[global:source#1,pure=true,vreg=true,instance=false]") == std::string::npos) return 61;
    return 0;
}

static int testLimits()
{
    const std::string output = "/mnt/data/v5-limits.txt";
    Harness h({stringValue("source")}, {
        abc(LOP_GETGLOBAL, 0), 0,
        abc(LOP_NOP),
        abc(LOP_NOP),
        abc(LOP_MOVE, 1, 0),
        abc(LOP_RETURN, 0, 1),
    });
    SymbolizerConfig config;
    config.outputPath = output;
    config.invalidateLocalsAfter = 1;
    config.transferLimit = 1;
    config.maxEvents = 1000;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v5-test.luau", {}, error)) return 20;
    h.before(z, 0);
    h.stack[0] = numberValue(4);
    h.before(z, 2);
    h.before(z, 3);
    h.before(z, 4);
    h.stack[1] = h.stack[0];
    h.before(z, 5);
    z.finish(0, {});
    const std::string text = slurp(output);
    if (text.find("locals_invalidated: 0") != std::string::npos) return 21;
    return 0;
}

static int testAutomaticArgumentOrigins()
{
    const std::string output = "/mnt/data/v6-automatic-origins.txt";
    Harness h({stringValue("print")}, {
        abc(LOP_GETGLOBAL, 3), 0,
        abc(LOP_GETTABLEN, 1, 5, 123),
        abc(LOP_MOVE, 2, 1),
        abc(LOP_MOVE, 4, 2),
        abc(LOP_CALL, 3, 2, 1),
        abc(LOP_GETTABLEN, 6, 5, 123),
        abc(LOP_RETURN, 0, 1),
    });
    h.stack[5] = tableValue();

    SymbolizerConfig config;
    config.outputPath = output;
    config.maxEvents = 1000;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v6-automatic-origins.luau", {}, error)) return 1;

    h.before(z, 0);
    h.stack[3] = functionValue("print");
    h.before(z, 2);
    h.stack[1] = numberValue(77);
    h.before(z, 3);
    h.stack[2] = h.stack[1];
    h.before(z, 4);
    h.stack[4] = h.stack[2];
    h.before(z, 5);
    h.before(z, 6);
    h.stack[6] = h.stack[1];
    h.before(z, 7);
    z.finish(0, {});

    const std::string text = slurp(output);
    const std::size_t origin = text.find("origin_arg1_count=1");
    if (origin == std::string::npos || text.find("origin_arg1[1]=R4<-", origin) == std::string::npos ||
        text.find("[124]", origin) == std::string::npos) return 2;
    const std::size_t eventStart = text.rfind("=== event", origin);
    const std::size_t definition = text.find("label=\"origin-table:", eventStart);
    if (definition == std::string::npos || definition > origin || text.find("origin_table_symbols: 1") == std::string::npos) return 3;
    if (text.find(" origin_arg1=R") != std::string::npos) return 4;
    return 0;
}

static int testVersionedWriteGraph()
{
    const std::string output = "/mnt/data/v5-versioned-write-graph.txt";
    Harness h({stringValue("print")}, {
        abc(LOP_GETGLOBAL, 1), 0,
        abc(LOP_GETTABLEN, 7, 8, 123), // table[124] -> R7
        abc(LOP_MOVE, 6, 7),
        abc(LOP_MOVE, 5, 6),
        abc(LOP_MOVE, 2, 6),           // old R2 version
        abc(LOP_MOVE, 4, 2),           // R4 captures that exact R2 version
        abc(LOP_MOVE, 3, 4),
        abc(LOP_LOADN, 10, 99),
        abc(LOP_MOVE, 2, 5),
        abc(LOP_MOVE, 2, 10),
        abc(LOP_LOADN, 2, 44),
        abc(LOP_MOVE, 2, 4),
        abc(LOP_MOVE, 2, 3),
        abc(LOP_ADD, 2, 2, 10),        // self-read must point to pre-write R2
        abc(LOP_CALL, 1, 2, 1),
        abc(LOP_RETURN, 0, 1),
    });
    h.stack[8] = tableValue();

    SymbolizerConfig config;
    config.outputPath = output;
    config.maxEvents = 1000;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v5-versioned-write-graph.luau", {}, error)) return 1;

    h.before(z, 0);
    h.stack[1] = functionValue("print");
    h.before(z, 2);
    h.stack[7] = numberValue(452);
    h.before(z, 3);
    h.stack[6] = h.stack[7];
    h.before(z, 4);
    h.stack[5] = h.stack[6];
    h.before(z, 5);
    h.stack[2] = h.stack[6];
    h.before(z, 6);
    h.stack[4] = h.stack[2];
    h.before(z, 7);
    h.stack[3] = h.stack[4];
    h.before(z, 8);
    h.stack[10] = numberValue(99);
    h.before(z, 9);
    h.stack[2] = h.stack[5];
    h.before(z, 10);
    h.stack[2] = h.stack[10];
    h.before(z, 11);
    h.stack[2] = numberValue(44);
    h.before(z, 12);
    h.stack[2] = h.stack[4];
    h.before(z, 13);
    h.stack[2] = h.stack[3];
    h.before(z, 14);
    h.stack[2] = numberValue(551);
    h.before(z, 15);
    h.before(z, 16);
    z.finish(0, {});

    const std::string text = slurp(output);
    if (text.find("origin_arg1[1]=R2<-") == std::string::npos || text.find("[124]") == std::string::npos)
        return 2;
    if (text.find("origin_arg1[1]=R2<-") == std::string::npos || text.find("op:ADD@I") == std::string::npos)
        return 3;
    if (text.find("current_write=") == std::string::npos || text.find("tree_length=") == std::string::npos)
        return 4;
    // Source versions are printed in parentheses and must refer to older nodes;
    // the graph should never report a cycle/unresolved origin for this case.
    if (text.find("R2[") == std::string::npos || text.find("](") == std::string::npos ||
        text.find("origin_table_symbols: 1") == std::string::npos)
        return 5;
    return 0;
}

static int testDynamicCallReturnCount()
{
    const std::string output = "/mnt/data/v147-dynamic-returns.txt";
    Harness h({stringValue("string.format")}, {
        abc(LOP_GETGLOBAL, 0), 0,
        abc(LOP_CALL, 0, 3, 0),
        abc(LOP_RETURN, 0, 1),
    });

    SymbolizerConfig config;
    config.outputPath = output;
    config.maxEvents = 1000;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v147-dynamic-returns.luau", {}, error)) return 1;

    h.before(z, 0);
    h.stack[0] = functionValue("string.format");
    h.stack[1] = stringValue("%s:%d");
    h.stack[2] = numberValue(7);
    h.L.top = h.stack.data() + 3;
    h.before(z, 2);

    // The call returns one value in R0. R1 and R2 survive as arguments and
    // must not be reclassified as additional returns.
    h.stack[0] = stringValue("value:7");
    h.L.top = h.stack.data() + 1;
    h.before(z, 3);
    z.finish(0, {});

    const std::string text = slurp(output);
    const std::size_t call = text.find("GLOBAL_FUNCTION_CALL R0 args=2 returns=1");
    if (call == std::string::npos) return 2;
    const std::size_t eventStart = text.rfind("=== event", call);
    const std::size_t eventEnd = text.find("=== event", call);
    const std::string block = text.substr(eventStart, eventEnd == std::string::npos ? std::string::npos : eventEnd - eventStart);
    if (block.find("writes: R0=") == std::string::npos || block.find(", R1=") != std::string::npos ||
        block.find(", R2=") != std::string::npos)
        return 3;
    if (block.find("callret#") == std::string::npos) return 4;
    return 0;
}

static int testPairSymbolize()
{
    auto run = [](bool enabled, const std::string& output) {
        Harness h({stringValue("source")}, {
            abc(LOP_GETGLOBAL, 0), 0,
            abc(LOP_LOADN, 1, 5),
            abc(LOP_ADD, 2, 0, 1),
            abc(LOP_RETURN, 0, 1),
        });
        SymbolizerConfig config;
        config.outputPath = output;
        config.pairSymbolize = enabled;
        config.maxEvents = 1000;
        LuauSymbolizer z(config);
        std::string error;
        if (!z.start(&h.L, "@v147-pair.luau", {}, error)) return false;
        h.before(z, 0);
        h.stack[0] = numberValue(10);
        h.before(z, 2);
        h.stack[1] = numberValue(5);
        h.before(z, 3);
        h.stack[2] = numberValue(15);
        h.before(z, 4);
        z.finish(0, {});
        return true;
    };

    const std::string offPath = "/mnt/data/v147-pair-off.txt";
    const std::string onPath = "/mnt/data/v147-pair-on.txt";
    if (!run(false, offPath) || !run(true, onPath)) return 1;
    const std::string off = slurp(offPath);
    const std::string on = slurp(onPath);
    if (off.find("pair_symbolized=") != std::string::npos || off.find("pair_symbols_created: 0") == std::string::npos)
        return 2;
    if (on.find("pair_symbolized=R1") == std::string::npos ||
        on.find("label=\"pair:ADD:R1#") == std::string::npos ||
        on.find("pair_symbols_created: 1") == std::string::npos)
        return 3;
    return 0;
}

static int testScriptTableFunctionIsNotNative()
{
    const std::string output = "/mnt/data/v147-script-table-call.txt";
    Harness h({stringValue("fn")}, {
        abc(LOP_GETTABLEKS, 5, 3), 0,
        abc(LOP_CALL, 5, 1, 2),
        abc(LOP_RETURN, 0, 1),
    });
    h.stack[3] = tableValue();

    SymbolizerConfig config;
    config.outputPath = output;
    config.logAllInstructions = true;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v147-script-table-call.luau", {}, error)) return 1;

    h.before(z, 0);
    h.stack[5] = functionValue("script-fn");
    h.before(z, 2);
    h.stack[5] = numberValue(9);
    h.before(z, 3);
    z.finish(0, {});

    const std::string text = slurp(output);
    if (text.find("event: CALL R5 args=0 returns=1") == std::string::npos) return 2;
    if (text.find("GLOBAL_FUNCTION_CALL R5") != std::string::npos) return 3;
    if (text.find("label=\"callret#") != std::string::npos) return 4;
    return 0;
}


static int testParametersHistoryOnly()
{
    const std::string output = "/mnt/data/v147-parameters-history-only.txt";

    std::vector<TValue> stack(24);
    for (TValue& value : stack) value.tt = LUA_TNIL;
    std::vector<TValue> parentConstants{stringValue("source")};
    std::vector<Instruction> parentCode{
        abc(LOP_GETGLOBAL, 1), 0,
        abc(LOP_CALL, 0, 2, 2),
        abc(LOP_RETURN, 0, 1),
    };
    std::vector<Instruction> childCode{
        abc(LOP_MOVE, 1, 0),
        abc(LOP_RETURN, 1, 2),
    };

    Proto parentProto{};
    parentProto.maxstacksize = 6;
    parentProto.k = parentConstants.data();
    parentProto.sizek = int(parentConstants.size());
    parentProto.code = parentCode.data();
    parentProto.sizecode = int(parentCode.size());
    parentProto.source = makeString("@v147-parent.luau");

    Proto childProto{};
    childProto.maxstacksize = 3;
    childProto.numparams = 1;
    childProto.code = childCode.data();
    childProto.sizecode = int(childCode.size());
    childProto.source = makeString("@v147-child.luau");

    auto* parentFunction = new GCObject{};
    parentFunction->cl.isC = 0;
    parentFunction->cl.l.p = &parentProto;
    TValue parentFunctionValue{};
    parentFunctionValue.tt = LUA_TFUNCTION;
    parentFunctionValue.value.gc = parentFunction;

    auto* childFunction = new GCObject{};
    childFunction->cl.isC = 0;
    childFunction->cl.l.p = &childProto;
    TValue childFunctionValue{};
    childFunctionValue.tt = LUA_TFUNCTION;
    childFunctionValue.value.gc = childFunction;
    stack[0] = childFunctionValue;

    CallInfo frames[2]{};
    frames[0].base = stack.data();
    frames[0].func = &parentFunctionValue;
    frames[0].top = stack.data() + 6;
    frames[0].p = &parentProto;
    frames[0].savedpc = parentCode.data();
    frames[1].base = stack.data() + 12;
    frames[1].func = &stack[0];
    frames[1].top = stack.data() + 15;
    frames[1].p = &childProto;
    frames[1].savedpc = childCode.data();

    LuaTable gt{};
    lua_State L{};
    L.stack = stack.data();
    L.top = stack.data() + 6;
    L.base = stack.data();
    L.stack_last = stack.data() + stack.size();
    L.base_ci = &frames[0];
    L.ci = &frames[0];
    L.gt = &gt;
    lua_Debug debug{};
    debug.currentline = 3;

    SymbolizerConfig config;
    config.outputPath = output;
    config.logAllInstructions = true;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&L, "@v147-parent.luau", {}, error)) return 1;

    frames[0].savedpc = parentCode.data() + 1;
    z.onStep(&L, &debug);
    stack[1] = numberValue(42);
    frames[0].savedpc = parentCode.data() + 3;
    z.onStep(&L, &debug);

    stack[12] = stack[1];
    L.ci = &frames[1];
    L.base = frames[1].base;
    L.top = frames[1].base + 1;
    frames[1].savedpc = childCode.data() + 1;
    z.onStep(&L, &debug);
    stack[13] = stack[12];
    frames[1].savedpc = childCode.data() + 2;
    z.onStep(&L, &debug);

    L.ci = &frames[0];
    L.base = frames[0].base;
    stack[0] = stack[13];
    L.top = stack.data() + 1;
    frames[0].savedpc = parentCode.data() + 4;
    z.onStep(&L, &debug);
    z.finish(0, {});

    const std::string text = slurp(output);
    const std::size_t move = text.find("instruction: MOVE A=1 B=0");
    if (move == std::string::npos) return 2;
    const std::size_t eventStart = text.rfind("=== event", move);
    const std::size_t eventEnd = text.find("=== event", move);
    const std::string block = text.substr(eventStart, eventEnd == std::string::npos ? std::string::npos : eventEnd - eventStart);
    if (block.find("reads: none") == std::string::npos || block.find("writes: none") == std::string::npos)
        return 3;
    if (block.find("R1 [current_write=") == std::string::npos || block.find("R0[") == std::string::npos)
        return 4;
    if (text.find("param:") != std::string::npos)
        return 5;
    return 0;
}

static int testNumericForLoopVersions()
{
    const std::string output = "/mnt/data/v148-numeric-for.txt";
    Harness h({stringValue("source")}, {
        abc(LOP_GETGLOBAL, 1), 0,
        abc(LOP_LOADN, 0, 3),
        abc(LOP_LOADN, 2, 0),
        abc(LOP_FORNPREP, 0),
        abc(LOP_FORNLOOP, 0),
        abc(LOP_RETURN, 0, 1),
    });

    SymbolizerConfig config;
    config.outputPath = output;
    config.logAllInstructions = true;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v148-numeric-for.luau", {}, error)) return 1;

    h.before(z, 0);
    h.stack[1] = numberValue(1);
    h.before(z, 2);
    h.stack[0] = numberValue(3);
    h.before(z, 3);
    h.stack[2] = numberValue(0);
    h.before(z, 4);
    h.before(z, 5); // FORNPREP performs no nominal write
    h.stack[2] = numberValue(1);
    h.before(z, 6); // FORNLOOP updates only R2
    z.finish(0, {});

    const std::string text = slurp(output);
    const std::size_t loop = text.find("NUMERIC_FOR_ADVANCE index=R2 step=R1 limit=R0");
    if (loop == std::string::npos || text.find("unknown:FORNLOOP") != std::string::npos) return 2;
    const std::size_t eventStart = text.rfind("=== event", loop);
    const std::size_t eventEnd = text.find("=== event", loop);
    const std::string block = text.substr(eventStart, eventEnd == std::string::npos ? std::string::npos : eventEnd - eventStart);
    if (block.find("op:FORNLOOP_ADD@I") == std::string::npos || block.find("R2[") == std::string::npos ||
        block.find("R1[") == std::string::npos || block.find("  R3 [current_write=") != std::string::npos)
        return 3;
    return 0;
}

static int testGenericForPostState()
{
    const std::string output = "/mnt/data/v155-generic-for-post-state.txt";
    Harness h({stringValue("source")}, {
        abc(LOP_GETGLOBAL, 0), 0,
        abc(LOP_FORGLOOP, 0), 2,
        abc(LOP_MOVE, 5, 3),
        abc(LOP_RETURN, 0, 1),
    });

    SymbolizerConfig config;
    config.outputPath = output;
    config.logAllInstructions = true;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v155-generic-for.luau", {}, error)) return 1;

    h.before(z, 0);
    h.stack[0] = functionValue("iterator");
    h.before(z, 2);
    h.stack[2] = numberValue(1);      // iterator control
    h.stack[3] = numberValue(7);      // first yielded value
    h.stack[4] = stringValue("init"); // second yielded value
    h.before(z, 4);
    h.stack[5] = h.stack[3];
    h.before(z, 5);
    h.before(z, 6);
    z.finish(0, {});

    const std::string text = slurp(output);
    if (text.find("label=\"forgret:control#") == std::string::npos ||
        text.find("original=\"number:1\"") == std::string::npos)
        return 2;
    if (text.find("label=\"forgret:value1#") == std::string::npos ||
        text.find("original=\"number:7\"") == std::string::npos)
        return 3;
    if (text.find("label=\"forgret:value2#") == std::string::npos ||
        text.find("original=\"string:\\\"init\\\"\"") == std::string::npos)
        return 4;
    if (text.find("DIRECT_TRANSFER R3 -> R5 rejected") != std::string::npos ||
        text.find("DIRECT_TRANSFER R3 -> R5") == std::string::npos)
        return 5;
    return 0;
}

static int testSparseRuntimeCallHints()
{
    Harness h({stringValue("mystery")}, {
        abc(LOP_GETGLOBAL, 0), 0,
        abc(LOP_CALL, 0, 0, 0),
        abc(LOP_RETURN, 0, 1),
    });

    SymbolizerConfig config;
    config.outputPath = "/mnt/data/v155-runtime-call-hints.txt";
    config.captureReassembly = true;
    LuauSymbolizer z(config);
    std::string error;
    const std::string serializedChunk("\x09\x01\x00\x00", 4);
    if (!z.start(&h.L, "@v155-runtime-hints.luau", serializedChunk, error)) return 1;

    h.before(z, 0);
    h.stack[0] = functionValue("mystery");
    h.stack[1] = numberValue(10);
    h.stack[2] = numberValue(20);
    h.L.top = h.stack.data() + 3;
    h.before(z, 2);
    h.stack[0] = numberValue(30);
    h.L.top = h.stack.data() + 1;
    h.before(z, 3);
    z.finish(0, {});

    const RuntimeDecompileSnapshot snapshot = z.decompileSnapshot();
    if (snapshot.compiledBytecode != std::vector<std::uint8_t>(serializedChunk.begin(), serializedChunk.end()) ||
        snapshot.callHints.size() != 1) return 2;
    const RuntimeCallHintRecord& hint = snapshot.callHints.front();
    if (hint.functionIndex != 0 || hint.pc != 2 || hint.argumentCount != 2 ||
        hint.returnCount != 1 || hint.observations != 1)
        return 3;
    return 0;
}

static int testAmbiguousDynamicCallWidthStaysSparse()
{
    Harness h({stringValue("mystery")}, {
        abc(LOP_GETGLOBAL, 0), 0,
        abc(LOP_CALL, 0, 2, 0),
        abc(LOP_RETURN, 0, 1),
    });

    SymbolizerConfig config;
    config.outputPath = "/mnt/data/v155-ambiguous-runtime-call-hints.txt";
    config.captureReassembly = true;
    LuauSymbolizer z(config);
    std::string error;
    if (!z.start(&h.L, "@v155-ambiguous-runtime-hints.luau", "chunk", error)) return 1;

    h.before(z, 0);
    h.stack[0] = functionValue("mystery");
    h.stack[1] = numberValue(42);
    h.L.top = h.stack.data() + 2;
    h.before(z, 2);

    // The call appears to return the same value as an existing argument while
    // the host keeps top unchanged.  The trace may infer one changed result for
    // local bookkeeping, but it must not publish that guess as a stable width.
    h.stack[0] = numberValue(42);
    h.L.top = h.stack.data() + 2;
    h.before(z, 3);
    z.finish(0, {});

    const RuntimeDecompileSnapshot snapshot = z.decompileSnapshot();
    if (snapshot.callHints.size() != 1) return 2;
    const RuntimeCallHintRecord& hint = snapshot.callHints.front();
    if (hint.argumentCount != 1 || hint.returnCount != -1 || hint.observations != 1)
        return 3;
    return 0;
}

static int testVregRegisterLifetime()
{
    auto run = [](std::uint64_t vregTime, const std::string& output) {
        Harness h({stringValue("source")}, {
            abc(LOP_GETGLOBAL, 0), 0,
            abc(LOP_SETTABLEN, 0, 3, 0),
            abc(LOP_GETTABLEN, 1, 3, 0),
            abc(LOP_NOP),
            abc(LOP_NOP),
            abc(LOP_MOVE, 2, 1),
            abc(LOP_RETURN, 0, 1),
        });
        h.stack[3] = tableValue();
        SymbolizerConfig config;
        config.outputPath = output;
        config.logAllInstructions = true;
        config.invalidateLocalsAfter = 1;
        config.vregTime = vregTime;
        LuauSymbolizer z(config);
        std::string error;
        if (!z.start(&h.L, "@v148-vreg-time.luau", {}, error)) return false;
        h.before(z, 0);
        h.stack[0] = numberValue(91);
        h.before(z, 2);
        h.before(z, 3);
        h.stack[1] = h.stack[0];
        h.before(z, 4);
        h.before(z, 5);
        h.before(z, 6);
        h.stack[2] = h.stack[1];
        h.before(z, 7);
        z.finish(0, {});
        return true;
    };

    const std::string unlimitedPath = "/mnt/data/v148-vreg-unlimited.txt";
    const std::string timedPath = "/mnt/data/v148-vreg-timed.txt";
    if (!run(0, unlimitedPath) || !run(2, timedPath)) return 1;
    const std::string unlimited = slurp(unlimitedPath);
    const std::string timed = slurp(timedPath);
    if (unlimited.find("vreg_time: 0") == std::string::npos ||
        unlimited.find("DIRECT_TRANSFER R1 -> R2") == std::string::npos ||
        unlimited.find("rejected=") != std::string::npos ||
        unlimited.find("vreg_symbols_expired: 0") == std::string::npos)
        return 2;
    if (timed.find("vreg_time: 2") == std::string::npos ||
        timed.find("vreg_symbols_expired: 1") == std::string::npos)
        return 3;
    const std::size_t move = timed.find("instruction: MOVE A=2 B=1");
    if (move == std::string::npos) return 4;
    const std::size_t eventStart = timed.rfind("=== event", move);
    const std::size_t eventEnd = timed.find("=== event", move);
    const std::string block = timed.substr(eventStart, eventEnd == std::string::npos ? std::string::npos : eventEnd - eventStart);
    if (block.find("reads: none") == std::string::npos || block.find("writes: none") == std::string::npos)
        return 5;
    return 0;
}

int main()
{
    if (int rc = testPureAndAccesses(false, false)) { std::cerr << "compact pure test " << rc << '\n'; return 10 + rc; }
    if (int rc = testPureAndAccesses(false, true)) { std::cerr << "instrument pure test " << rc << '\n'; return 30 + rc; }
    if (int rc = testPureAndAccesses(true, false)) { std::cerr << "compact no-pure test " << rc << '\n'; return 50 + rc; }
    if (int rc = testPersistentTableAndBacktrace()) { std::cerr << "backtrace test " << rc << '\n'; return 70 + rc; }
    if (int rc = testFastcall()) { std::cerr << "fastcall test " << rc << '\n'; return 90 + rc; }
    if (int rc = testSetList()) { std::cerr << "setlist test " << rc << '\n'; return 110 + rc; }
    if (int rc = testTransferAge()) { std::cerr << "transfer-age test " << rc << '\n'; return 130 + rc; }
    if (int rc = testPersistentSurvivesLocalExpiry()) { std::cerr << "persistent-expiry test " << rc << '\n'; return 150 + rc; }
    if (int rc = testLimits()) { std::cerr << "limit test " << rc << '\n'; return 170 + rc; }
    if (int rc = testAutomaticArgumentOrigins()) { std::cerr << "automatic-origin test " << rc << '\n'; return 190 + rc; }
    if (int rc = testVersionedWriteGraph()) { std::cerr << "versioned-write test " << rc << '\n'; return 220 + rc; }
    if (int rc = testDynamicCallReturnCount()) { std::cerr << "dynamic-return test " << rc << '\n'; return 250 + rc; }
    if (int rc = testPairSymbolize()) { std::cerr << "pair-symbolize test " << rc << '\n'; return 270 + rc; }
    if (int rc = testScriptTableFunctionIsNotNative()) { std::cerr << "script-table-call test " << rc << '\n'; return 280 + rc; }
    if (int rc = testParametersHistoryOnly()) { std::cerr << "parameter-history test " << rc << '\n'; return 290 + rc; }
    if (int rc = testNumericForLoopVersions()) { std::cerr << "numeric-for test " << rc << '\n'; return 310 + rc; }
    if (int rc = testGenericForPostState()) { std::cerr << "generic-for post-state test " << rc << '\n'; return 330 + rc; }
    if (int rc = testSparseRuntimeCallHints()) { std::cerr << "runtime-call-hint test " << rc << '\n'; return 350 + rc; }
    if (int rc = testAmbiguousDynamicCallWidthStaysSparse()) { std::cerr << "ambiguous-runtime-call-hint test " << rc << '\n'; return 360 + rc; }
    if (int rc = testVregRegisterLifetime()) { std::cerr << "vreg-time test " << rc << '\n'; return 380 + rc; }
    std::cout << "symbolizer mode regressions passed\n";
    return 0;
}
