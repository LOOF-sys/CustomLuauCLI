cmake_minimum_required(VERSION 3.25)

project(CustomLuauCLI VERSION 1.10.0 LANGUAGES C CXX)

include(FetchContent)
include(CTest)

set(LUAU_SOURCE_DIR "" CACHE PATH "Path to a local editable Luau source checkout")
set(LUAU_GIT_TAG "0.731" CACHE STRING "Luau tag or commit used when downloading Luau")
option(CUSTOM_LUAU_FETCH "Download Luau with FetchContent when no local checkout is provided" ON)
option(CUSTOM_LUAU_DEFAULT_SANDBOX "Enable Luau sandboxing by default" ON)
option(CUSTOM_LUAU_STATIC_CRT "Use the static MSVC runtime (/MT and /MTd)" OFF)
option(CUSTOM_LUAU_BUILD_TESTS "Build CustomLuauCLI regression tests" ON)
set(CUSTOM_LUAU_MAX_BYTECODE_GRAPH_BLOCKS "262144" CACHE STRING
    "Maximum CFG blocks accepted while lifting one Luau function into bytecode graph IR")

if(NOT CUSTOM_LUAU_MAX_BYTECODE_GRAPH_BLOCKS MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "CUSTOM_LUAU_MAX_BYTECODE_GRAPH_BLOCKS must be a positive integer")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

if(MSVC)
    add_compile_options(/permissive- /Zc:__cplusplus)
endif()

if(CUSTOM_LUAU_STATIC_CRT)
    set(LUAU_STATIC_CRT ON CACHE BOOL "" FORCE)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
    set(LUAU_STATIC_CRT OFF CACHE BOOL "" FORCE)
endif()

# We embed Luau as a library; its standalone applications/tests are unnecessary.
set(LUAU_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_WEB OFF CACHE BOOL "" FORCE)
set(LUAU_WERROR OFF CACHE BOOL "" FORCE)

set(_local_luau "")
if(LUAU_SOURCE_DIR)
    cmake_path(ABSOLUTE_PATH LUAU_SOURCE_DIR NORMALIZE OUTPUT_VARIABLE _local_luau)
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/luau/CMakeLists.txt")
    set(_local_luau "${CMAKE_CURRENT_SOURCE_DIR}/third_party/luau")
endif()

set(CUSTOM_LUAU_SOURCE_ROOT "")
if(_local_luau)
    message(STATUS "Using local Luau source: ${_local_luau}")
    set(CUSTOM_LUAU_SOURCE_ROOT "${_local_luau}")
    add_subdirectory("${_local_luau}" "${CMAKE_BINARY_DIR}/_deps/luau-build" EXCLUDE_FROM_ALL)
elseif(CUSTOM_LUAU_FETCH)
    message(STATUS "Downloading Luau source at ${LUAU_GIT_TAG}")
    FetchContent_Declare(
        luau
        GIT_REPOSITORY https://github.com/luau-lang/luau.git
        GIT_TAG "${LUAU_GIT_TAG}"
        GIT_SHALLOW TRUE
        GIT_PROGRESS TRUE
    )
    FetchContent_MakeAvailable(luau)
    set(CUSTOM_LUAU_SOURCE_ROOT "${luau_SOURCE_DIR}")
else()
    message(FATAL_ERROR
        "Luau source was not found. Set LUAU_SOURCE_DIR, place it in third_party/luau, "
        "or configure with CUSTOM_LUAU_FETCH=ON.")
endif()

# Content-Encoding support for --online. The request advertises deflate, gzip
# and zstd because the real client's does, so all three have to be decodable --
# advertising an encoding with no decoder means the first server that honours
# it hands back a body of binary noise.
FetchContent_Declare(
    zlib
    GIT_REPOSITORY https://github.com/madler/zlib.git
    GIT_TAG v1.3.1
    GIT_SHALLOW TRUE
)
set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(zlib)

