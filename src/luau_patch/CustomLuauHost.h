// CustomLuauCLI: Luau's call limits leave the host's frames out. (owner,
// 2026-10-12)
//
// Included by the private copies of VM/src/ldo.cpp, lvmexecute.cpp and
// lvmutils.cpp that CMakeLists.txt makes (the fetched checkout is not
// modified), and read by the debugger and the symbolic engine.
//
// *** THE HOST. *** The debugger and the symbolic engine: a C function the
// debugger made, and a Lua function built from a debugger prototype -- both in
// memory category 254 (kDebuggerMemoryCategory in src/RobloxDebugger.hpp).
//
// *** THE LIMITS. *** Luau limits a thread to 20,000 call frames
// (LUAI_MAXCALLS) and to 200 nested C calls (LUAI_MAXCCALLS), each with an
// eighth more for handling the overflow error. The guest keeps exactly those
// limits, with every frame and C call of the host's left out of its count, so
// where the guest overflows does not depend on whether a handler, a hook body
// or a monitor ran below or above it. The host's own frames and C calls are
// limited at 65,535 -- the C-call counter's own maximum -- so a handler that
// runs at the bottom of a deep guest stack does not overflow either.
//
// A C call is the host's when what it calls is the host's, or when the code
// making it is: the running frame, or -- for a library function the host
// called, pcall or table.sort, say -- the frame that called that function.
//
// *** WHERE THE COUNTS ARE. ***
// - CallInfo::flags (Luau's own flags are bits 0..3): bit 11 this frame is the
//   host's; bit 10 it is left out of the guest's count without being the
//   host's (below); bits 12..31 the frames at or below this one that are left
//   out. All are set as the frame is pushed, so a frame given back -- by a
//   return, an error or a yield -- takes its count with it.
// - lua_State::userdata, which neither Luau nor this program uses otherwise
//   (Luau sets it to NULL for every new thread): bits 0..15 the host's C calls
//   counted in nCcalls; bits 16..31 the same at the coroutine's resume base
//   (what baseCcalls is to nCcalls); bit 32 the guest is handling a call-frame
//   overflow; bit 33 the host is. Luau marks that by a call-frame array past
//   LUAI_MAXCALLS, and the array is now sized for both, so a mark holds only
//   while the array is still past the limit it was for. Bit 34: frames pushed
//   now are left out of the guest's count (below).
//
// *** FRAMES THE GUEST WOULD NOT HAVE HAD. *** A builtin call the compiler
// lowered to FASTCALL runs inline, in no frame of its own. When the debugger
// watches or hooks that builtin it makes the FASTCALL bail into the ordinary
// call (src/RobloxDebugger.cpp, forceFastcallBail), and sets bit 34 for that
// call: its frames -- the builtin's, or a hook's and the original's under it
// -- are counted with the host's (bit 10) so where the guest overflows does
// not move. They are not the host's for anything else: an error the builtin
// raises is still the guest's.
#pragma once

#include "lobject.h"
#include "lstate.h"

#include <stdint.h>

static_assert(sizeof(void*) == 8, "lua_State::userdata holds the host's counts");

#define CUSTOM_LUAU_HOST_MEMCAT 254

#define CUSTOM_LUAU_HOST_UNCOUNTED (1u << 10)
#define CUSTOM_LUAU_HOST_SELF (1u << 11)
#define CUSTOM_LUAU_HOST_SHIFT 12
#define CUSTOM_LUAU_HOST_ONE (1u << CUSTOM_LUAU_HOST_SHIFT)
#define CUSTOM_LUAU_HOST_MASK (~0u << CUSTOM_LUAU_HOST_SHIFT)

// The host's limits: frames on the whole stack, and nested C calls (the
// counter is an unsigned short; the last 32 are for handling the error).
#define CUSTOM_LUAU_HOST_MAXCALLS 65535
#define CUSTOM_LUAU_HOST_MAXCCALLS (65535 - 32)

// The call-frame array's largest size: the host's frames and the guest's, each
// with its overflow-handling room.
#define CUSTOM_LUAU_MAXCI \
    (CUSTOM_LUAU_HOST_MAXCALLS + (CUSTOM_LUAU_HOST_MAXCALLS >> 3) + LUAI_MAXCALLS + (LUAI_MAXCALLS >> 3) + 64)

