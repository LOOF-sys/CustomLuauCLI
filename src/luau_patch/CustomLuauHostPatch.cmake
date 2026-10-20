# Included by CMakeLists.txt: the private copies of the pinned Luau 0.731
# VM/src/ldo.cpp, lvmexecute.cpp and lvmutils.cpp that leave the host's frames
# out of Luau's call limits (CustomLuauHost.h says how). Each patch point must
# match the pinned source exactly as many times as expected, or configuring
# stops: a changed checkout is never patched half-way.

# Replace `match` with `replacement` in the variable `var`, which must hold
# `match` exactly `count` times.
function(custom_luau_host_patch var file match replacement count)
    set(text "${${var}}")
    set(rest "${text}")
    set(found 0)
    string(LENGTH "${match}" match_length)
    while(TRUE)
        string(FIND "${rest}" "${match}" at)
        if(at EQUAL -1)
            break()
        endif()
        math(EXPR found "${found} + 1")
        math(EXPR next "${at} + ${match_length}")
        string(SUBSTRING "${rest}" ${next} -1 rest)
    endwhile()
    if(NOT found EQUAL count)
        message(FATAL_ERROR
            "The pinned Luau VM/src/${file} changed: a host call-limit patch point matched ${found} times, ${count} expected; "
            "update src/luau_patch/CustomLuauHostPatch.cmake")
    endif()
    string(REPLACE "${match}" "${replacement}" text "${text}")
    set(${var} "${text}" PARENT_SCOPE)
endfunction()

set(_luau_vm_src "${CUSTOM_LUAU_SOURCE_ROOT}/VM/src")

# ------------------------------------------------------------------ ldo.cpp
file(READ "${_luau_vm_src}/ldo.cpp" _ldo)

custom_luau_host_patch(_ldo ldo.cpp [=[#include "lvm.h"
]=] [=[#include "lvm.h"
#include "CustomLuauHost.h" // CustomLuauCLI
]=] 1)

# The call-frame array grows to hold the host's frames and the guest's; the
# limits themselves are custom_luau_checkci's, frame by frame. Up to
# LUAI_MAXCALLS it grows as Luau's does, then by an eighth of it at a time, so a
# guest-only stack sees the array sizes it always did.
custom_luau_host_patch(_ldo ldo.cpp [=[CallInfo* luaD_growCI(lua_State* L)
{
    // allow extra stack space to handle stack overflow in xpcall
    const int hardlimit = LUAI_MAXCALLS + (LUAI_MAXCALLS >> 3);

    if (L->size_ci >= hardlimit)
        luaD_throw(L, LUA_ERRERR); // error while handling stack error

    int request = L->size_ci * 2;
    luaD_reallocCI(L, L->size_ci >= LUAI_MAXCALLS ? hardlimit : request < LUAI_MAXCALLS ? request : LUAI_MAXCALLS);

    if (L->size_ci > LUAI_MAXCALLS)
        luaG_runerror(L, "stack overflow");

    return ++L->ci;
}]=] [=[CallInfo* luaD_growCI(lua_State* L)
{
    // CustomLuauCLI: the limits are custom_luau_checkci's (CustomLuauHost.h)
    if (L->size_ci >= CUSTOM_LUAU_MAXCI)
        luaD_throw(L, LUA_ERRERR);

    int request = L->size_ci < LUAI_MAXCALLS ? L->size_ci * 2 : L->size_ci + (LUAI_MAXCALLS >> 3);
    if (L->size_ci < LUAI_MAXCALLS && request > LUAI_MAXCALLS)
        request = LUAI_MAXCALLS;
    luaD_reallocCI(L, request < CUSTOM_LUAU_MAXCI ? request : CUSTOM_LUAU_MAXCI);

    return ++L->ci;
}]=] 1)