FetchContent_Declare(
    zstd
    GIT_REPOSITORY https://github.com/facebook/zstd.git
    GIT_TAG v1.5.6
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR build/cmake
)
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)
set(ZSTD_MULTITHREAD_SUPPORT OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(zstd)

# Luau 0.731 intentionally refuses to build graph IR for functions with more
# than 1,000 CFG blocks.  That defensive ceiling is far below the control-flow
# size produced by real VM-obfuscated scripts.  Build a private, generated copy
# of the graph importer with a configurable ceiling; do not modify a fetched or
# user-supplied Luau checkout in place.
set(_luau_bytecode_graph_cpp
    "${CUSTOM_LUAU_SOURCE_ROOT}/Bytecode/src/BytecodeGraph.cpp")
set(_luau_bytecode_graph_parser
    "${CUSTOM_LUAU_SOURCE_ROOT}/Bytecode/src/BytecodeGraphParser.h")
set(_luau_bytecode_sccp_cpp
    "${CUSTOM_LUAU_SOURCE_ROOT}/Bytecode/src/Sccp.cpp")
set(_luau_bytecode_sccp_header
    "${CUSTOM_LUAU_SOURCE_ROOT}/Bytecode/include/Luau/Sccp.h")
if(NOT EXISTS "${_luau_bytecode_graph_cpp}" OR
   NOT EXISTS "${_luau_bytecode_graph_parser}" OR
   NOT EXISTS "${_luau_bytecode_sccp_cpp}" OR
   NOT EXISTS "${_luau_bytecode_sccp_header}")
    message(FATAL_ERROR "The pinned Luau bytecode graph importer sources are missing")
endif()

set(_generated_luau_bytecode_dir
    "${CMAKE_CURRENT_BINARY_DIR}/generated/luau-bytecode")
file(MAKE_DIRECTORY "${_generated_luau_bytecode_dir}")
file(MAKE_DIRECTORY "${_generated_luau_bytecode_dir}/Luau")
file(READ "${_luau_bytecode_graph_cpp}" _luau_bytecode_graph_source)

# The pinned graph serializer stores BytecodeBuilder's remapped constant ids in
# uint16_t even though LOADKX/auxiliary operands and the bytecode container can
# address larger function constant tables.  VM reconstruction routinely
# creates more than 65,535 constants in one function; truncation silently makes
# GETGLOBAL/LOADKX/etc. reference unrelated constants after the LLVM round
# trip.  Keep the private generated copy ABI-neutral while widening only this
# internal remap table.
set(_luau_narrow_constant_remap "std::vector<uint16_t>")
string(FIND "${_luau_bytecode_graph_source}"
    "${_luau_narrow_constant_remap}" _luau_constant_remap_offset)
if(_luau_constant_remap_offset EQUAL -1)
    message(FATAL_ERROR
        "The pinned Luau graph constant-remap type changed; update the private graph serializer patch")
endif()
string(REPLACE
    "${_luau_narrow_constant_remap}"
    "std::vector<uint32_t>"
    _luau_bytecode_graph_source
    "${_luau_bytecode_graph_source}"
)
file(WRITE
    "${_generated_luau_bytecode_dir}/BytecodeGraph.cpp"
    "${_luau_bytecode_graph_source}"
)
file(READ "${_luau_bytecode_sccp_cpp}" _luau_sccp_source)
set(_luau_broken_boolean_sccp
    "std::optional<bool> eq = impl->eq(valConst.vmConst.value(), cmpImmOp);")
set(_luau_fixed_boolean_sccp
    "std::optional<bool> eq = valConst.immConst.value().valueBoolean == !impl->falsey(cmpImmOp);")
string(FIND "${_luau_sccp_source}" "${_luau_broken_boolean_sccp}"
    _luau_boolean_sccp_offset)
if(_luau_boolean_sccp_offset EQUAL -1)
    message(FATAL_ERROR
        "The pinned Luau boolean SCCP expression changed; update the private SCCP patch")
endif()
# Only the first occurrence is the invalid ImmConstant branch; the following
# VmConstant branch legitimately reads vmConst.
string(FIND "${_luau_sccp_source}" "${_luau_broken_boolean_sccp}"
    _luau_second_boolean_sccp_offset
    REVERSE)
if(_luau_boolean_sccp_offset EQUAL _luau_second_boolean_sccp_offset)
    message(FATAL_ERROR "The pinned Luau boolean SCCP pattern is incomplete")
endif()
string(SUBSTRING "${_luau_sccp_source}" 0 ${_luau_boolean_sccp_offset}
    _luau_sccp_prefix)
string(LENGTH "${_luau_broken_boolean_sccp}" _luau_broken_sccp_length)
math(EXPR _luau_sccp_suffix_offset
    "${_luau_boolean_sccp_offset} + ${_luau_broken_sccp_length}")
string(SUBSTRING "${_luau_sccp_source}" ${_luau_sccp_suffix_offset} -1
    _luau_sccp_suffix)
set(_luau_sccp_source
    "${_luau_sccp_prefix}${_luau_fixed_boolean_sccp}${_luau_sccp_suffix}")
file(WRITE
    "${_generated_luau_bytecode_dir}/Sccp.cpp"
    "${_luau_sccp_source}"
)
file(READ "${_luau_bytecode_sccp_header}" _luau_sccp_header_source)
set(_luau_broken_rk_fallthrough
    "                    }\n                }\n                else\n                {\n                    continue;\n                }\n\n                BcOp prevConstOperand")
set(_luau_fixed_rk_fallthrough
    "                    }\n                    else\n                    {\n                        continue;\n                    }\n                }\n                else\n                {\n                    continue;\n                }\n\n                BcOp prevConstOperand")
string(FIND "${_luau_sccp_header_source}" "${_luau_broken_rk_fallthrough}"
    _luau_rk_fallthrough_offset)
if(_luau_rk_fallthrough_offset EQUAL -1)
    message(FATAL_ERROR
        "The pinned Luau SCCP RK fallthrough changed; update the private SCCP patch")
endif()
string(REPLACE
    "${_luau_broken_rk_fallthrough}"
    "${_luau_fixed_rk_fallthrough}"
    _luau_sccp_header_source
    "${_luau_sccp_header_source}"
)
file(WRITE
    "${_generated_luau_bytecode_dir}/Luau/Sccp.h"
    "${_luau_sccp_header_source}"
)
file(READ "${_luau_bytecode_graph_parser}" _luau_graph_parser_source)


# Autonomous slicing deliberately replaces filtered producers with NOPs while
# preserving downstream observable operations.  Luau's SSA importer can leave
# one of its incomplete-phi cache entries referring to a producer arena entry
# that was never materialized for that filtered CFG.  Release builds then
# index the empty arena (the upstream guard is assertion-only).  A missing
# producer at a register read has a precise conservative representation in the
# graph IR: the raw VM register at that point.
set(_luau_unsafe_vm_register_input
"        std::optional<BcOp> source = readVariable(currentBlock, reg);
        if (!source && isUnreachable(currentBlock))
        {
            func.addUse(inst, BcOp{BcOpKind::VmReg, reg});
            return;
        }
        LUAU_ASSERT(source);
        func.addUse(inst, *source);")
set(_luau_safe_vm_register_input
"        std::optional<BcOp> source = readVariable(currentBlock, reg);
        const bool validSource = source &&
            ((source->kind == BcOpKind::Inst && source->index < func.instructions.size()) ||
             (source->kind == BcOpKind::Phi && source->index < func.phis.size()) ||
             (source->kind == BcOpKind::Proj && source->index < func.projections.size()) ||
             source->kind == BcOpKind::VmReg);
        if (!validSource)
        {
            func.addUse(inst, BcOp{BcOpKind::VmReg, reg});
            return;
        }
        func.addUse(inst, *source);")
string(FIND "${_luau_graph_parser_source}"
    "${_luau_unsafe_vm_register_input}" _luau_vm_register_input_offset)
if(_luau_vm_register_input_offset EQUAL -1)
    message(FATAL_ERROR
        "The pinned Luau VM-register input logic changed; update the private graph importer patch")
endif()
string(REPLACE
    "${_luau_unsafe_vm_register_input}"
    "${_luau_safe_vm_register_input}"
    _luau_graph_parser_source
    "${_luau_graph_parser_source}"
)

# A filtered variable-arity producer can also leave the block's MULTRET marker
# below the register requested by a surviving CALL/RETURN/SETLIST.  The pinned
# importer subtracts the two unsigned byte registers before its assertion-only
# checks, turning that stale state into a near-SIZE_MAX vector reservation.
# Treat an absent, stale, or incompatible MULTRET source as the raw VM register
# at the consumer, just like the conservative scalar-register fallback above.
set(_luau_unsafe_multireturn_input
"        // We assume it called only for search of var return calls.
        LUAU_ASSERT(block.index < producers.size());
        BlockProducers& blockProducers = producers.at(block.index);
        // So we need to find all producers from reg to blockProducers.multiReturnStart.
        LUAU_ASSERT(blockProducers.multiReturn.kind == BcOpKind::Inst);
        std::vector<BcOp> res;
        res.reserve(blockProducers.multiReturnStart - reg + 1);
        for (; reg < blockProducers.multiReturnStart; reg++)
        {
            auto staticRegOp = readVariable(block, reg);
            LUAU_ASSERT(staticRegOp);
            res.push_back(*staticRegOp);
        }
        res.push_back(blockProducers.multiReturn);")
set(_luau_safe_multireturn_input
"        LUAU_ASSERT(block.index < producers.size());
        BlockProducers& blockProducers = producers.at(block.index);
        std::vector<BcOp> res;
        const bool validMultiReturn =
            blockProducers.multiReturn.kind == BcOpKind::Inst &&
            blockProducers.multiReturn.index < func.instructions.size() &&
            blockProducers.multiReturnStart != Reg(0xFF) &&
            blockProducers.multiReturnStart >= reg;
        if (!validMultiReturn)
        {
            res.push_back(BcOp{BcOpKind::VmReg, reg});
            blockProducers.multiReturn = BcOp{};
            blockProducers.multiReturnStart = Reg(0xFF);
            return res;
        }
        res.reserve(size_t(blockProducers.multiReturnStart - reg) + 1);
        for (; reg < blockProducers.multiReturnStart; reg++)
        {
            std::optional<BcOp> source = readVariable(block, reg);
            const bool validSource = source &&
                ((source->kind == BcOpKind::Inst && source->index < func.instructions.size()) ||
                 (source->kind == BcOpKind::Phi && source->index < func.phis.size()) ||
                 (source->kind == BcOpKind::Proj && source->index < func.projections.size()) ||
                 source->kind == BcOpKind::VmReg);
            res.push_back(validSource ? *source : BcOp{BcOpKind::VmReg, reg});
        }
        res.push_back(blockProducers.multiReturn);")
string(FIND "${_luau_graph_parser_source}"
    "${_luau_unsafe_multireturn_input}" _luau_multireturn_input_offset)
if(_luau_multireturn_input_offset EQUAL -1)
    message(FATAL_ERROR
        "The pinned Luau MULTRET input logic changed; update the private graph importer patch")
endif()
string(REPLACE
    "${_luau_unsafe_multireturn_input}"
    "${_luau_safe_multireturn_input}"
    _luau_graph_parser_source
    "${_luau_graph_parser_source}"
)

set(_luau_default_graph_limit
    "static const uint32_t kMaxCFGBlocks = 1000;")
string(FIND "${_luau_graph_parser_source}" "${_luau_default_graph_limit}"
    _luau_graph_limit_offset)
if(_luau_graph_limit_offset EQUAL -1)
    message(FATAL_ERROR
        "The pinned Luau graph block-limit declaration changed; update the private graph importer patch")
endif()
string(REPLACE
    "${_luau_default_graph_limit}"
    "static const uint32_t kMaxCFGBlocks = ${CUSTOM_LUAU_MAX_BYTECODE_GRAPH_BLOCKS};"
    _luau_graph_parser_source
    "${_luau_graph_parser_source}"
)
file(WRITE
    "${_generated_luau_bytecode_dir}/BytecodeGraphParser.h"
    "${_luau_graph_parser_source}"
)

get_target_property(_luau_bytecode_sources Luau.Bytecode SOURCES)
set(_custom_luau_bytecode_sources "")
set(_removed_luau_graph_source FALSE)
set(_removed_luau_sccp_source FALSE)
foreach(_luau_source IN LISTS _luau_bytecode_sources)
    if(_luau_source MATCHES "(^|[/\\\\])BytecodeGraph[.]cpp$")
        set(_removed_luau_graph_source TRUE)
    elseif(_luau_source MATCHES "(^|[/\\\\])Sccp[.]cpp$")
        set(_removed_luau_sccp_source TRUE)
    else()
        list(APPEND _custom_luau_bytecode_sources "${_luau_source}")
    endif()
endforeach()
if(NOT _removed_luau_graph_source OR NOT _removed_luau_sccp_source)
    message(FATAL_ERROR "Unable to replace Luau's bytecode graph/SCCP sources")
endif()
set_property(TARGET Luau.Bytecode PROPERTY SOURCES
    "${_custom_luau_bytecode_sources}")
target_sources(Luau.Bytecode PRIVATE
    "${_generated_luau_bytecode_dir}/BytecodeGraph.cpp"
    "${_generated_luau_bytecode_dir}/Sccp.cpp")
target_include_directories(Luau.Bytecode BEFORE PUBLIC
    "${_generated_luau_bytecode_dir}")
target_include_directories(Luau.Bytecode PRIVATE
    "${CUSTOM_LUAU_SOURCE_ROOT}/Bytecode/src")

set(CUSTOM_LUAU_SOURCES
    src/main.cpp
    src/LuauAssemblyFormatter.cpp
    src/LuauAssemblyFormatter.hpp
    src/CommandLine.cpp
    src/CommandLine.hpp
    src/CompileOptionsView.hpp
    src/CompileSettings.hpp
    src/ExecutorEnvironment.cpp
    src/ExecutorEnvironment.hpp
    src/Digest.cpp
    src/Digest.hpp
    src/HttpClient.cpp
    src/RawHttpTransport.cpp
    src/HttpClient.hpp
    src/LuauRuntime.cpp
    src/LuauRuntime.hpp
    src/RobloxDebugger.cpp
    src/RobloxDebugger.hpp
    src/RobloxEnvironment.cpp
    src/RobloxEnvironment.hpp
    src/RobloxModel.cpp
    src/RobloxModel.hpp
    src/RobloxModelLoader.cpp
    src/RobloxModelLoader.hpp
    src/RobloxScheduler.cpp
    src/RobloxScheduler.hpp
    src/SpillableRecordList.hpp
    src/VmCapture.cpp
    src/VmCapture.hpp
)

add_executable(custom-luau ${CUSTOM_LUAU_SOURCES})

target_link_libraries(custom-luau PRIVATE
    Luau.Bytecode
    Luau.Compiler
    Luau.VM
    zlibstatic
    libzstd_static
    ${CMAKE_DL_LIBS}
)

set_target_properties(custom-luau PROPERTIES
    OUTPUT_NAME "custom-luau"
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_include_directories(custom-luau PRIVATE
    ${zlib_SOURCE_DIR}
    ${zlib_BINARY_DIR}
    ${zstd_SOURCE_DIR}/lib
)

if(WIN32)
    target_link_libraries(custom-luau PRIVATE
        user32
        gdi32
        # timeBeginPeriod: without 1 ms timer resolution the scheduler's frame
        # sleep quantises to ~15.6 ms, so a 240 fps cap would really tick at 70.
        winmm
        # Real HTTP for --online. WinHTTP is still used to parse URLs and as
        # the HTTPS fallback; the request itself goes out over a raw socket so
        # the header block can be written in the exact order a client sends it,
        # which WinHTTP reorders and offers no way to control.
        winhttp
        ws2_32
        # Schannel, for TLS on the raw path.
        secur32
        crypt32
        # System CSPRNG, for trace ids that are not predictable from each other.
        bcrypt
    )
endif()

target_compile_definitions(custom-luau PRIVATE
    CUSTOM_LUAU_APP_VERSION="${PROJECT_VERSION}"
    CUSTOM_LUAU_SOURCE_VERSION="${LUAU_GIT_TAG}"
    CUSTOM_LUAU_DEFAULT_SANDBOX=$<IF:$<BOOL:${CUSTOM_LUAU_DEFAULT_SANDBOX}>,1,0>
)

if(NOT EXISTS "${CUSTOM_LUAU_SOURCE_ROOT}/VM/src/lstate.h")
    message(FATAL_ERROR "The VM capture and debugger read private Luau VM headers under VM/src (pinned design: Luau 0.731).")
endif()

if(NOT LUAU_GIT_TAG STREQUAL "0.731")
    message(WARNING
        "The VM capture and debugger read private Luau VM structures directly and were designed for 0.731. "
        "A different LUAU_GIT_TAG or local checkout may require updates to VmCapture.cpp and RobloxDebugger.cpp.")
endif()

target_include_directories(custom-luau PRIVATE src)

# Luau's private headers are third-party implementation details; treat them as
# system headers so our warning policy does not turn their extensions into host
# application diagnostics.
target_include_directories(custom-luau SYSTEM PRIVATE
    "${CUSTOM_LUAU_SOURCE_ROOT}/Ast/include"
    "${CUSTOM_LUAU_SOURCE_ROOT}/VM/include"
    "${CUSTOM_LUAU_SOURCE_ROOT}/VM/src"
    "${CUSTOM_LUAU_SOURCE_ROOT}/Common/include"
)

target_compile_options(custom-luau PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/W4>
    $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic>
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${CUSTOM_LUAU_SOURCES})

if(BUILD_TESTING AND CUSTOM_LUAU_BUILD_TESTS)
    add_executable(custom-luau-command-line-tests
        tests/command_line_v5.cpp
        src/CommandLine.cpp
        src/CommandLine.hpp
    )
    target_include_directories(custom-luau-command-line-tests PRIVATE src)
    target_compile_definitions(custom-luau-command-line-tests PRIVATE
        CUSTOM_LUAU_APP_VERSION="${PROJECT_VERSION}"
        CUSTOM_LUAU_SOURCE_VERSION="${LUAU_GIT_TAG}"
        CUSTOM_LUAU_DEFAULT_SANDBOX=$<IF:$<BOOL:${CUSTOM_LUAU_DEFAULT_SANDBOX}>,1,0>
    )
    target_compile_options(custom-luau-command-line-tests PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic>
    )
    set_target_properties(custom-luau-command-line-tests PROPERTIES FOLDER "Tests")
    add_test(NAME custom-luau-command-line COMMAND custom-luau-command-line-tests)

    add_executable(custom-luau-roblox-model-tests
        tests/roblox_model.cpp
        src/RobloxModel.cpp
        src/RobloxModel.hpp
        src/RobloxModelLoader.cpp
        src/RobloxModelLoader.hpp
    )
    target_include_directories(custom-luau-roblox-model-tests PRIVATE src)
    target_link_libraries(custom-luau-roblox-model-tests PRIVATE ${CMAKE_DL_LIBS})
    target_compile_options(custom-luau-roblox-model-tests PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic>
    )
    set_target_properties(custom-luau-roblox-model-tests PROPERTIES FOLDER "Tests")
    add_test(NAME custom-luau-roblox-model COMMAND custom-luau-roblox-model-tests)

    add_executable(custom-luau-assembly-formatter-tests
        tests/luau_assembly_formatter.cpp
        src/LuauAssemblyFormatter.cpp
        src/LuauAssemblyFormatter.hpp
    )
    target_include_directories(custom-luau-assembly-formatter-tests PRIVATE src)
    target_link_libraries(custom-luau-assembly-formatter-tests PRIVATE Luau.VM)
    target_compile_options(custom-luau-assembly-formatter-tests PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic>
    )
    set_target_properties(custom-luau-assembly-formatter-tests PROPERTIES FOLDER "Tests")
    add_test(NAME custom-luau-assembly-formatter COMMAND custom-luau-assembly-formatter-tests)

    add_test(
        NAME custom-luau-executor-unc-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/executor_unc_surface.lua"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/executor-unc-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/executor_unc_runtime.cmake"
    )

    # The smoke script covers core Luau, the DataModel, the scheduler, the
    # services and the UNC surface. Plain mode runs the core sections only, so
    # a break there is not misreported as an environment problem.
    add_test(
        NAME custom-luau-cli-smoke-plain
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/cli_smoke.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/cli-smoke-plain-test"
            "-DMODE=plain"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke_runtime.cmake"
    )

    add_test(
        NAME custom-luau-cli-smoke-executor
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/cli_smoke.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/cli-smoke-executor-test"
            "-DMODE=executor"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke_runtime.cmake"
    )

    add_test(
        NAME custom-luau-sampler-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/sampler_target.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sampler-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/sampler_runtime.cmake"
    )

    # getgc was a stub returning _G alone. That is present-but-dead -- callers
    # walked the result, found one object, and concluded the heap was empty. This
    # guards the count AND the thing the call exists for: reaching a closure that
    # is reachable but not on the stack, and reading its captured state.
    add_test(
        NAME custom-luau-getgc-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/getgc_target.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/getgc-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/getgc_runtime.cmake"
    )

    add_test(
        NAME custom-luau-env-log-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/env_log_target.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/env-log-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/env_log_runtime.cmake"
    )

    add_test(
        NAME custom-luau-env-log-fail-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/env_log_fail_target.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/env-log-fail-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/env_log_fail_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-init-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DCALLBACK=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_init_callback.luau"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_init_target.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-init-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_init_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-hook-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DCALLBACK=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_hook_callback.luau"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_hook_target.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-hook-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_hook_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-fexit-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DCALLBACK=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_fexit_callback.luau"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_fexit_target.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-fexit-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_fexit_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DCALLBACK=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_callback.luau"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_target.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_runtime.cmake"
    )

    # EnumItems must be singletons: an EnumItem used as a table key is looked up
    # by RAW IDENTITY, so a fresh box per accessor makes the lookup miss while
    # == still reports true. That combination is invisible to value comparison
    # and was the root cause of the Luraph v15 divergence.
    add_test(
        NAME custom-luau-enum-identity-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/enum_identity.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/enum-identity-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/enum_identity_runtime.cmake"
    )

    # Datatype properties that must be FLOAT32, with the exact Studio values.
    # These are folded into a decryption key by Luraph v15 loaders, so a single
    # wrong ULP turns a whole sample into garbage -- and the difference is
    # invisible to comparison under tolerance.
    add_test(
        NAME custom-luau-f32-surface-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/f32_surface.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/f32-surface-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/f32_surface_runtime.cmake"
    )

    # Instance property fidelity: defaults, storage width, clamping, and the
    # members that must exist. Samples read defaults they never set and fold
    # them into an environment fingerprint.
    add_test(
        NAME custom-luau-instance-properties-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/instance_properties.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/instance-properties-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/instance_properties_runtime.cmake"
    )

    # Path2D curve evaluation, pinned to bit-exact Studio values. Each depends
    # on the GROUPING of one float32 expression; several mathematically
    # identical rewrites silently change them.
    add_test(
        NAME custom-luau-path2d-curve-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/path2d_curve.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/path2d-curve-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/path2d_curve_runtime.cmake"
    )

    # Arc-length on a FIVE-piece path, bit-exact against a real client. The walk
    # resolves a query to a (piece, t-in-piece) pair; packing that into one
    # parameter and recovering it with f32(f32(t) * n) is lossless only when n is
    # a power of two, so every other Path2D fixture here (1, 2 and 6 pieces)
    # stayed bit-exact while a five-piece path was quietly wrong by up to 6.8e-4
    # -- enough to flip the float32 an obfuscated sample hashes.
    add_test(
        NAME custom-luau-path2d-multiseg-arc-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/path2d_multiseg_arc.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/path2d-multiseg-arc-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/path2d_multiseg_arc_runtime.cmake"
    )

    # The Luraph sample's OWN curve, reconstructed from its envdump. The sample
    # digests these thirty-three float32s into an RC4 key, so bit-exactness here
    # is the anti-tamper check itself, not cosmetics. GetLength and every plain-t
    # value is CONFIRMED against a real client byte for byte; the arc-length
    # values are pinned as known-divergent so a change to that map is visible.
    add_test(
        NAME custom-luau-path2d-sample-curve-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/path2d_sample_curve.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/path2d-sample-curve-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/path2d_sample_curve_runtime.cmake"
    )

    # --run-seconds must bound a run whose SCRIPT has finished but whose
    # scheduler is still busy. The deadline used to live only in the VM
    # interrupt, which samples the clock every 65,536 interrupts -- a script
    # sleeping in task.wait never got there, so the process ran until killed.
    add_test(
        NAME custom-luau-run-seconds-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/run_seconds.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/run-seconds-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_seconds_runtime.cmake"
    )

    # A CLOSED task.delay thread must not hold the run open. The scheduler used
    # to keep a cancelled entry queued and wait out its whole delay before
    # noticing the thread was dead -- an obfuscated sample that does
    # task.delay(480, f) then coroutine.close(t) turned into an 8 minute hang
    # that was indistinguishable from an infinite loop. No --run-seconds here on
    # purpose: the run has to end by itself, and the test's TIMEOUT is what says
    # whether it did.
    add_test(
        NAME custom-luau-dead-delay-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dead_delay.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/dead-delay-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/dead_delay_runtime.cmake"
    )

    # VM limits and error wording, pinned against Studio. These are what an
    # obfuscated loader probes to tell a real client from a host, and the depths
    # are build-sensitive -- a compiler flag or Luau update moves them silently.
    add_test(
        NAME custom-luau-vm-limits-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/vm_limits.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/vm-limits-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/vm_limits_runtime.cmake"
    )

    # --path2d-substitute. Asserts the CONTRACT: a listed query returns the
    # mapped value, an unlisted one still computes, the argument matches on its
    # BIT PATTERN so a plain decimal works, and a map that cannot be read is
    # loud rather than silently doing nothing.
    add_test(
        NAME custom-luau-path2d-substitute-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/path2d_substitute.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/path2d-substitute-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/path2d_substitute_runtime.cmake"
    )
    add_test(
        NAME custom-luau-heap-buffers-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/heap_buffers.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/heap-buffers-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/heap_buffers_runtime.cmake"
    )
    add_test(
        NAME custom-luau-heap-buffers-abnormal-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/heap_buffers_abnormal.luau"
            "-DDEADLINE_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/heap_buffers_deadline.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/heap-buffers-abnormal-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/heap_buffers_abnormal_runtime.cmake"
    )
    add_test(
        NAME custom-luau-buffer-sweep-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/buffer_sweep.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/buffer-sweep-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/buffer_sweep_runtime.cmake"
    )

    # Members a real client has that this host does not, found from the API dump
    # rather than a capture. Most of the modelled surface is deliberately
    # unimplemented, so this asserts only the classes the samples touch -- those
    # must stay complete. Regenerate the probe with tools/gen_surface_probe.py.
    add_test(
        NAME custom-luau-surface-probe-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/surface_probe.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/surface-probe-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/surface_probe_runtime.cmake"
    )

    # Members a sample hit that this host lacked: Camera:WorldToViewportPoint,
    # TextChatService.ChatVersion, and the ScrollingFrame property surface.
    # All are Security "None" in the API dump. The fixture asserts they WORK --
    # the projection is checked for centre, depth sign behind the camera, axis
    # directions and the vertical-FOV frustum edge, and the derived ScrollingFrame
    # sizes are checked to TRACK their inputs -- not merely that the members resolve.
    add_test(
        NAME custom-luau-missing-members-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/missing_members.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/missing-members-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/missing_members_runtime.cmake"
    )

    # A straight Path2D piece is arc/chord with ONE divide, not a 32-step RK4
    # march. Structural, read from the Studio binary, and invisible to every
    # other Path2D fixture because none of them contains a straight piece and
    # the march converges to the same value mathematically. It cost three
    # samples their decryption key, so it gets its own pinned client values.
    add_test(
        NAME custom-luau-path2d-straight-piece-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/path2d_straight_piece.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/path2d-straight-piece-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/path2d_straight_piece_runtime.cmake"
    )
endif()

install(TARGETS custom-luau RUNTIME DESTINATION bin)