#define CUSTOM_LUAU_WORD_HOSTC 0xFFFFull
#define CUSTOM_LUAU_WORD_BASE_SHIFT 16
#define CUSTOM_LUAU_WORD_GUEST_OVERFLOW (1ull << 32)
#define CUSTOM_LUAU_WORD_HOST_OVERFLOW (1ull << 33)
#define CUSTOM_LUAU_WORD_UNCOUNTED (1ull << 34)

// Called for an error a pcall is about to swallow that Luau does not hand to
// debugprotectederror because it was raised where the thread could not yield
// (in a metamethod, say: an Instance's __index). Defined in the ldo.cpp copy;
// set by src/LuauRuntime.cpp.
extern void (*custom_luau_unyieldableerror)(lua_State* L);

// Called when an error ENDS a coroutine: nothing inside it caught the error, so
// the coroutine dies and its resumer gets (false, error) -- an error no
// debugprotectederror ever saw, as no pcall on that thread was there to swallow
// it. Called from resume_finish with the thread's frames still in place and,
// for LUA_ERRRUN, the error value on top of its stack (status says which).
// Defined in the ldo.cpp copy; set by src/LuauRuntime.cpp. (owner, 2026-10-18:
// an event inside a coroutine must not be one the debugger can miss.)
extern void (*custom_luau_threaderror)(lua_State* L, int status);

// The limit checks, in the ldo.cpp copy.
void custom_luau_checkci(lua_State* L, CallInfo* ci);
void custom_luau_checkcstack(lua_State* L, bool host);

// A C function the host made that stands for one of the guest's own -- the
// executor's stealth debug.info, getfenv, error, ...: it calls the function it
// replaced in its own frame, so that frame is the guest's, as the replaced
// function's was. Registered by src/ExecutorEnvironment.cpp.
#define CUSTOM_LUAU_GUESTFACING_MAX 32
extern lua_CFunction custom_luau_guestfacing[CUSTOM_LUAU_GUESTFACING_MAX];
extern int custom_luau_guestfacingcount;

inline void custom_luau_markguestfacing(lua_CFunction f)
{
    for (int i = 0; i < custom_luau_guestfacingcount; ++i)
        if (custom_luau_guestfacing[i] == f)
            return;
    if (custom_luau_guestfacingcount < CUSTOM_LUAU_GUESTFACING_MAX)
        custom_luau_guestfacing[custom_luau_guestfacingcount++] = f;
}

// And the other way: a C function the host runs in a closure that is the
// guest's -- the C hook trampoline, swapped into a hooked C function, which
// calls the hook body; the original the body calls is the guest's frame, as the
// Lua hook trampoline's prototype (the host's) leaves it.
extern lua_CFunction custom_luau_hostfunctions[CUSTOM_LUAU_GUESTFACING_MAX];
extern int custom_luau_hostfunctioncount;

inline void custom_luau_markhostfunction(lua_CFunction f)
{
    for (int i = 0; i < custom_luau_hostfunctioncount; ++i)
        if (custom_luau_hostfunctions[i] == f)
            return;
    if (custom_luau_hostfunctioncount < CUSTOM_LUAU_GUESTFACING_MAX)
        custom_luau_hostfunctions[custom_luau_hostfunctioncount++] = f;
}

inline bool custom_luau_hostclosure(const Closure* cl)
{
    if (!cl->isC)
        return cl->l.p->memcat == CUSTOM_LUAU_HOST_MEMCAT;
    if (cl->memcat != CUSTOM_LUAU_HOST_MEMCAT)
    {
        for (int i = 0; i < custom_luau_hostfunctioncount; ++i)
            if (custom_luau_hostfunctions[i] == cl->c.f)
                return true;
        return false;
    }
    for (int i = 0; i < custom_luau_guestfacingcount; ++i)
        if (custom_luau_guestfacing[i] == cl->c.f)
            return false;
    return true;
}

// The host's frames at or below `ci`. Luau never sets the base frame's flags
// (stack_init leaves them as allocated), so it counts none by definition.
inline unsigned custom_luau_hostframes(const lua_State* L, const CallInfo* ci)
{
    return ci == L->base_ci ? 0u : (ci->flags & CUSTOM_LUAU_HOST_MASK) >> CUSTOM_LUAU_HOST_SHIFT;
}

