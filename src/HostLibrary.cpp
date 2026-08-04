#include "HostLibrary.hpp"

#include "lua.h"
#include "lualib.h"

#include <chrono>
#include <iostream>
#include <string_view>

namespace
{
int hostVersion(lua_State* state)
{
    lua_pushliteral(state, CUSTOM_LUAU_APP_VERSION);
    return 1;
}

int hostLuauVersion(lua_State* state)
{
    lua_pushliteral(state, CUSTOM_LUAU_SOURCE_VERSION);
    return 1;
}

int hostPlatform(lua_State* state)
{
#if defined(_WIN32)
    lua_pushliteral(state, "windows");
#elif defined(__APPLE__)
    lua_pushliteral(state, "macos");
#elif defined(__linux__)
    lua_pushliteral(state, "linux");
#else
    lua_pushliteral(state, "unknown");
#endif
    return 1;
}

int hostClock(lua_State* state)
{
    using Clock = std::chrono::steady_clock;
    const double seconds = std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
    lua_pushnumber(state, seconds);
    return 1;
}

int hostAdd(lua_State* state)
{
    const double left = luaL_checknumber(state, 1);
    const double right = luaL_checknumber(state, 2);
    lua_pushnumber(state, left + right);
    return 1;
}

int hostLog(lua_State* state)
{
    const int argumentCount = lua_gettop(state);
    std::cout << "[host]";

    for (int index = 1; index <= argumentCount; ++index)
    {
        size_t length = 0;
        const char* text = luaL_tolstring(state, index, &length);
        std::cout << (index == 1 ? " " : "\t") << std::string_view(text, length);
        lua_pop(state, 1); // luaL_tolstring pushes its result.
    }

    std::cout << '\n';
    return 0;
}
} // namespace

namespace HostLibrary
{
void registerLibrary(lua_State* state)
{
    static const luaL_Reg functions[] = {
        {"version", hostVersion},
        {"luauVersion", hostLuauVersion},
        {"platform", hostPlatform},
        {"clock", hostClock},
        {"add", hostAdd},
        {"log", hostLog},
        {nullptr, nullptr},
    };

    luaL_register(state, "host", functions);
    lua_setreadonly(state, -1, true);
    lua_pop(state, 1);
}
} // namespace HostLibrary
