#pragma once

#include <string>
#include <vector>

// Everything Luau::CompileOptions exposes, in a form the CLI can carry from
// argv down to every compile site. The defaults are Luau's own defaults, which
// are also what Roblox ships to clients: -O1 -g1.
struct CompileSettings
{
    // 0 no optimization, 1 baseline (keeps the bytecode debuggable), 2 adds
    // inlining and other transforms that make source correlation lossy.
    //
    // *** 2, BECAUSE ROBLOX COMPILES SCRIPTS AT -O2. *** This defaulted to 1,
    // and the difference is directly observable to a guest that walks its own
    // call stack: at -O1 a trivially-inlinable function keeps a frame that does
    // not exist on Roblox.
    //
    //                  host -O1          host -O2 and Roblox
    //     level(3)     lvl2 (line 100)   the chunk (line 1)
    //     level(4)     lvl1 (line 101)   nil
    //
    // Measured on a client and reproduced here: -O2 matches at every level.
    // --executor raises the DEBUG level to 2 (see CommandLine.cpp) but no
    // longer lowers optimisation: matching Roblox takes priority over the
    // introspection fidelity -O0 used to give it. Pass -O0 explicitly when a
    // run needs to read locals the optimiser folded away.
    int optimizationLevel = 2;
    // 0 none, 1 line info and function names, 2 adds local and upvalue names.
    int debugLevel = 1;
    // Type information for the native backend. 1 emits it for every module.
    int typeInfoLevel = 1;
    // 0 none, 1 statement coverage, 2 statement and expression coverage.
    int coverageLevel = 0;

    // A second vector constructor the compiler is allowed to constant-fold, on
    // top of the built-in vector.create. Roblox registers Vector3/new here
    // because Vector3 *is* its native vector type. It is not ours -- see
    // docs/COMPILATION.md before turning this on.
    std::string vectorLib;
    std::string vectorCtor;
    std::string vectorType;
    // 0 float components, 1 double components.
    int vectorPrecision = 0;

    // Globals that may be reassigned at runtime. Naming one here disables the
    // import optimization for fields read through it, so the lookup goes
    // through the live global rather than a baked import constant.
    std::vector<std::string> mutableGlobals;
    // Userdata type names to record in the emitted type information.
    std::vector<std::string> userdataTypes;
    // Library functions that must be called normally instead of lowered to a
    // fastcall. Entries are "name" or "lib.name".
    std::vector<std::string> disabledBuiltins;

    // Set when the level came from argv, so mode defaults do not overwrite a
    // level the user asked for.
    bool optimizationLevelExplicit = false;
    bool debugLevelExplicit = false;
};