inline uint64_t custom_luau_word(const lua_State* L)
{
    return reinterpret_cast<uint64_t>(L->userdata);
}

inline void custom_luau_setword(lua_State* L, uint64_t word)
{
    L->userdata = reinterpret_cast<void*>(word);
}

// The host's C calls counted in L->nCcalls.
inline unsigned custom_luau_hostccalls(const lua_State* L)
{
    return unsigned(custom_luau_word(L) & CUSTOM_LUAU_WORD_HOSTC);
}

inline void custom_luau_sethostccalls(lua_State* L, unsigned count)
{
    custom_luau_setword(L, (custom_luau_word(L) & ~CUSTOM_LUAU_WORD_HOSTC) | (count & CUSTOM_LUAU_WORD_HOSTC));
}

inline unsigned custom_luau_basehostccalls(const lua_State* L)
{
    return unsigned((custom_luau_word(L) >> CUSTOM_LUAU_WORD_BASE_SHIFT) & CUSTOM_LUAU_WORD_HOSTC);
}

inline void custom_luau_setbasehostccalls(lua_State* L, unsigned count)
{
    const uint64_t field = CUSTOM_LUAU_WORD_HOSTC << CUSTOM_LUAU_WORD_BASE_SHIFT;
    custom_luau_setword(L, (custom_luau_word(L) & ~field) | ((uint64_t(count) & CUSTOM_LUAU_WORD_HOSTC) << CUSTOM_LUAU_WORD_BASE_SHIFT));
}

// Whether the code running on L is the host's: the running frame, or for a
// library function (a C function the host did not make) the frame that
// called it.
inline bool custom_luau_hostcontext(const lua_State* L)
{
    for (const CallInfo* ci = L->ci; ci > L->base_ci; --ci)
    {
        if (ci->flags & CUSTOM_LUAU_HOST_SELF)
            return true;
        if (!ttisfunction(ci->func) || !clvalue(ci->func)->isC)
            return false;
    }
    return false;
}

// Whether a C call of `func` made now is the host's.
inline bool custom_luau_hostcall(const lua_State* L, const TValue* func)
{
    if (ttisfunction(func) && custom_luau_hostclosure(clvalue(func)))
        return true;
    return custom_luau_hostcontext(L);
}

// A C call: Luau's nCcalls, and the host's count with it.
inline bool custom_luau_ccallenter(lua_State* L, const TValue* func)
{
    const bool host = custom_luau_hostcall(L, func);
    if (host)
        custom_luau_sethostccalls(L, custom_luau_hostccalls(L) + 1);
    if (++L->nCcalls >= LUAI_MAXCCALLS)
        custom_luau_checkcstack(L, host);
    return host;
}

inline void custom_luau_ccallleave(lua_State* L, bool host)
{
    L->nCcalls--;
    if (host)
        custom_luau_sethostccalls(L, custom_luau_hostccalls(L) - 1);
}

// The running frame, pushed as the host's, stands for a call of the guest's:
// the C hook trampoline running a hook the debugger made, whose body and the
// copy of the original it calls are the host's, so the one frame the call cost
// without the hook is this one. Counted as the guest's from here (and checked
// against the guest's limit, as its push would have been) -- or, in a call a
// forced FASTCALL bail made, left out, as the inline call had no frame.
inline void custom_luau_guestframe(lua_State* L)
{
    CallInfo* ci = L->ci;
    if (ci == L->base_ci || !(ci->flags & CUSTOM_LUAU_HOST_SELF))
        return;
    ci->flags &= ~CUSTOM_LUAU_HOST_SELF;
    if (custom_luau_word(L) & CUSTOM_LUAU_WORD_UNCOUNTED)
    {
        ci->flags |= CUSTOM_LUAU_HOST_UNCOUNTED;
        return;
    }
    ci->flags -= CUSTOM_LUAU_HOST_ONE;
    if (LUAU_UNLIKELY(ci - L->base_ci >= LUAI_MAXCALLS))
        custom_luau_checkci(L, ci);
}