custom_luau_host_patch(_ldo ldo.cpp [=[void luaD_checkCstack(lua_State* L)
{
    // allow extra stack space to handle stack overflow in xpcall
    const int hardlimit = LUAI_MAXCCALLS + (LUAI_MAXCCALLS >> 3);

    if (L->nCcalls == LUAI_MAXCCALLS)
        luaG_runerror(L, "C stack overflow");
    else if (L->nCcalls >= hardlimit)
        luaD_throw(L, LUA_ERRERR); // error while handling stack error
}]=] [=[void luaD_checkCstack(lua_State* L)
{
    // CustomLuauCLI: the limits are custom_luau_checkcstack's (CustomLuauHost.h)
    custom_luau_checkcstack(L, false);
}]=] 1)

# luaD_performcally, luaD_callint and luaD_callny: each C call counted, the
# host's apart.
custom_luau_host_patch(_ldo ldo.cpp [=[    if (++L->nCcalls >= LUAI_MAXCCALLS)
        luaD_checkCstack(L);
]=] [=[    const bool customhost = custom_luau_ccallenter(L, func); // CustomLuauCLI
]=] 3)
custom_luau_host_patch(_ldo ldo.cpp [=[    L->nCcalls--;
]=] [=[    custom_luau_ccallleave(L, customhost); // CustomLuauCLI
]=] 3)

