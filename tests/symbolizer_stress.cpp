#include "LuauSymbolizer.hpp"
#include "lstate.h"
#include "Luau/Bytecode.h"

#include <chrono>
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

int main(int argc, char** argv)
{
    // Full-context events are intentionally large; keep the default regression small.
    // Pass an explicit count to stress larger traces.
    const int target = argc > 1 ? std::stoi(argv[1]) : 1000;
    const std::string output = argc > 2 ? argv[2] : "/mnt/data/v5-stress.txt";

    std::vector<TValue> stack(8);
    for (auto& v : stack) v.tt = LUA_TNIL;
    std::vector<TValue> constants{stringValue("source")};
    std::vector<Instruction> code{
        abc(LOP_GETGLOBAL, 0), 0,
        abc(LOP_MOVE, 1, 0),
        abc(LOP_MOVE, 0, 1),
    };

    Proto proto{};
    proto.maxstacksize = 4;
    proto.k = constants.data();
    proto.sizek = int(constants.size());
    proto.code = code.data();
    proto.sizecode = int(code.size());
    proto.source = makeString("@stress.luau");

    auto* function = new GCObject{};
    function->cl.isC = 0;
    function->cl.l.p = &proto;
    TValue functionValue{};
    functionValue.tt = LUA_TFUNCTION;
    functionValue.value.gc = function;

    CallInfo ci{};
    ci.base = stack.data();
    ci.func = &functionValue;
    ci.top = stack.data() + 4;
    ci.p = &proto;
    ci.savedpc = code.data();

    LuaTable gt{};
    lua_State L{};
    L.stack = stack.data();
    L.top = stack.data() + 4;
    L.base = stack.data();
    L.stack_last = stack.data() + stack.size();
    L.base_ci = &ci;
    L.ci = &ci;
    L.gt = &gt;

    lua_Debug debug{};
    debug.currentline = 3;

    SymbolizerConfig config;
    config.outputPath = output;
    config.maxEvents = 0;
    LuauSymbolizer symbolizer(config);
    std::string error;
    if (!symbolizer.start(&L, "@stress.luau", {}, error))
    {
        std::cerr << error << '\n';
        return 2;
    }

    auto before = [&](int pc) {
        ci.savedpc = code.data() + pc + 1;
        symbolizer.onStep(&L, &debug);
    };

    const auto start = std::chrono::steady_clock::now();
    before(0);
    stack[0] = numberValue(123);
    before(2);

    int emitted = 1;
    while (emitted < target)
    {
        stack[1] = stack[0];
        before(3);
        ++emitted;
        if (emitted >= target) break;
        stack[0] = stack[1];
        before(2);
        ++emitted;
    }
    symbolizer.finish(0, {});
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    std::ifstream file(output, std::ios::binary | std::ios::ate);
    const auto bytes = file ? file.tellg() : std::streampos(-1);
    std::cout << "instructions=" << symbolizer.instructionCount()
              << " events=" << symbolizer.eventCount()
              << " seconds=" << seconds
              << " bytes=" << bytes << '\n';
    return symbolizer.eventCount() + 1 < static_cast<std::uint64_t>(target) ? 3 : 0;
}
