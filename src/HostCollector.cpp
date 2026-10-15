#include "HostCollector.hpp"

#include "lua.h"

#include "lbuffer.h"
#include "lclass.h"
#include "lfunc.h"
#include "lgc.h"
#include "lmem.h"
#include "lobject.h"
#include "lstate.h"
#include "lstring.h"
#include "ltable.h"
#include "ltm.h"
#include "ludata.h"
#include "lvector.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace roblox
{
namespace
{
// The host's mark: a bit of the header Luau's collector does not use (it has
// white0, white1, black and fixed, bits 0-3). Set on everything reached while
// a collection runs, and cleared on everything again before it returns.
constexpr std::uint8_t kHostMark = 1 << 4;
static_assert(((1 << WHITE0BIT) | (1 << WHITE1BIT) | (1 << BLACKBIT) | (1 << FIXEDBIT)) == 0x0f,
    "Luau's collector uses more than the low four bits of GCheader::marked");

constexpr std::size_t kMinimumAllowance = 8u << 20;

HostCollectorStats gStats;
HostRootProvider gRootProvider = nullptr;

struct Pacing
{
    const global_State* global = nullptr;
    std::size_t hostAfter = 0;  // the host's bytes after the last collection
    std::size_t totalAfter = 0; // the heap's
};
Pacing gPacing;

struct Collector
{
    lua_State* L = nullptr;
    global_State* g = nullptr;
    std::uint8_t host = 0;
    // The guest's collector is marking: a host object it has reached (gray
    // or black) may be on one of its lists, so only a white one can go.
    bool marking = false;
    // It is sweeping: the page its sweep is at must not be freed under it,
    // and a dead object (unreachable at its last atomic phase, not swept
    // yet) is never traversed -- what it points to may be freed already.
    bool sweeping = false;
    std::vector<GCObject*> stack;
    std::vector<LuaTable*> weak; // the host's weak tables reached
    std::size_t objects = 0;

    bool isHost(const GCObject* o) const { return o->gch.memcat == host; }

    void mark(GCObject* o)
    {
        if (!o || (o->gch.marked & kHostMark))
            return;
        o->gch.marked |= kHostMark;
        switch (o->gch.tt)
        {
        case LUA_TSTRING:
        case LUA_TBUFFER:
        case LUA_TVECTOR:
            return; // nothing in it to follow
        default:
            stack.push_back(o);
        }
    }

    template<class Value>
    void markValue(const Value* v)
    {
        if (iscollectable(v))
            mark(gcvalue(v));
    }

    // Whether this collection may free `o`, one of the host's objects.
    bool freeable(const lua_Page* page, GCObject* o) const
    {
        if (isfixed(o))
            return false;
        if (marking && !iswhite(o))
            return false;
        if (sweeping && page == g->sweepgcopage)
            return false;
        switch (o->gch.tt)
        {
        case LUA_TUPVAL:
            // an open upvalue is on its thread's list and the global one
            return !upisopen(gco2uv(o));
        case LUA_TTHREAD:
        {
            const lua_State* th = gco2th(o);
            return th != L && th != g->mainthread && !th->isactive && !th->openupval;
        }
        default:
            return true;
        }
    }

    void traverseTable(LuaTable* h)
    {
        if (h->metatable)
            mark(obj2gco(h->metatable));
        // A guest's weak table is read as strong: what it holds is the guest
        // collector's to clear. A host's is weak, as the guest's collector
        // would treat it -- except that a string is never cleared from one.
        bool weakKey = false;
        bool weakValue = false;
        if (isHost(obj2gco(h)) && h->metatable)
            if (const TValue* mode = gfasttm(g, h->metatable, TM_MODE); mode && ttisstring(mode))
            {
                weakKey = std::strchr(svalue(mode), 'k') != nullptr;
                weakValue = std::strchr(svalue(mode), 'v') != nullptr;
            }
        if (weakKey || weakValue)
            weak.push_back(h);
        for (int i = 0; i < h->sizearray; ++i)
            if (!weakValue || ttisstring(&h->array[i]))
                markValue(&h->array[i]);
        for (int i = 0; i < sizenode(h); ++i)
        {
            LuaNode* n = gnode(h, i);
            if (ttisnil(gval(n)))
            {
                // A key whose value is gone stays until the guest's collector
                // marks it dead: it is still compared by its address.
                if (ttype(gkey(n)) != LUA_TDEADKEY)
                    markValue(gkey(n));
                continue;
            }
            if (!weakKey || ttisstring(gkey(n)))
                markValue(gkey(n));
            if (!weakValue || ttisstring(gval(n)))
                markValue(gval(n));
        }
    }

    void traverse(GCObject* o)
    {
        switch (o->gch.tt)
        {
        case LUA_TUSERDATA:
            if (LuaTable* mt = gco2u(o)->metatable)
                mark(obj2gco(mt));
            break;
        case LUA_TUPVAL:
            markValue(gco2uv(o)->v);
            break;
        case LUA_TFUNCTION:
        {
            Closure* cl = gco2cl(o);
            if (cl->env)
                mark(obj2gco(cl->env));
            if (cl->isC)
            {
                for (int i = 0; i < cl->nupvalues; ++i)
                    markValue(&cl->c.upvals[i]);
            }
            else
            {
                mark(obj2gco(cl->l.p));
                for (int i = 0; i < cl->nupvalues; ++i)
                    markValue(&cl->l.uprefs[i]);
            }
            break;
        }
        case LUA_TTABLE:
            traverseTable(gco2h(o));
            break;
        case LUA_TTHREAD:
        {
            lua_State* th = gco2th(o);
            if (th->gt)
                mark(obj2gco(th->gt));
            if (th->namecall)
                mark(obj2gco(th->namecall));
            // The whole stack, not only below its top: Luau's collector
            // clears what is above the top before it frees anything, and
            // this one does not change the guest's stacks, but lua_getlocal
            // reads a register by its debug info wherever the top is -- a
            // callback's context left above the top was read back as a local
            // after it had been freed.
            for (StkId slot = th->stack; slot < th->stack + th->stacksize; ++slot)
                markValue(slot);
            for (UpVal* uv = th->openupval; uv; uv = uv->u.open.threadnext)
                mark(obj2gco(uv));
            break;
        }
        case LUA_TPROTO:
        {
            Proto* f = gco2p(o);
            if (f->source)
                mark(obj2gco(f->source));
            if (f->debugname)
                mark(obj2gco(f->debugname));
            for (int i = 0; i < f->sizek; ++i)
                markValue(&f->k[i]);
            for (int i = 0; i < f->sizeupvalues; ++i)
                if (f->upvalues[i])
                    mark(obj2gco(f->upvalues[i]));
            for (int i = 0; i < f->sizep; ++i)
                if (f->p[i])
                    mark(obj2gco(f->p[i]));
            for (int i = 0; i < f->sizelocvars; ++i)
                if (f->locvars[i].varname)
                    mark(obj2gco(f->locvars[i].varname));
            if (f->optimized)
                mark(obj2gco(f->optimized));
            if (f->deoptimized)
                mark(obj2gco(f->deoptimized));
            break;
        }
        case LUA_TCLASS:
        {
            LuauClass* c = gco2class(o);
            if (c->name)
                mark(obj2gco(c->name));
            if (c->memberstooffset)
                mark(obj2gco(c->memberstooffset));
            for (std::uint32_t i = 0; i < c->numberofallmembers; ++i)
                if (c->offsettomember[i])
                    mark(obj2gco(c->offsettomember[i]));
            for (std::uint32_t i = 0; i < c->numberofallmembers - c->numberofinstancemembers; ++i)
                markValue(&c->staticmembers[i]);
            if (c->metatable)
                mark(obj2gco(c->metatable));
            if (c->instancemetatable)
                mark(obj2gco(c->instancemetatable));
            break;
        }
        case LUA_TOBJECT:
        {
            LuauObject* x = gco2object(o);
            if (x->lclass)
                mark(obj2gco(x->lclass));
            for (std::uint32_t i = 0; i < x->numberofmembers; ++i)
                markValue(&x->members[i]);
            break;
        }
        default:
            break;
        }
    }

    void propagate()
    {
        while (!stack.empty())
        {
            GCObject* o = stack.back();
            stack.pop_back();
            traverse(o);
        }
    }

    // Will this collection free what `v` holds?
    template<class Value>
    bool doomed(const Value* v) const
    {
        if (!iscollectable(v) || ttisstring(v))
            return false;
        const GCObject* o = gcvalue(v);
        return isHost(o) && !(o->gch.marked & kHostMark);
    }

    void clearWeak()
    {
        for (LuaTable* h : weak)
        {
            for (int i = 0; i < h->sizearray; ++i)
                if (doomed(&h->array[i]))
                    setnilvalue(&h->array[i]);
            for (int i = 0; i < sizenode(h); ++i)
            {
                LuaNode* n = gnode(h, i);
                if (ttisnil(gval(n)))
                    continue;
                if (doomed(gkey(n)) || doomed(gval(n)))
                {
                    setnilvalue(gval(n));
                    if (iscollectable(gkey(n)))
                        setttype(gkey(n), LUA_TDEADKEY);
                }
            }
        }
    }

    // Every object on the heap is looked at once: a guest object is a root
    // (reachable or not, it is the guest collector's to free), and so is a
    // host object this collection may not free.
    static bool rootVisitor(void* context, lua_Page* page, GCObject* o)
    {
        Collector& c = *static_cast<Collector*>(context);
        if (c.sweeping && isdead(c.g, o))
            return false;
        if (!c.isHost(o) || !c.freeable(page, o))
            c.mark(o);
        return false;
    }

    static bool sweepVisitor(void* context, lua_Page* page, GCObject* o)
    {
        Collector& c = *static_cast<Collector*>(context);
        if (o->gch.marked & kHostMark)
        {
            o->gch.marked &= static_cast<std::uint8_t>(~kHostMark);
            return false;
        }
        if (!c.isHost(o) || !c.freeable(page, o))
            return false;
        ++c.objects;
        switch (o->gch.tt)
        {
        case LUA_TPROTO:
            luaF_freeproto(c.L, gco2p(o), page);
            break;
        case LUA_TFUNCTION:
            luaF_freeclosure(c.L, gco2cl(o), page);
            break;
        case LUA_TUPVAL:
            luaF_freeupval(c.L, gco2uv(o), page);
            break;
        case LUA_TTABLE:
            luaH_free(c.L, gco2h(o), page);
            break;
        case LUA_TTHREAD:
            luaE_freethread(c.L, gco2th(o), page);
            break;
        case LUA_TSTRING:
            luaS_free(c.L, gco2ts(o), page);
            break;
        case LUA_TUSERDATA:
            luaU_freeudata(c.L, gco2u(o), page);
            break;
        case LUA_TVECTOR:
            luaVec_freevector(c.L, gco2vec(o), page);
            break;
        case LUA_TBUFFER:
            luaB_freebuffer(c.L, gco2buf(o), page);
            break;
        case LUA_TCLASS:
            luaR_freeclass(c.L, gco2class(o), page);
            break;
        case LUA_TOBJECT:
            luaR_freeobject(c.L, gco2object(o), page);
            break;
        default:
            --c.objects;
            return false;
        }
        return true;
    }

    void markGlobals()
    {
        mark(obj2gco(g->mainthread));
        mark(obj2gco(L));
        markValue(&g->registry);
        markValue(&g->weakregistry);
        for (int i = 0; i < LUA_T_COUNT; ++i)
        {
            if (g->mt[i])
                mark(obj2gco(g->mt[i]));
            if (g->ttname[i])
                mark(obj2gco(g->ttname[i]));
        }
        for (int i = 0; i < TM_N; ++i)
            if (g->tmname[i])
                mark(obj2gco(g->tmname[i]));
        for (int i = 0; i < LUA_UTAG_LIMIT; ++i)
            if (g->udatamt[i])
                mark(obj2gco(g->udatamt[i]));
        for (int i = 0; i < LUA_LUTAG_LIMIT; ++i)
            if (g->lightuserdataname[i])
                mark(obj2gco(g->lightuserdataname[i]));
        for (int i = 0; i < UTAG_INTERNAL_LIMIT; ++i)
        {
            markValue(&g->udatadirect[i].indextm);
            markValue(&g->udatadirect[i].newindextm);
            markValue(&g->udatadirect[i].namecalltm);
            if (g->udatadirectfields[i])
                mark(obj2gco(g->udatadirectfields[i]));
        }
        // open upvalues: never freed here, and what they hold stays
        for (UpVal* uv = g->uvhead.u.open.next; uv != &g->uvhead; uv = uv->u.open.next)
            mark(obj2gco(uv));
    }
};
} // namespace

std::size_t collectHostGarbage(lua_State* state, std::uint8_t category)
{
    global_State* g = state->global;
    // References the embedder marks itself cannot be followed from here.
    if (g->embeddergc)
        return 0;
    for (int i = 0; i < LUA_UTAG_LIMIT; ++i)
        if (g->udatamark[i])
            return 0;
    const auto started = std::chrono::steady_clock::now();
    Collector c;
    c.L = state;
    c.g = g;
    c.host = category;
    c.marking = keepinvariant(g);
    c.sweeping = g->gcstate == GCSsweep;
    c.markGlobals();
    // what the host holds outside the heap (a symbolic path's snapshot)
    if (gRootProvider)
        gRootProvider(&c, [](void* collector, const void* value) {
            static_cast<Collector*>(collector)->markValue(static_cast<const TValue*>(value));
        });
    luaM_visitgco(state, &c, &Collector::rootVisitor);
    c.propagate();
    c.clearWeak();
    const std::size_t before = g->totalbytes;
    luaM_visitgco(state, &c, &Collector::sweepVisitor);
    // the main thread is the one object not on the heap's pages
    g->mainthread->marked &= static_cast<std::uint8_t>(~kHostMark);
    const std::size_t freed = before > g->totalbytes ? before - g->totalbytes : 0;
    ++gStats.collections;
    gStats.freedBytes += freed;
    gStats.freedObjects += c.objects;
    gStats.seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return freed;
}

void hostReentry(lua_State* state, std::uint8_t category)
{
    // CUSTOM_LUAU_HOSTGC_STRESS: collect at every re-entry the host allocated
    // anything before, so a test run puts every debugger path through it
    static const bool stress = [] {
        char* value = nullptr;
        std::size_t length = 0;
        const bool set = _dupenv_s(&value, &length, "CUSTOM_LUAU_HOSTGC_STRESS") == 0 && value;
        std::free(value);
        return set;
    }();
    global_State* g = state->global;
    if (gPacing.global != g)
        gPacing = Pacing{g, 0, 0};
    const std::size_t hostBytes = g->memcatbytes[category];
    const std::size_t allowance = stress ? 1 : std::max(gPacing.totalAfter, kMinimumAllowance);
    if (hostBytes < gPacing.hostAfter + allowance)
        return;
    collectHostGarbage(state, category);
    gPacing.hostAfter = g->memcatbytes[category];
    gPacing.totalAfter = g->totalbytes;
}

HostCollectorStats hostCollectorStats() noexcept
{
    return gStats;
}

void setHostRootProvider(HostRootProvider provider) noexcept
{
    gRootProvider = provider;
}
} // namespace roblox