# An overflow handled: the guest's mark goes when its own frames allow, the
# host's when the whole stack does.
custom_luau_host_patch(_ldo ldo.cpp [=[static void restore_stack_limit(lua_State* L)
{
    LUAU_ASSERT(L->stack_last - L->stack == L->stacksize - EXTRA_STACK);
    if (L->size_ci > LUAI_MAXCALLS)]=] [=[static void restore_stack_limit(lua_State* L)
{
    LUAU_ASSERT(L->stack_last - L->stack == L->stacksize - EXTRA_STACK);
    {
        // CustomLuauCLI
        const int customused = cast_int(L->ci - L->base_ci);
        uint64_t customword = custom_luau_word(L);
        if (customused - int(custom_luau_hostframes(L, L->ci)) + 1 < LUAI_MAXCALLS)
            customword &= ~CUSTOM_LUAU_WORD_GUEST_OVERFLOW;
        if (customused + 1 < CUSTOM_LUAU_HOST_MAXCALLS)
            customword &= ~CUSTOM_LUAU_WORD_HOST_OVERFLOW;
        custom_luau_setword(L, customword);
    }
    if (L->size_ci > LUAI_MAXCALLS)]=] 1)

# A continuation's C-call count goes back to the resume base, the host's too.
custom_luau_host_patch(_ldo ldo.cpp [=[            L->nCcalls = L->baseCcalls;
]=] [=[            L->nCcalls = L->baseCcalls;
            custom_luau_sethostccalls(L, custom_luau_basehostccalls(L)); // CustomLuauCLI
]=] 2)

# A resume: the host's C calls come with the resumer's count, as nCcalls does.
custom_luau_host_patch(_ldo ldo.cpp [=[    L->nCcalls = from ? from->nCcalls : 0;
    if (L->nCcalls >= LUAI_MAXCCALLS)
        return resume_error(L, "C stack overflow", nargs);

    L->baseCcalls = ++L->nCcalls;
]=] [=[    L->nCcalls = from ? from->nCcalls : 0;
    // CustomLuauCLI: the resumer's host C calls, and whether this resume is the host's
    const bool customhost = (from && custom_luau_hostcontext(from))
        || (L->ci != L->base_ci ? custom_luau_hostcontext(L)
                                : nargs < L->top - L->base && ttisfunction(L->top - nargs - 1)
                                      && custom_luau_hostclosure(clvalue(L->top - nargs - 1)));
    custom_luau_setword(L, custom_luau_word(L) & (CUSTOM_LUAU_WORD_GUEST_OVERFLOW | CUSTOM_LUAU_WORD_HOST_OVERFLOW));
    custom_luau_sethostccalls(L, from ? custom_luau_hostccalls(from) : 0);
    if (customhost ? L->nCcalls >= CUSTOM_LUAU_HOST_MAXCCALLS
                   : int(L->nCcalls) - int(custom_luau_hostccalls(L)) >= LUAI_MAXCCALLS)
        return resume_error(L, "C stack overflow", nargs);

    if (customhost)
        custom_luau_sethostccalls(L, custom_luau_hostccalls(L) + 1);
    custom_luau_setbasehostccalls(L, custom_luau_hostccalls(L));
    L->baseCcalls = ++L->nCcalls;
]=] 1)

custom_luau_host_patch(_ldo ldo.cpp [=[static int resume_finish(lua_State* L, int status, int oldnCcalls)
{]=] [=[static int resume_finish(lua_State* L, int status, int oldnCcalls, unsigned customprehost)
{
    const unsigned customoldhost = custom_luau_basehostccalls(L); // CustomLuauCLI: as resume_start left it]=] 1)
custom_luau_host_patch(_ldo ldo.cpp [=[        if (lua_isyieldable(L) != 0 && L->global->cb.debugprotectederror)
        {
            L->global->cb.debugprotectederror(L);

            // debug hook is only allowed to break
            if (L->status == LUA_BREAK)
            {
                status = LUA_OK;
                break;
            }
        }
]=] [=[        // CustomLuauCLI: the handler's frame by its place in the call-frame
        // array, not its address. The debugger's error monitor runs a callback
        // on this thread here, and a callback that grows the array moves it:
        // `ch` pointed into the freed one, resume_handle made it the thread's
        // running frame, and the next walk of that thread's frames crashed (D7).
        const ptrdiff_t customhandler = saveci(L, ch);
        if (lua_isyieldable(L) != 0 && L->global->cb.debugprotectederror)
        {
            L->global->cb.debugprotectederror(L);

            // debug hook is only allowed to break
            if (L->status == LUA_BREAK)
            {
                status = LUA_OK;
                break;
            }
        }
        else if (lua_isyieldable(L) == 0 && custom_luau_unyieldableerror) // CustomLuauCLI
        {
            custom_luau_unyieldableerror(L);
        }
        ch = restoreci(L, customhandler);
]=] 1)
# An error that ENDS the coroutine -- no handler inside it -- is handed to the
# debugger too, frames still in place (CustomLuauHost.h custom_luau_threaderror).
custom_luau_host_patch(_ldo ldo.cpp [=[    // C call count base was set to an incremented value of C call count in resume, so we decrement here
]=] [=[    // CustomLuauCLI: the coroutine ends in this error; nothing inside it caught it
    if (status != LUA_OK && custom_luau_threaderror)
        custom_luau_threaderror(L, status);

    // C call count base was set to an incremented value of C call count in resume, so we decrement here
]=] 1)
custom_luau_host_patch(_ldo ldo.cpp [=[            // restore the baseline we established in resume_start
            L->nCcalls = oldnCcalls;
            L->baseCcalls = L->nCcalls;
]=] [=[            // restore the baseline we established in resume_start
            L->nCcalls = oldnCcalls;
            L->baseCcalls = L->nCcalls;
            custom_luau_sethostccalls(L, customoldhost); // CustomLuauCLI
]=] 1)
custom_luau_host_patch(_ldo ldo.cpp [=[    L->nCcalls = oldnCcalls - 1;

    // make execution context non-yieldable as we are leaving the resume
    L->baseCcalls = L->nCcalls;
]=] [=[    L->nCcalls = oldnCcalls - 1;

    // make execution context non-yieldable as we are leaving the resume
    L->baseCcalls = L->nCcalls;
    custom_luau_sethostccalls(L, customprehost); // CustomLuauCLI
    custom_luau_setbasehostccalls(L, customprehost);
]=] 1)
custom_luau_host_patch(_ldo ldo.cpp [=[int lua_resume(lua_State* L, lua_State* from, int nargs)
{
    if (int starterror = resume_start(L, from, nargs))]=] [=[int lua_resume(lua_State* L, lua_State* from, int nargs)
{
    const unsigned customprehost = from ? custom_luau_hostccalls(from) : 0; // CustomLuauCLI
    if (int starterror = resume_start(L, from, nargs))]=] 1)
custom_luau_host_patch(_ldo ldo.cpp [=[int lua_resumeerror(lua_State* L, lua_State* from)
{
    if (int starterror = resume_start(L, from, 1))]=] [=[int lua_resumeerror(lua_State* L, lua_State* from)
{
    const unsigned customprehost = from ? custom_luau_hostccalls(from) : 0; // CustomLuauCLI
    if (int starterror = resume_start(L, from, 1))]=] 1)
custom_luau_host_patch(_ldo ldo.cpp [=[    return resume_finish(L, status, oldnCcalls);
]=] [=[    return resume_finish(L, status, oldnCcalls, customprehost);
]=] 2)

# A pcall: the host's C calls restored with nCcalls, and an error raised where
# the thread could not yield handed to the debugger all the same.
custom_luau_host_patch(_ldo ldo.cpp [=[    unsigned short oldnCcalls = L->nCcalls;
    unsigned short oldbaseCcalls = L->baseCcalls;
]=] [=[    unsigned short oldnCcalls = L->nCcalls;
    unsigned short oldbaseCcalls = L->baseCcalls;
    const uint64_t customoldword = custom_luau_word(L); // CustomLuauCLI
]=] 1)
custom_luau_host_patch(_ldo ldo.cpp [=[        L->nCcalls = oldnCcalls;
        L->baseCcalls = oldbaseCcalls;

        // an error occurred, check if we have a protected error callback
        if (yieldable && L->global->cb.debugprotectederror)
        {
            L->global->cb.debugprotectederror(L);

            // debug hook is only allowed to break
            if (L->status == LUA_BREAK)
                return 0;
        }
]=] [=[        L->nCcalls = oldnCcalls;
        L->baseCcalls = oldbaseCcalls;
        // CustomLuauCLI: the host's C calls as they were; the overflow marks as they are now
        custom_luau_setword(L, (custom_luau_word(L) & (CUSTOM_LUAU_WORD_GUEST_OVERFLOW | CUSTOM_LUAU_WORD_HOST_OVERFLOW))
                                   | (customoldword & ~(CUSTOM_LUAU_WORD_GUEST_OVERFLOW | CUSTOM_LUAU_WORD_HOST_OVERFLOW)));

        // an error occurred, check if we have a protected error callback
        if (yieldable && L->global->cb.debugprotectederror)
        {
            L->global->cb.debugprotectederror(L);

            // debug hook is only allowed to break
            if (L->status == LUA_BREAK)
                return 0;
        }
        else if (!yieldable && custom_luau_unyieldableerror) // CustomLuauCLI
        {
            custom_luau_unyieldableerror(L);
        }
]=] 1)

string(APPEND _ldo [=[

// CustomLuauCLI: the host's frames left out of Luau's call limits
// (src/luau_patch/CustomLuauHost.h).
void (*custom_luau_unyieldableerror)(lua_State* L) = nullptr;
void (*custom_luau_threaderror)(lua_State* L, int status) = nullptr;
lua_CFunction custom_luau_guestfacing[CUSTOM_LUAU_GUESTFACING_MAX] = {};
int custom_luau_guestfacingcount = 0;
lua_CFunction custom_luau_hostfunctions[CUSTOM_LUAU_GUESTFACING_MAX] = {};
int custom_luau_hostfunctioncount = 0;
bool custom_luau_line_spoofing = false;

// Whether L is handling an overflow `mark` stands for: marked, and the
// call-frame array still past the limit it was for.
static bool custom_luau_handling(const lua_State* L, uint64_t mark, int limit)
{
    return (custom_luau_word(L) & mark) != 0 && L->size_ci > limit;
}

// A frame pushed past LUAI_MAXCALLS. The guest's is under Luau's limit on the
// guest's frames alone; the host's under the host's limit on the whole stack.
// An overflow is raised as Luau raises it: before the frame is pushed, so it is
// given back first.
void custom_luau_checkci(lua_State* L, CallInfo* ci)
{
    const int index = cast_int(ci - L->base_ci);
    // a frame left out of the guest's count is under the host's limit
    const bool host = (ci->flags & (CUSTOM_LUAU_HOST_SELF | CUSTOM_LUAU_HOST_UNCOUNTED)) != 0;
    const int used = host ? index : index - int(custom_luau_hostframes(L, ci));
    const int limit = host ? CUSTOM_LUAU_HOST_MAXCALLS : LUAI_MAXCALLS;
    const uint64_t mark = host ? CUSTOM_LUAU_WORD_HOST_OVERFLOW : CUSTOM_LUAU_WORD_GUEST_OVERFLOW;
    if (!custom_luau_handling(L, mark, limit))
    {
        if (used < limit)
            return;
        custom_luau_setword(L, custom_luau_word(L) | mark);
        L->ci = ci - 1;
        luaG_runerror(L, "stack overflow");
    }
    if (used >= limit + (limit >> 3))
    {
        L->ci = ci - 1;
        luaD_throw(L, LUA_ERRERR); // error while handling stack error
    }
}

// A C call past LUAI_MAXCCALLS on the counter. The guest's is under Luau's
// limit on the guest's C calls alone; the host's under the host's limit on all
// of them.
void custom_luau_checkcstack(lua_State* L, bool host)
{
    if (L->nCcalls >= 65535)
        luaD_throw(L, LUA_ERRERR); // the counter's own maximum
    if (host)
    {
        if (L->nCcalls == CUSTOM_LUAU_HOST_MAXCCALLS)
            luaG_runerror(L, "C stack overflow");
        return;
    }
    const int guest = int(L->nCcalls) - int(custom_luau_hostccalls(L));
    if (guest == LUAI_MAXCCALLS)
        luaG_runerror(L, "C stack overflow");
    else if (guest >= LUAI_MAXCCALLS + (LUAI_MAXCCALLS >> 3))
        luaD_throw(L, LUA_ERRERR); // error while handling stack error
}
]=])
file(WRITE "${_generated_luau_vm_dir}/ldo.cpp" "${_ldo}")

# ----------------------------------------------------------- lvmexecute.cpp
file(READ "${_luau_vm_src}/lvmexecute.cpp" _lvmexecute)
custom_luau_host_patch(_lvmexecute lvmexecute.cpp [=[#include "ldo.h"
]=] [=[#include "ldo.h"
#include "CustomLuauHost.h" // CustomLuauCLI
]=] 1)
# every frame pushed: luau_setupcci, CALL, the feedback CALL, luau_precall
custom_luau_host_patch(_lvmexecute lvmexecute.cpp [=[ci->flags = 0;
]=] [=[ci->flags = 0;
    custom_luau_enterci(L, ci); // CustomLuauCLI
]=] 4)
custom_luau_host_patch(_lvmexecute lvmexecute.cpp [=[ci->flags = LUA_CALLINFO_NATIVE;
]=] [=[ci->flags = (ci->flags & (CUSTOM_LUAU_HOST_MASK | CUSTOM_LUAU_HOST_SELF | CUSTOM_LUAU_HOST_UNCOUNTED)) | LUA_CALLINFO_NATIVE; // CustomLuauCLI
]=] 2)
# The userdata index/newindex fast paths (GETUDATAKS/SETUDATAKS) keep Luau's
# own count: they run only for a userdata type an embedder registered direct
# access for (lua_setuserdatadirectaccess), which this program never does --
# and patching them, unreached, made MSVC's build of luau_execute lose errors
# raised elsewhere in it (a pcall'd Lua error came back as garbage).
file(WRITE "${_generated_luau_vm_dir}/lvmexecute.cpp" "${_lvmexecute}")

# ------------------------------------------------------------- lvmutils.cpp
file(READ "${_luau_vm_src}/lvmutils.cpp" _lvmutils)
custom_luau_host_patch(_lvmutils lvmutils.cpp [=[#include "ldo.h"
]=] [=[#include "ldo.h"
#include "CustomLuauHost.h" // CustomLuauCLI
]=] 1)
# luaV_callTM: a C metamethod
custom_luau_host_patch(_lvmutils lvmutils.cpp [=[    ++L->nCcalls;

    if (L->nCcalls >= LUAI_MAXCCALLS)
        luaD_checkCstack(L);
]=] [=[    const bool customhost = custom_luau_ccallenter(L, L->top - nparams - 1); // CustomLuauCLI
]=] 1)
custom_luau_host_patch(_lvmutils lvmutils.cpp [=[    --L->nCcalls;
]=] [=[    custom_luau_ccallleave(L, customhost); // CustomLuauCLI
]=] 1)
custom_luau_host_patch(_lvmutils lvmutils.cpp [=[    ci->flags = 0;
]=] [=[    ci->flags = 0;
    custom_luau_enterci(L, ci); // CustomLuauCLI
]=] 1)
file(WRITE "${_generated_luau_vm_dir}/lvmutils.cpp" "${_lvmutils}")

# --------------------------------------------------------------- ldebug.cpp
# Line spoofing (CustomLuauHost.h): what the guest reads of its lines and of a
# chunk named after its source -- lua_getinfo's "s" and "l" (debug.info,
# debug.traceback, error's and luaL_where's "chunk:line:") and the prefix of a
# runtime error.
file(READ "${_luau_vm_src}/ldebug.cpp" _ldebug)
custom_luau_host_patch(_ldebug ldebug.cpp [=[#include "lvm.h"
]=] [=[#include "lvm.h"
#include "CustomLuauHost.h" // CustomLuauCLI
]=] 1)
custom_luau_host_patch(_ldebug ldebug.cpp [=[                ar->linedefined = (FFlag::LuauCIProto && ci != nullptr ? ci->p : f->l.p)->linedefined;
                ar->short_src = luaO_chunkid(ar->ssbuf, sizeof(ar->ssbuf), getstr(source), source->len);
]=] [=[                ar->linedefined = custom_luau_spoofline(L, (FFlag::LuauCIProto && ci != nullptr ? ci->p : f->l.p)->linedefined); // CustomLuauCLI
                ar->short_src = custom_luau_chunkid(L, ar->ssbuf, sizeof(ar->ssbuf), getstr(source), source->len); // CustomLuauCLI
]=] 1)
custom_luau_host_patch(_ldebug ldebug.cpp [=[                ar->currentline = isLua(ci) ? currentline(L, ci) : -1;
]=] [=[                ar->currentline = isLua(ci) ? custom_luau_spoofline(L, currentline(L, ci)) : -1; // CustomLuauCLI
]=] 1)
custom_luau_host_patch(_ldebug ldebug.cpp [=[                ar->currentline = f->isC ? -1 : f->l.p->linedefined;
]=] [=[                ar->currentline = f->isC ? -1 : custom_luau_spoofline(L, f->l.p->linedefined); // CustomLuauCLI
]=] 1)
custom_luau_host_patch(_ldebug ldebug.cpp [=[        const char* chunkid = luaO_chunkid(chunkbuf, sizeof(chunkbuf), getstr(source), source->len);
        int line = currentline(L, ci);
]=] [=[        const char* chunkid = custom_luau_chunkid(L, chunkbuf, sizeof(chunkbuf), getstr(source), source->len); // CustomLuauCLI
        int line = custom_luau_spoofline(L, currentline(L, ci)); // CustomLuauCLI
]=] 1)
file(WRITE "${_generated_luau_vm_dir}/ldebug.cpp" "${_ldebug}")