// A frame just pushed (its func set): whose it is, and the limit it is under.
// Only a frame past LUAI_MAXCALLS can reach either limit.
inline void custom_luau_enterci(lua_State* L, CallInfo* ci)
{
    const bool host = custom_luau_hostclosure(clvalue(ci->func));
    const bool uncounted = !host && (custom_luau_word(L) & CUSTOM_LUAU_WORD_UNCOUNTED) != 0;
    const unsigned below = ci - 1 == L->base_ci ? 0u : (ci - 1)->flags & CUSTOM_LUAU_HOST_MASK;
    ci->flags = (ci->flags & ~(CUSTOM_LUAU_HOST_MASK | CUSTOM_LUAU_HOST_SELF | CUSTOM_LUAU_HOST_UNCOUNTED)) | below
                | (host ? CUSTOM_LUAU_HOST_SELF : 0u) | (uncounted ? CUSTOM_LUAU_HOST_UNCOUNTED : 0u);
    if (host || uncounted)
        ci->flags += CUSTOM_LUAU_HOST_ONE;
    if (LUAU_UNLIKELY(ci - L->base_ci >= LUAI_MAXCALLS))
        custom_luau_checkci(L, ci);
}

// *** LINE SPOOFING: THE GUEST SEES ITS SOURCE AS ONE LINE. *** (owner,
// 2026-10-13) An obfuscated script is one line, so every line number it can
// read is 1 and a chunk named after its own source ([string "..."], what
// loadstring without a name gives) shows the source's beginning. A formatted
// copy of it would show other lines and a name cut at its first newline. While
// custom_luau_line_spoofing is set (xdebug.line_spoofing; on while a debugger
// is attached), what the GUEST reads is what the one-line script would give:
// every line of a Lua function is 1 -- currentline, linedefined, the
// "chunk:line:" of an error, a traceback -- and a chunk named after its source
// is named after that source with its newlines removed. The host (code running
// in memory category 254: the debugger, its callbacks, the symbolic engine)
// reads the real lines. Patched into the ldebug.cpp copy (auxgetinfo and
// pusherror); the executor's getinfo removes the newlines from `source`.
extern bool custom_luau_line_spoofing;

inline bool custom_luau_spoofing(const lua_State* L)
{
    if (!custom_luau_line_spoofing || L->activememcat == CUSTOM_LUAU_HOST_MEMCAT)
        return false;
    // a debugger scope switches the main thread too: the host reading another
    // thread's frames
    const lua_State* main = L->global->mainthread;
    return !(main && main->activememcat == CUSTOM_LUAU_HOST_MEMCAT);
}

// A line of a Lua function as the guest reads it (-1 and 0, "none", kept).
inline int custom_luau_spoofline(const lua_State* L, int line)
{
    return line > 0 && custom_luau_spoofing(L) ? 1 : line;
}

// luaO_chunkid as the guest reads it: a chunk named after its own source
// ([string "..."]) whose name has a newline is named as if it had none.
inline const char* custom_luau_chunkid(const lua_State* L, char* buf, size_t buflen, const char* source, size_t srclen)
{
    if (*source == '=' || *source == '@' || !custom_luau_spoofing(L))
        return luaO_chunkid(buf, buflen, source, srclen);
    size_t end = 0; // luaO_chunkid's own end: the first NUL
    bool newline = false;
    for (; end < srclen && source[end] != '\0'; ++end)
        newline = newline || source[end] == '\n' || source[end] == '\r';
    if (!newline)
        return luaO_chunkid(buf, buflen, source, srclen);
    // buf = [string "the source, newlines removed"], cut with "..." as
    // luaO_chunkid cuts one line
    const size_t room = buflen - sizeof("[string \"...\"]");
    size_t at = 0;
    const char* open = "[string \"";
    while (*open)
        buf[at++] = *open++;
    size_t kept = 0;
    size_t i = 0;
    for (; i < end && kept < room; ++i)
    {
        if (source[i] == '\n' || source[i] == '\r')
            continue;
        buf[at++] = source[i];
        ++kept;
    }
    bool more = false;
    for (; i < end && !more; ++i)
        more = source[i] != '\n' && source[i] != '\r';
    const char* close = more ? "...\"]" : "\"]";
    while (*close)
        buf[at++] = *close++;
    buf[at] = '\0';
    return buf;
}
