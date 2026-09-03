// *** THE OUTGOING IDENTITY HEADERS, WHICH NOTHING ELSE CAN SEE. ***
//
// `Roblox-Game-Id` and `Roblox-Session-Id` used to be a hardcoded constant --
// 21cbaa61-f20b-4738-9c8a-4c76349bed12 -- shipped identically by every copy of
// this binary. That is a perfect fingerprint: one string identifies the tool
// across every user and every run.
//
// It is now generated once per process. That fix has FOUR properties, and
// breaking any one of them is a LOUDER tell than the constant ever was:
//
//   1. valid v4 shape       a guid that is structurally wrong stands out from
//                           the real client's, which is a well-formed v4
//   2. stable within a run   two requests from one session disagreeing on the
//                           game id is behaviour no real client exhibits
//   3. the session id embeds EXACTLY the game id -- they must come from one
//                           generation, not two. Two independent draws would
//                           disagree INSIDE A SINGLE REQUEST, where both
//                           headers travel together and are trivially compared
//   4. it varies per run     the whole point; without this it is still a
//                           constant, just a prettier one
//
// *** NONE OF THIS IS OBSERVABLE FROM LUA. *** The synthetic `request` used
// without --online returns only {"user-agent":...,"offline":true}; the identity
// headers exist solely on a real outgoing request. So no .luau fixture, no
// sample, and no reverse audit can reach these -- a C++ test is the only
// instrument that can, which is exactly why the surface had none.
//
// Property 4 needs two processes and lives in executor_identity_runtime.cmake,
// which runs this binary twice with --print and compares. Run with --print,
// this prints the game id alone and nothing else.
#include "HttpClient.hpp"

#include <cstring>
#include <iostream>
#include <string>

namespace
{
int gFailures = 0;

void check(bool condition, const char* what, const std::string& context)
{
    if (condition)
        return;
    std::cerr << "FAIL: " << what << "\n  value: " << context << '\n';
    ++gFailures;
}

bool isLowerHex(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

// 8-4-4-4-12 with the version nibble pinned to '4' and the variant nibble to
// one of 8/9/a/b. The retired constant satisfied both, so emitting a guid
// WITHOUT them would be a new tell rather than the removal of one.
void checkV4Shape(const std::string& id)
{
    check(id.size() == 36, "guid is not 36 characters", id);
    if (id.size() != 36)
        return;

    for (std::size_t i = 0; i < id.size(); ++i)
    {
        const bool dashHere = (i == 8 || i == 13 || i == 18 || i == 23);
        if (dashHere)
        {
            check(id[i] == '-', "missing dash in the 8-4-4-4-12 layout", id);
            continue;
        }
        check(id[i] != '-', "dash outside the 8-4-4-4-12 layout", id);
        check(isLowerHex(id[i]), "non lowercase-hex character in the guid", id);
    }

    check(id[14] == '4', "version nibble is not '4' (not a v4 guid)", id);
    const char variant = id[19];
    check(variant == '8' || variant == '9' || variant == 'a' || variant == 'b',
        "variant nibble is not one of 8/9/a/b", id);
}
} // namespace

int main(int argc, char** argv)
{
    const std::string& id = http::executorGameId();

    // The cross-run half of the test drives this; see the .cmake beside it.
    if (argc > 1 && std::strcmp(argv[1], "--print") == 0)
    {
        std::cout << id << '\n';
        return 0;
    }

    checkV4Shape(id);

    // Stable within the process: a second call must not draw a new one.
    check(http::executorGameId() == id, "game id changed between two calls in one run", id);

    // The retired constant, by value. If this ever comes back it is a
    // fingerprint again no matter how it got there.
    check(id != "21cbaa61-f20b-4738-9c8a-4c76349bed12",
        "the hardcoded game id is back", id);

    // Degenerate output from a broken generator still passes a shape check.
    check(id != "00000000-0000-4000-8000-000000000000",
        "guid is all zeroes -- the generator produced nothing", id);

    // *** THE ONE THAT MATTERS MOST. *** Both headers go out together on the
    // same request, so they are compared for free by anyone looking. They must
    // be one generation, not two.
    const std::string session = http::executorSessionId();
    const std::string expected = std::string("{\"GameId\":\"") + id + "\"}";
    check(session == expected,
        "session id does not embed exactly the game id", session + "  vs  " + expected);

    if (gFailures != 0)
    {
        std::cerr << gFailures << " executor identity check(s) failed\n";
        return 1;
    }

    std::cout << "executor identity: v4 shape, stable per run, session embeds the game id\n";
    return 0;
}
