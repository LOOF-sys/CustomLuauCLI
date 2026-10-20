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

# *** GUEST BUFFERS ARE HELD APART. *** (owner, 2026-10-12) A private copy of
# the pinned VM/src/lbuffer.cpp marks the allocation and the freeing of a
# buffer larger than Luau's small objects (kMaxSmallSize, 1024 bytes), so the
# state's allocator (src/BufferStore.cpp) can keep the buffers in memory under
# 1.5 GB and the rest in a file. The fetched checkout is not modified.
set(_generated_luau_vm_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/luau-vm")
file(MAKE_DIRECTORY "${_generated_luau_vm_dir}")
file(READ "${CUSTOM_LUAU_SOURCE_ROOT}/VM/src/lbuffer.cpp" _luau_lbuffer_source)
file(READ "${CUSTOM_LUAU_SOURCE_ROOT}/VM/src/lmem.cpp" _luau_lmem_source)
set(_luau_buffer_include "#include <string.h>\n")
set(_luau_buffer_alloc "    Buffer* b = luaM_newgco(L, Buffer, sizebuffer(s), L->activememcat);\n")
set(_luau_buffer_free "    luaM_freegco(L, b, sizebuffer(b->len), b->memcat, page);\n")
string(FIND "${_luau_lmem_source}" "const size_t kMaxSmallSize = 1024;" _luau_small_size_offset)
string(FIND "${_luau_lbuffer_source}" "${_luau_buffer_include}" _luau_buffer_include_offset)
string(FIND "${_luau_lbuffer_source}" "${_luau_buffer_alloc}" _luau_buffer_alloc_offset)
string(FIND "${_luau_lbuffer_source}" "${_luau_buffer_free}" _luau_buffer_free_offset)
if(_luau_small_size_offset EQUAL -1 OR _luau_buffer_include_offset EQUAL -1 OR
   _luau_buffer_alloc_offset EQUAL -1 OR _luau_buffer_free_offset EQUAL -1)
    message(FATAL_ERROR
        "The pinned Luau buffer allocation (VM/src/lbuffer.cpp) or small-object size (VM/src/lmem.cpp) changed; update the private buffer patch")
endif()
string(REPLACE "${_luau_buffer_include}" [=[#include <string.h>

// CustomLuauCLI: a buffer larger than Luau's small objects (kMaxSmallSize in
// lmem.cpp) is allocated and freed with custom_luau_buffer_block set, so the
// state's allocator can hold it apart (src/BufferStore.cpp).
thread_local int custom_luau_buffer_block = 0;

namespace
{
struct CustomLuauBufferBlock
{
    bool on;
    explicit CustomLuauBufferBlock(size_t size)
        : on(size > 1024)
    {
        if (on)
            custom_luau_buffer_block = 1;
    }
    ~CustomLuauBufferBlock()
    {
        if (on)
            custom_luau_buffer_block = 0;
    }
};
} // namespace
]=] _luau_lbuffer_source "${_luau_lbuffer_source}")
string(REPLACE "${_luau_buffer_alloc}" [=[    Buffer* b;
    {
        CustomLuauBufferBlock block(sizebuffer(s));
        b = luaM_newgco(L, Buffer, sizebuffer(s), L->activememcat);
    }
]=] _luau_lbuffer_source "${_luau_lbuffer_source}")
string(REPLACE "${_luau_buffer_free}" [=[    CustomLuauBufferBlock block(sizebuffer(b->len));
    luaM_freegco(L, b, sizebuffer(b->len), b->memcat, page);
]=] _luau_lbuffer_source "${_luau_lbuffer_source}")
file(WRITE "${_generated_luau_vm_dir}/lbuffer.cpp" "${_luau_lbuffer_source}")

# *** THE HOST'S FRAMES ARE LEFT OUT OF LUAU'S CALL LIMITS. *** (owner,
# 2026-10-12) Private copies of the pinned VM/src/ldo.cpp, lvmexecute.cpp and
# lvmutils.cpp count the debugger's and the symbolic engine's call frames and C
# calls apart: the guest keeps Luau's limits (20,000 frames, 200 nested C
# calls) on its own frames and calls alone, and the host's are limited at
# 65,535. See src/luau_patch/CustomLuauHost.h. They also hand the debugger an
# error a pcall is about to swallow that was raised where the thread could not
# yield (an Instance's __index), which Luau's debugprotectederror never sees.
include("${CMAKE_CURRENT_SOURCE_DIR}/src/luau_patch/CustomLuauHostPatch.cmake")

get_target_property(_luau_vm_sources Luau.VM SOURCES)
set(_custom_luau_vm_sources "")
set(_removed_luau_vm_sources "")
foreach(_luau_source IN LISTS _luau_vm_sources)
    if(_luau_source MATCHES "(^|[/\\\\])(lbuffer|ldebug|ldo|lvmexecute|lvmutils)[.]cpp$")
        list(APPEND _removed_luau_vm_sources "${CMAKE_MATCH_2}")
    else()
        list(APPEND _custom_luau_vm_sources "${_luau_source}")
    endif()
endforeach()
list(SORT _removed_luau_vm_sources)
if(NOT _removed_luau_vm_sources STREQUAL "lbuffer;ldebug;ldo;lvmexecute;lvmutils")
    message(FATAL_ERROR "Unable to replace Luau's VM/src lbuffer, ldebug, ldo, lvmexecute and lvmutils (found: ${_removed_luau_vm_sources})")
endif()
set_property(TARGET Luau.VM PROPERTY SOURCES "${_custom_luau_vm_sources}")
target_sources(Luau.VM PRIVATE
    "${_generated_luau_vm_dir}/lbuffer.cpp"
    "${_generated_luau_vm_dir}/ldebug.cpp"
    "${_generated_luau_vm_dir}/ldo.cpp"
    "${_generated_luau_vm_dir}/lvmexecute.cpp"
    "${_generated_luau_vm_dir}/lvmutils.cpp")
target_include_directories(Luau.VM PRIVATE
    "${CUSTOM_LUAU_SOURCE_ROOT}/VM/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/luau_patch")
# Luau compiles its interpreter loop with partial redundancy elimination off
# (MSVC 2022 regresses it substantially); the private copy keeps that.
if(MSVC AND MSVC_VERSION GREATER_EQUAL 1924)
    set_source_files_properties("${_generated_luau_vm_dir}/lvmexecute.cpp"
        TARGET_DIRECTORY Luau.VM PROPERTIES COMPILE_FLAGS /d2ssa-pre-)
endif()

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
    src/SymbolicEngine.cpp
    src/SymbolicEngine.hpp
    src/RobloxEnvironment.cpp
    src/RobloxEnvironment.hpp
    src/RobloxModel.cpp
    src/RobloxModel.hpp
    src/RobloxModelLoader.cpp
    src/RobloxModelLoader.hpp
    src/RobloxScheduler.cpp
    src/RobloxScheduler.hpp
    src/BufferStore.cpp
    src/BufferStore.hpp
    src/HostCollector.cpp
    src/HostCollector.hpp
    src/ProcessMemory.cpp
    src/ProcessMemory.hpp
    src/SpillableRecordList.hpp
    src/VmCapture.cpp
    src/VmCapture.hpp
)

# The decompiler: a C++ port of Medal (Luau bytecode and the symbolic
# engine's recovered control flow -> Luau source).
set(CUSTOM_LUAU_DECOMPILER_SOURCES
    src/decompiler/Ast.hpp
    src/decompiler/Ast.cpp
    src/decompiler/AstFormat.cpp
    src/decompiler/Graph.hpp
    src/decompiler/Cfg.hpp
    src/decompiler/Cfg.cpp
    src/decompiler/Ssa.hpp
    src/decompiler/SsaConstruct.cpp
    src/decompiler/SsaDestruct.cpp
    src/decompiler/SsaInline.cpp
    src/decompiler/SsaStructuring.cpp
    src/decompiler/Restructure.hpp
    src/decompiler/Restructure.cpp
    src/decompiler/AstPasses.hpp
    src/decompiler/AstSlots.cpp
    src/decompiler/AstExpressions.cpp
    src/decompiler/AstControlFlow.cpp
    src/decompiler/AstDeclarations.cpp
    src/decompiler/AstFunctions.cpp
    src/decompiler/AstNaming.cpp
    src/decompiler/AstScopes.cpp
    src/decompiler/AstCoalesce.cpp
    src/decompiler/LuauBytecode.hpp
    src/decompiler/LuauBytecode.cpp
    src/decompiler/LuauLifter.cpp
    src/decompiler/Decompiler.hpp
    src/decompiler/Decompiler.cpp
)
add_library(custom-luau-decompiler STATIC ${CUSTOM_LUAU_DECOMPILER_SOURCES})
target_include_directories(custom-luau-decompiler PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/decompiler")
target_compile_options(custom-luau-decompiler PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /bigobj>
    $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra>
)
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${CUSTOM_LUAU_DECOMPILER_SOURCES})

add_executable(custom-luau ${CUSTOM_LUAU_SOURCES})

target_link_libraries(custom-luau PRIVATE
    custom-luau-decompiler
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
        # CUSTOM_LUAU_CRASHDUMP: MiniDumpWriteDump.
        dbghelp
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
    "${CMAKE_CURRENT_SOURCE_DIR}/src/luau_patch"
)

# *** A 512 MB NATIVE STACK. *** (owner, 2026-10-12) The host's frames and C
# calls are limited at 65,535 (src/luau_patch/CustomLuauHost.h), and each nested
# C call is a native recursion of the interpreter -- with the debugger's step
# hook, about 3.3 KB of native stack. The default 1 MB ran out near 300 (it was
# the 0xC00000FD of a fire nested in a fire). Reserved address space only: a
# page is committed when the stack reaches it.
if(MSVC)
    target_link_options(custom-luau PRIVATE "/STACK:536870912")
endif()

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

    # The outgoing identity headers are not reachable from Lua -- the synthetic
    # request returns only the user agent -- so this is the only instrument that
    # can see them. See tests/executor_identity.cpp.
    add_executable(custom-luau-executor-identity-tests
        tests/executor_identity.cpp
        src/HttpClient.cpp
        src/HttpClient.hpp
        # HttpClient::perform forwards to the raw transport, so the object file
        # does not link without it -- and it is also where the Roblox-Game-Id
        # header is actually assembled.
        src/RawHttpTransport.cpp
        src/RawHttpTransport.hpp
    )
    target_include_directories(custom-luau-executor-identity-tests PRIVATE
        src ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR} ${zstd_SOURCE_DIR}/lib)
    target_compile_options(custom-luau-executor-identity-tests PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic>
    )
    target_link_libraries(custom-luau-executor-identity-tests PRIVATE
        zlibstatic libzstd_static)
    if(WIN32)
        target_link_libraries(custom-luau-executor-identity-tests PRIVATE
            winhttp ws2_32 bcrypt crypt32 secur32)
    endif()
    set_target_properties(custom-luau-executor-identity-tests PROPERTIES FOLDER "Tests")
    add_test(NAME custom-luau-executor-identity
             COMMAND custom-luau-executor-identity-tests)

    # The per-run half: only a second process can prove the id is not constant.
    add_test(
        NAME custom-luau-executor-identity-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DIDENTITY_TEST=$<TARGET_FILE:custom-luau-executor-identity-tests>"
            "-DHTTP_SOURCES=${CMAKE_CURRENT_SOURCE_DIR}/src/HttpClient.cpp@${CMAKE_CURRENT_SOURCE_DIR}/src/HttpClient.hpp@${CMAKE_CURRENT_SOURCE_DIR}/src/RawHttpTransport.cpp"
            "-DRAW_TRANSPORT=${CMAKE_CURRENT_SOURCE_DIR}/src/RawHttpTransport.cpp"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/executor_identity_runtime.cmake"
    )

    # The last flags of the 53: the sandbox pair, the REPL, chunk substitution.
    add_test(
        NAME custom-luau-flag-remainder-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/flag-remainder-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/flag_remainder_runtime.cmake"
    )

    # scripts/ invoke the binary too, and six of them use flags it dropped.
    add_test(
        NAME custom-luau-scripts-flags-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/src/CommandLine.cpp"
            "-DSCRIPT_DIR=${CMAKE_CURRENT_SOURCE_DIR}/scripts"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/scripts_flags_runtime.cmake"
    )

    # Which capture flags are visible to the guest, and are their globals documented.
    add_test(
        NAME custom-luau-capture-globals-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/capture_globals_probe.luau"
            "-DDOC=${CMAKE_CURRENT_SOURCE_DIR}/docs/SAMPLING.md"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/capture-globals-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/capture_globals_runtime.cmake"
    )

    # Enabling --envdump must change nothing the guest can observe.
    add_test(
        NAME custom-luau-envlog-stealth-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/envlog_stealth.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/envlog-stealth-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/envlog_stealth_runtime.cmake"
    )

    # A watch handler that re-triggers itself through the guest must be capped.
    add_test(
        NAME custom-luau-nested-stop-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DCALLBACK=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/nested_stop_callback.luau"
            "-DTARGET_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/nested_stop_target.luau"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/nested_stop_runtime.cmake"
    )

    # Hand-written notes inside GENERATED files, which regeneration deletes.
    add_test(
        NAME custom-luau-generated-notes-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DCLASS_TABLE=${CMAKE_CURRENT_SOURCE_DIR}/src/RobloxClassTable.hpp"
            "-DENUM_TABLE=${CMAKE_CURRENT_SOURCE_DIR}/src/RobloxEnumTable.hpp"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/generated_notes_runtime.cmake"
    )

    # Every xdebug.connect kind must work AND appear in the reference table.
    add_test(
        NAME custom-luau-connect-kinds-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/src/RobloxDebugger.cpp"
            "-DDOC=${CMAKE_CURRENT_SOURCE_DIR}/docs/DEBUGGER.md"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/connect-kinds-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/connect_kinds_runtime.cmake"
    )

    # --spoof-source did nothing unless --spoof-lines was also given.
    add_test(
        NAME custom-luau-spoof-source-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/spoof_source.luau"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/spoof_source_runtime.cmake"
    )

    # A second batch of never-passed flags: -e, --slow-wait, and the artefact
    # writers. Its header lists what is still uncovered and why.
    add_test(
        NAME custom-luau-flag-artefacts-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/flag-artefacts-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/flag_artefacts_runtime.cmake"
    )

    # The --capture-* family, which nothing passed either. This is the workflow
    # the sample-analysis side drives: prelude, __cap_dump, input, epilogue.
    add_test(
        NAME custom-luau-capture-flags-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/capture-flags-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/capture_flags_runtime.cmake"
    )

    # Flags that no test ever passed. --stop-on-chunk was inert on its own.
    add_test(
        NAME custom-luau-flag-behaviour-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/flag-behaviour-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/flag_behaviour_runtime.cmake"
    )

    # Real Zstd in EncodingService. A round-trip test cannot catch the defect
    # this guards; the fixture carries a frame this host did not produce.
    add_test(
        NAME custom-luau-encoding-zstd-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/encoding_zstd.luau"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/encoding_zstd_runtime.cmake"
    )

    # Stealth boundary: none of the executor surface may be reachable in the
    # mode that pretends to be a real client.
    add_test(
        NAME custom-luau-executor-surface-gated-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DAPI_DOC=${CMAKE_CURRENT_SOURCE_DIR}/docs/EXECUTOR_API.md"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/executor-surface-gated-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/executor_surface_gated_runtime.cmake"
    )

    # The mirror of help-covers-parser, for the Lua surface: a global that
    # exists but is written down nowhere.
    add_test(
        NAME custom-luau-globals-documented-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/global_surface_dump.luau"
            "-DDOC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/docs"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/globals_documented_runtime.cmake"
    )

    # Four documented executor functions that no fixture ever called.
    add_test(
        NAME custom-luau-executor-coverage-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/executor_coverage.luau"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/executor_coverage_runtime.cmake"
    )

    # islocked/unlock/secure_call had no test, and lock had only a comment in
    # debugger_hook_runtime.cmake claiming coverage it did not provide.
    add_test(
        NAME custom-luau-debugger-lock-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DCALLBACK=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_lock_callback.luau"
            "-DTARGET_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_lock_target.luau"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_lock_runtime.cmake"
    )

    # The request-shape switches live on the debugger table, which no guest can
    # see, so only a --debugger setup script can reach them.
    add_test(
        NAME custom-luau-request-form-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DCALLBACK=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/request_form_callback.luau"
            "-DTARGET_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/request_form_target.luau"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/request_form_runtime.cmake"
    )

    add_test(
        NAME custom-luau-executor-unc-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/executor_unc_surface.lua"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/executor-unc-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/executor_unc_runtime.cmake"
    )

    # What the guest can do to hookfunction's records and the debug surface
    # around it (security, 2026-10-19): records tied to their closure, not its
    # address; a hooked C function's suspended frames; setconstant keeps a
    # constant's type; setstack/setupvalue stay out of C frames and functions;
    # getregistry edits leave the host's entries alone.
    add_test(
        NAME custom-luau-executor-hook-security-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/executor_hook_security.lua"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/executor-hook-security-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/executor_hook_security_runtime.cmake"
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

    # An executor script attacking the debugger: with and without --debugger,
    # everything it can observe (bar GC timing) must be identical.
    add_test(
        NAME custom-luau-debugger-stealth-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DATTACKER=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_stealth_attacker.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_stealth_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-stealth-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_stealth_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-rollback-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_rollback_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_rollback_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-rollback-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_rollback_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-api-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_api_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_api_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-api-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_api_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-toyvm-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_toyvm_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_toyvm_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-toyvm-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_toyvm_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-calls-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_calls_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_calls_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-calls-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_calls_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-timer-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_timer_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_timer_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-timer-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_timer_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-threads-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_threads_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_threads_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-threads-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_threads_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-reuse-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_reuse_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_reuse_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-reuse-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_reuse_runtime.cmake"
    )

    add_test(
        NAME custom-luau-host-gc-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/host_gc_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/host_gc_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/host-gc-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/host_gc_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-globals-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_globals_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_globals_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-globals-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_globals_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-history-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_history_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_history_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-history-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_history_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-ironbrew-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_ironbrew_source.lua"
            "-DOBFUSCATED=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_ironbrew_obfuscated.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_ironbrew_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-ironbrew-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_ironbrew_runtime.cmake"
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
        NAME custom-luau-debugger-lifecycle-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_lifecycle_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_lifecycle_setup.luau"
            "-DSPIN=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_lifecycle_spin.luau"
            "-DFEXIT_SETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_lifecycle_fexit_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-lifecycle-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_lifecycle_runtime.cmake"
    )

    add_test(
        NAME custom-luau-hook-live-frame-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/hook_live_frame_guest.luau"
            "-DPLAIN=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/hook_live_frame_plain.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/hook_live_frame_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/hook-live-frame-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/hook_live_frame_runtime.cmake"
    )

    add_test(
        NAME custom-luau-hook-forward-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/hook_forward_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/hook_forward_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/hook-forward-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/hook_forward_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-callbacks-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_callbacks_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_callbacks_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-callbacks-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_callbacks_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-cbthread-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_cbthread_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_cbthread_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-cbthread-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_cbthread_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-threadout-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_threadout_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_threadout_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-threadout-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_threadout_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-tsymreset-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_tsymreset_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_tsymreset_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-tsymreset-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_tsymreset_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-readonlyprop-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_readonlyprop_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_readonlyprop_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-readonlyprop-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_readonlyprop_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-firesignal-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_firesignal_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_firesignal_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-firesignal-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_firesignal_runtime.cmake"
    )

    # --envdump-members logs property reads/writes on host objects, with their
    # values; --envdump-exact writes numbers round-trippably; and a thread
    # closed while it waited is not resumed by the scheduler.
    add_test(
        NAME custom-luau-envdump-members-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/envdump-members-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/envdump_members_runtime.cmake"
    )

    # A hook body's writefile is the debugger's even when the hooked function
    # ran on a guest coroutine: real file, on disk, invisible to the guest.
    add_test(
        NAME custom-luau-debugger-hookwrite-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_hookwrite_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_hookwrite_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-hookwrite-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_hookwrite_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-firesignal-nesting-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-firesignal-nesting-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_firesignal_nesting_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-addmembers-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_addmembers_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_addmembers_setup.luau"
            "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_addmembers_expected.txt"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-addmembers-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_addmembers_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-selfdisconnect-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_selfdisconnect_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_selfdisconnect_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-selfdisconnect-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_selfdisconnect_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-linespoof-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_linespoof_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_linespoof_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-linespoof-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_linespoof_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-interrupt-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_interrupt_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_interrupt_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-interrupt-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_interrupt_runtime.cmake"
    )

    add_test(
        NAME custom-luau-buffer-store-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/buffer_store_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/buffer_store_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/buffer-store-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/buffer_store_runtime.cmake"
    )

    add_test(
        NAME custom-luau-heap-store-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/heap_store_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/heap_store_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/heap-store-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/heap_store_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-storage-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_repeat_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_storage_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-storage-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_storage_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-spill-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_spill_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_spill_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-spill-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_spill_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-budgets-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-budgets-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_budgets_runtime.cmake"
    )

    # Every context -- an xdebug stop, a symbolic callback's -- names the
    # register each local is in, and a write through either reaches it.
    add_test(
        NAME custom-luau-debugger-registers-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-registers-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_registers_runtime.cmake"
    )

    add_test(
        NAME custom-luau-decompile-semantics-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/decompile"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/decompile-semantics-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/decompile_semantics_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-realmode-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_realmode_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_realmode_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-realmode-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_realmode_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-luraphshape-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_luraphshape_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_luraphshape_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-luraphshape-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_luraphshape_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-jccnest-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_jccnest_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_jccnest_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-jccnest-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_jccnest_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-repeat-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_repeat_guest.lua"
            "-DLOCALS_GUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_locals_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_repeat_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-repeat-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_repeat_runtime.cmake"
    )

    # A VM inside a VM: one symbolic engine per level, L2 declared from L1's
    # callback, each level's T-sym, events and listing its own.
    add_test(
        NAME custom-luau-symbolic-levels-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_levels_guest.lua"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_levels_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-levels-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_levels_runtime.cmake"
    )

    # symbolic.jcc's callback (true / false / {limit, nested_max} per jump) and
    # symbolic.csymlist, on a key check whose other side is the program.
    add_test(
        NAME custom-luau-symbolic-jcccb-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_jcccb_guest.luau"
            "-DMETA_GUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_jcccb_meta_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_jcccb_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-jcccb-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_jcccb_runtime.cmake"
    )

    # symbolic.tsym_remove and symbolic.rh_poison: junk taken out of T-sym, and
    # a walk's whole, before or after side voided at a poisoned history index.
    add_test(
        NAME custom-luau-symbolic-poison-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_poison_guest.luau"
            "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_poison_setup.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-poison-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_poison_runtime.cmake"
    )

    # A T-symbol's limits: options tsym_transfers / tsym_csymlimit and
    # symbolic.tsym_status, with a path's spending put back.
    add_test(
        NAME custom-luau-symbolic-tsymlimits-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-tsymlimits-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_tsymlimits_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-hostlimits-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-hostlimits-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_hostlimits_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-errorkinds-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-errorkinds-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_errorkinds_runtime.cmake"
    )

    add_test(
        NAME custom-luau-debugger-errmon-frames-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-errmon-frames-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_errmon_frames_runtime.cmake"
    )

    # One set of registrations for every thread: connected once on the main
    # thread, they fire inside coroutines, generators and scheduler tasks.
    add_test(
        NAME custom-luau-debugger-threads-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-threads-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_threads_runtime.cmake"
    )

    # A stop whose callback reallocates the stopped thread's stack: the step
    # hook must not read the old stack afterwards (the callee of a CALL, a table
    # access's value and table).
    add_test(
        NAME custom-luau-debugger-stackmove-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-stackmove-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_stackmove_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-pcallmove-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-pcallmove-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_pcallmove_runtime.cmake"
    )

    add_test(
        NAME custom-luau-symbolic-maxhistory-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-maxhistory-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_maxhistory_runtime.cmake"
    )

    foreach(_symbolic_case onlyjcc cbsinks pathmemory vip cbhistory instances hoststate)
        add_test(
            NAME custom-luau-symbolic-${_symbolic_case}-runtime
            COMMAND "${CMAKE_COMMAND}"
                "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
                "-DGUEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_${_symbolic_case}_guest.lua"
                "-DSETUP=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbolic_${_symbolic_case}_setup.luau"
                "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/symbolic-${_symbolic_case}-runtime-test"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_${_symbolic_case}_runtime.cmake"
        )
    endforeach()

    add_test(
        NAME custom-luau-roblox-property-signals-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/roblox_property_signals.lua"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/roblox-property-signals-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/roblox_property_signals_runtime.cmake"
    )

    # *** THIS TEST AND ITS FIXTURES WERE ALL PRESENT AND NEVER RAN. ***
    # tests/debugger_env_runtime.cmake is tracked, its two fixtures are
    # tracked, and nothing referenced it -- so 81 lines of assertions,
    # including "a callback file escaped the workspace folder", had never
    # been executed once. A test that is not registered does not fail; it
    # is simply absent, and the suite looks just as green without it.
    add_test(
        NAME custom-luau-debugger-env-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DCALLBACK=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_env_callback.luau"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_env_target.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-env-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_env_runtime.cmake"
    )

    # A write through context.env must take effect. It needed BOTH the
    # full-access proxy (so the write reaches the table that owns the name)
    # and retiring Luau's import cache (so an already-compiled call site
    # sees the removal). Either alone leaves it silently broken.
    add_test(
        NAME custom-luau-debugger-ctxenv-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DCALLBACK=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_ctxenv_callback.luau"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/debugger_ctxenv_target.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-ctxenv-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_ctxenv_runtime.cmake"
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

    # How close to the 20,000-frame limit host operations still work, against a
    # Studio server Script. A host operation that spends a call frame a client
    # does not fails one level early -- EnumItem.EnumType did, and Luraph v15.1
    # runs its environment battery two frames from the limit, so every v15.1
    # sample decrypted garbage.
    add_test(
        NAME custom-luau-frame-edge-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/frame_edge.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/frame-edge-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/frame_edge_runtime.cmake"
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

    # clonefunction. The C half used to return the SAME object, so
    # `clonefunction(print) == print` was true -- failing the distinctness property
    # and leaving NO hook isolation for C functions. The clone shares the underlying
    # lua_CFunction pointer on purpose, which is also what keeps a cloned call
    # attributable in the env log; the test pins both halves.
    add_test(
        NAME custom-luau-clonefunction-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/clonefunction.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/clonefunction-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/clonefunction_runtime.cmake"
    )

    # newcclosure(f) must not ERASE f from the env log. The forwarding wrapper is
    # excluded on purpose -- the guest made it -- but the exclusion used to be
    # applied without looking at what it forwards to, so newcclosure(print) printed
    # and logged nothing at all. That is how obfuscators wrap their library set, so
    # whole libraries went missing from a dump. Wrapping a LUA function must STAY
    # excluded (its calls already log at their own sites), so the test counts.
    add_test(
        NAME custom-luau-newcclosure-envlog-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/newcclosure-envlog-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/newcclosure_envlog_runtime.cmake"
    )

    # How a client answers a BAD ENUM ARGUMENT is a property of the DATATYPE.
    # TweenInfo refuses with its own ordinal-naming sentence but COERCES a number
    # by value; PathWaypoint silently DISCARDS a non-EnumItem and keeps its default.
    # Both captured from a real client via the Studio harness, 2026-08-30, after
    # the docs turned out to be right and this host wrong on both counts.
    add_test(
        NAME custom-luau-enum-argument-fidelity-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/enum-argument-fidelity-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/enum_argument_fidelity_runtime.cmake"
    )

    # A collision-group pair key joined its halves with a RAW NUL byte, which
    # strlen measured as empty, so pairKey("ab","c") == pairKey("a","bc") and one
    # pair's collidability silently changed the other's.
    add_test(
        NAME custom-luau-collision-group-pairs-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/collision-group-pairs-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/collision_group_pairs_runtime.cmake"
    )

    # Region3int16 takes Vector3int16 and this host had it exactly backwards --
    # the correct call raised and the incorrect one was accepted, with members
    # coming back as Vector3. Captured from a real client 2026-08-30.
    add_test(
        NAME custom-luau-region3int16-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/region3int16-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/region3int16_runtime.cmake"
    )

    # The whole captured constructor-argument matrix: which types each datatype
    # accepts, what it refuses and with WHICH wording, and the types its members
    # come back as. Seventeen rows captured from a real client 2026-08-30; two
    # diverged (Rect named the numeric overload, ColorSequenceKeypoint uses a
    # fourth error wording) and the rest are pinned so they stay matching.
    add_test(
        NAME custom-luau-constructor-argument-types-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/constructor-argument-types-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/constructor_argument_types_runtime.cmake"
    )

    # An EXPLICIT nil argument is not an ABSENT one, and which of the two it
    # means is decided PER CONSTRUCTOR. Captured 2026-09-01 (FINGER2B, NILVAL1,
    # NILVAL2): every argc==0 row already matched, and all eight divergences
    # were on a call passing nil. NumberSequence/ColorSequence treat it as
    # absent, TweenInfo/DockWidgetPluginGuiInfo refuse it where an absent
    # argument succeeds, and PhysicalProperties/FloatCurveKey/RotationCurveKey
    # accept it as 0. Font is pinned as the control that must NOT change.
    # The Luraph v14.7 sample's OWN Path2D curve (253x283 frame, three control
    # points, GetLength plus fourteen queries), pinned to a real client captured
    # 2026-09-01 (probe P2DSAMPLE1). The sample DIGESTS these answers, so one
    # wrong bit stops a stage decrypting far from any visible geometry symptom.
    # Every row matched on capture; this exists so they cannot stop matching.
    add_test(
        NAME custom-luau-path2d-luraph-sample-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/path2d-luraph-sample-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/path2d_luraph_sample_runtime.cmake"
    )

    add_test(
        NAME custom-luau-explicit-nil-arguments-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/explicit-nil-arguments-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/explicit_nil_arguments_runtime.cmake"
    )

    # A bailed FASTCALL was reported twice to monitor "calls": once at the
    # guarded fast path and again at the real CALL it fell through to.
    add_test(
        NAME custom-luau-fastcall-call-monitor-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/fastcall-call-monitor-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/fastcall_call_monitor_runtime.cmake"
    )

    # Enum.KeyCode.Unknown resolves to None on a client but is not an item.
    add_test(
        NAME custom-luau-enum-hidden-alias-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/enum-hidden-alias-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/enum_hidden_alias_runtime.cmake"
    )

    # utf8.nfc/nfdnormalize deviate from Unicode in three measured ways.
    add_test(
        NAME custom-luau-unicode-normalize-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/unicode-normalize-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/unicode_normalize_runtime.cmake"
    )

    # The cached API dump is stale: six enums missing, one renamed, two with
    # pre-change item lists. Corrected from a live client.
    add_test(
        NAME custom-luau-enum-inventory-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/enum-inventory-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/enum_inventory_runtime.cmake"
    )

    # The ten sequence-valued properties were readable but rejected every write.
    add_test(
        NAME custom-luau-sequence-property-write-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sequence-property-write-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/sequence_property_write_runtime.cmake"
    )

    # vector.create() values lacked X/Y/Z, and Vector3.Unit was the wrong width.
    add_test(
        NAME custom-luau-native-vector-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/native-vector-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_vector_runtime.cmake"
    )

    # UserInputService's fourteen input queries were all absent.
    add_test(
        NAME custom-luau-user-input-service-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/user-input-service-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/user_input_service_runtime.cmake"
    )

    # TestService, MarketplaceService and the callback-member family were absent.
    add_test(
        NAME custom-luau-service-surface-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/service-surface-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/service_surface_runtime.cmake"
    )

    # getcallbackvalue read the field, so it raised on the write-only members it
    # exists to read. Now it asks the callback registry first.
    add_test(
        NAME custom-luau-getcallbackvalue-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/getcallbackvalue-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/getcallbackvalue_runtime.cmake"
    )

    # GetService has four outcomes and this host had two.
    add_test(
        NAME custom-luau-get-service-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/get-service-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/get_service_runtime.cmake"
    )

    # The missing-member message is quoted for some datatypes and bare for others,
    # and the split is not structural (Ray and Region3 are bare, TweenInfo beside
    # them quotes; UDim quotes, UDim2 does not). Eighteen of twenty-eight were
    # wrong here. Every row is the client's literal answer, captured 2026-08-30.
    add_test(
        NAME custom-luau-missing-member-wording-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/missing-member-wording-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/missing_member_wording_runtime.cmake"
    )

    # Assigning to a datatype member: three different sentences, and Vector3 is
    # the odd one out because it is a native vector rather than a boxed value.
    # Fourteen of fifteen were wrong here. Captured from a real client 2026-08-30.
    add_test(
        NAME custom-luau-assignment-wording-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/assignment-wording-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/assignment_wording_runtime.cmake"
    )

    # tostring for the datatypes: FOUR formatters, none derivable from the others,
    # plus the rule that an EMBEDDED Vector3 prints narrower than a bare one.
    # Twelve of twenty-six rows were wrong. Captured from a real client 2026-08-30.
    add_test(
        NAME custom-luau-tostring-formatting-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/tostring-formatting-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/tostring_formatting_runtime.cmake"
    )

    # A MISSING instance-method argument uses Roblox's own wording, counted
    # WITHOUT self and unprefixed -- five of seven methods used Luau's instead,
    # while IsA and GetService already had it right. Instance.new() is a static
    # and must KEEP the Luau form. Captured from a real client 2026-08-30.
    add_test(
        NAME custom-luau-instance-method-arguments-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/instance-method-arguments-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/instance_method_arguments_runtime.cmake"
    )

    # RBXScriptSignal / RBXScriptConnection. Twenty-one of twenty-two rows already
    # matched; the connection metatable had no __newindex, so writing c.Connected
    # gave Luau's raw "attempt to index" instead of the client's "is not a valid
    # member". Captured from a real client 2026-08-30.
    add_test(
        NAME custom-luau-signal-surface-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/signal-surface-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/signal_surface_runtime.cmake"
    )

    # The Enum surface. A READ quotes the full path, a WRITE names the type, and
    # the three levels (Enums/Enum/EnumItem) name themselves. Two of the three had
    # no __newindex and fell through to Luau's raw "attempt to index"; EnumItem
    # was already right, so a "make them consistent" change breaks it.
    add_test(
        NAME custom-luau-enum-surface-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/enum-surface-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/enum_surface_runtime.cmake"
    )

    # Class-wide guard: no Roblox userdata may leak Luau's raw "attempt to index"
    # on a WRITE. A metatable with __index and no __newindex looks complete until
    # something writes to it. Found on five types in one session, and a static
    # scan missed two of them -- only executing the write finds them.
    add_test(
        NAME custom-luau-no-raw-luau-write-errors-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/no-raw-luau-write-errors-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/no_raw_luau_write_errors_runtime.cmake"
    )

    # PhysicalProperties.new(Enum.Material.X) answered PLASTIC for every material.
    # The source said so outright, which made it a documented gap that survived
    # because no test ever asked for a second material. All 45 captured from a
    # real client 2026-08-30.
    # game.Name / tostring(game) / GetFullName / the name quoted in a member
    # miss on game all came from ONE literal, "Game", which no client produces.
    # A client answers the PLACE's name. Nothing pinned any of the four.
    # Members an anti-tamper sample reads and this host did not have: the
    # CoreGui.RobloxGui ScreenGui, MarketplaceService.PromptPremiumPurchase and
    # Players:GetCharacterAppearanceInfoAsync. Also asserts the two service
    # methods do NOT leak onto an ordinary Instance.
    add_test(
        NAME custom-luau-sample-facing-members-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sample-facing-members-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/sample_facing_members_runtime.cmake"
    )

    # Indexing a datatype or Instance with a non-string key answered Luau's own
    # "invalid argument #2 to '__index'", naming a metamethod a client never
    # mentions. Three types also answered nil where a client raises.
    add_test(
        NAME custom-luau-member-key-type-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/member-key-type-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/member_key_type_runtime.cmake"
    )

    # Service methods used to read as functions on EVERY instance
    # (part.GetService, part.Kick, part.JSONEncode). A client refuses them.
    # Asserts both directions: refused off-class, still present on-class.
    add_test(
        NAME custom-luau-method-class-scope-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/method-class-scope-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/method_class_scope_runtime.cmake"
    )

    # IsA followed a hand-written, partial inheritance map: 259 of 724
    # relationships answered false where a client answers true
    # (BodyVelocity:IsA("BodyMover"), TextLabel:IsA("GuiLabel")).
    add_test(
        NAME custom-luau-class-hierarchy-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/class-hierarchy-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/class_hierarchy_runtime.cmake"
    )

    # Color3.toHSV was missing entirely, and a chromatic colour whose hue is
    # exactly 0 reports 1 on a client, not 0 -- pure red included.
    add_test(
        NAME custom-luau-color3-tohsv-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/color3-tohsv-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/color3_tohsv_runtime.cmake"
    )

    # The client's maths, bit for bit: CFrame in float32 with the UCRT's float
    # trig, every Euler order, FuzzyEq's relative rule, Vector2/Vector3,
    # UDim2:Lerp's rounding -- plus the library sweep, instance probes, Hangul
    # normalisation and library key order a Luraph v15.1 build fingerprints.
    # Every expected line is a Studio capture (2026-10-16).
    add_test(
        NAME custom-luau-client-maths-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/client-maths-runtime-test"
            "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/client_maths"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/client_maths_runtime.cmake"
    )

    # InstanceHandle was a missing global; its two constructor refusals use
    # different verbs ("requires" absent, "expects" wrong type) and its __eq
    # compares the wrapped instance. Plus Random's bare argument wording.
    add_test(
        NAME custom-luau-instance-handle-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/instance-handle-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/instance_handle_runtime.cmake"
    )

    # DataStoreService:GetDataStore was absent entirely. Both refusals are
    # measured; the async behaviour is a game server's, and the call must be
    # REFUSED from a client (a working client DataStore is self-detecting).
    add_test(
        NAME custom-luau-datastore-service-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/datastore-service-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/datastore_service_runtime.cmake"
    )

    # Font constructed but exposed NOTHING, and fromEnum/fromName/fromId did
    # not exist. All 52 family paths are asserted because they cannot be
    # derived from the enum names (Gotham -> GothamSSm.json).
    add_test(
        NAME custom-luau-font-datatype-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/font-datatype-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/font_datatype_runtime.cmake"
    )

    # A missing pair of braces made twelve ScreenGui properties unconditional,
    # so part.ScreenInsets answered a value where a client raises. Asserts all
    # three of Part / ScreenGui / Frame, since Frame legitimately has nine.
    add_test(
        NAME custom-luau-screengui-property-scope-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/screengui-property-scope-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/screengui_property_scope_runtime.cmake"
    )

    # Every event name answered a signal on every instance: 1,655 of 4,747
    # (class, event) reads. Scoped to the declaring class, plus 46 events a
    # client has that this host did not know at all.
    add_test(
        NAME custom-luau-event-class-scope-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/event-class-scope-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/event_class_scope_runtime.cmake"
    )

    # The global table enumerates only _G/script/shared while everything else
    # is readable through it. That matches a real client and is pinned so it
    # does not get "fixed" into a tell.
    add_test(
        NAME custom-luau-global-env-shape-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/global-env-shape-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/global_env_shape_runtime.cmake"
    )

    # Humanoid was the largest single forward gap (59 members). 26 properties
    # and 7 methods added, every default captured from a real client.
    add_test(
        NAME custom-luau-humanoid-defaults-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/humanoid-defaults-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/humanoid_defaults_runtime.cmake"
    )

    # 40 members were absent on Part, Seat and VehicleSeat alike. Fixing them
    # at BasePart level closed 319 of the canary's absent members at once.
    add_test(
        NAME custom-luau-basepart-surface-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/basepart-surface-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/basepart_surface_runtime.cmake"
    )

    # 324 member defaults captured from a live client in one probe, closing
    # the forward canary from 1,652 absent to 1,328. Every value measured.
    add_test(
        NAME custom-luau-captured-defaults-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/captured-defaults-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/captured_defaults_runtime.cmake"
    )

    # A service's Name is not always its ClassName: three under `game` differ,
    # and the whole settings tree is display-named. All measured.
    add_test(
        NAME custom-luau-service-names-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/service-names-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/service_names_runtime.cmake"
    )

    # A write through getgenv()/getrenv() has to take effect, not just read
    # back. Luau's import cache made the patch invisible to call sites that
    # were already compiled -- a write that succeeds and does nothing.
    add_test(
        NAME custom-luau-global-patch-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/global-patch-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/global_patch_runtime.cmake"
    )

    # A shared block is not a shared property set: the UI layout and
    # constraint families, BrickColor and Disabled were each served to a
    # GROUP that only shares a base. Both halves asserted.
    add_test(
        NAME custom-luau-property-class-scope-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/property-class-scope-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/property_class_scope_runtime.cmake"
    )

    # The REVERSE audit across 684 classes: members the host wrongly
    # ANSWERS and ancestors it wrongly CLAIMS, both halves of each. Its
    # narrower predecessors reported clean while 46 defects stood.
    # Slower than the rest of the suite (~24s) because it is ~2.2M reads.
    add_test(
        NAME custom-luau-reverse-audit-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/reverse_audit.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/reverse-audit-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/reverse_audit_runtime.cmake"
    )

    # Constructor and tostring semantics measured against a live client:
    # the three-way split in how INF/NAN are spelled, Rect sorting its
    # corners and its 0/2/4 arity, the zero vector dividing rather than
    # being guarded, and fromHSV neither wrapping nor clamping.
    add_test(
        NAME custom-luau-ctor-format-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/ctor-format-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/ctor_format_runtime.cmake"
    )

    # --capture-heap must close the capture on a SCHEDULER deadline stop,
    # not only on the interrupt one. Three scheduler exits used to return
    # without running VmCapture::finish at all.
    add_test(
        NAME custom-luau-capture-deadline-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/capture-deadline-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/capture_deadline_runtime.cmake"
    )

    # The VALUES of the CAPT1-CAPT5 defaults, which the reverse audit does
    # not check -- it only proves presence. Without this a captured default
    # could drift and the whole suite would still pass.
    add_test(
        NAME custom-luau-captured-values-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/captured-values-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/captured_values_runtime.cmake"
    )

    # firesignal really invokes connected handlers and forwards its
    # arguments. The API reference described it as a no-op stub and nothing
    # asserted it either way, so the working feature could have been lost
    # silently -- and the docs would have looked right afterwards.
    add_test(
        NAME custom-luau-firesignal-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/firesignal-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/firesignal_runtime.cmake"
    )

    # The compile defaults docs/COMPILATION.md publishes. Nothing checked
    # them and the -O row drifted to 1 while the code used 2 -- contradicting
    # the prose in the same file. Observed behaviourally, so a mode default
    # quietly overriding one also fails.
    add_test(
        NAME custom-luau-documented-defaults-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/documented-defaults-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/documented_defaults_runtime.cmake"
    )

    # The documentation, run as a test. An audit found FIVE false claims
    # across the docs, none of which changed behaviour -- the binary was
    # right every time and only the description was wrong. A sample corpus
    # never runs the docs and a reverse audit cannot see them.
    add_test(
        NAME custom-luau-documentation-claims-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/documentation_claims.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/documentation-claims-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/documentation_claims_runtime.cmake"
    )

    add_test(
        NAME custom-luau-game-loaded-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/game_loaded.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/game-loaded-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/game_loaded_runtime.cmake"
    )

    # Every flag the parser accepts must appear in --help.
    # --capture-buffer-sweep worked, had a documented section, and was
    # missing from the help text -- invisible to whoever needed it.
    add_test(
        NAME custom-luau-help-covers-parser
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/src/CommandLine.cpp"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/help_covers_parser_runtime.cmake"
    )

    # The examples must actually run. Nothing referenced examples/ at all,
    # so three of six were broken and nothing could say so -- including the
    # one that documented its own invocation, for a flag since removed.
    add_test(
        NAME custom-luau-examples-run
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DEXAMPLES_DIR=${CMAKE_CURRENT_SOURCE_DIR}/examples"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/examples_run_runtime.cmake"
    )

    add_test(
        NAME custom-luau-place-identity-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/place-identity-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/place_identity_runtime.cmake"
    )

    add_test(
        NAME custom-luau-physical-properties-materials-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/physical-properties-materials-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/physical_properties_materials_runtime.cmake"
    )

    # Which datatypes clamp and which do not. Mostly NEGATIVE assertions: almost
    # nothing clamps, and this host was clamping Color3.fromRGB where a client
    # does not -- which made fromRGB disagree with Color3.new about the same
    # channel. An inverted NumberRange, by contrast, IS refused.
    add_test(
        NAME custom-luau-numeric-range-rules-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/numeric-range-rules-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/numeric_range_rules_runtime.cmake"
    )

    # Scheduler semantics. All ten rows already matched a real client -- this
    # pins them. task.spawn is SYNCHRONOUS and task.defer is not, which is an
    # easy thing to "simplify" into one behaviour without any other test noticing.
    add_test(
        NAME custom-luau-task-scheduler-semantics-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/task-scheduler-semantics-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/task_scheduler_semantics_runtime.cmake"
    )

    # Attributes and CollectionService. Attribute NAMES are validated (legal set
    # found by walking every printable ASCII character; the "RBX" prefix is
    # reserved and CASE SENSITIVE) and this host accepted anything. Tag methods
    # accept an OMITTED argument but refuse an explicit nil, and their argument
    # NUMBERING differs between methods. Captured from a real client 2026-08-30.
    add_test(
        NAME custom-luau-attributes-and-tags-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/attributes-and-tags-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/attributes_and_tags_runtime.cmake"
    )

    # Property assignment: nil is accepted for an OPTIONAL datatype property and
    # refused for a REQUIRED one -- this host refused both, so
    # CustomPhysicalProperties could never be cleared once set. CFrame is named
    # "CoordinateFrame" in that message. CurrentPhysicalProperties was missing
    # entirely, and Mass now follows a custom density. Captured 2026-08-30.
    add_test(
        NAME custom-luau-property-assignment-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/property-assignment-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/property_assignment_runtime.cmake"
    )

    # The debugger must be INVISIBLE to the program it debugs. `xdebug` used to be
    # a guest GLOBAL, so a sample could see the debugger API and call it -- and no
    # real client has that global, making it a tamper tell as well. It now lives in
    # the registry. Pins both directions: the guest must not find it by any route,
    # and the debugger must still have it and still see un-tampered host functions.
    add_test(
        NAME custom-luau-debugger-hidden-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debugger-hidden-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/debugger_hidden_runtime.cmake"
    )

    # --envdump-canonical: an env log two DIFFERENT BUILDS can be diffed with.
    # Drops script:line pc=N and replaces pointers with first-seen ordinals, so a
    # rewrite that moves every line still produces a byte-identical log when it did
    # not change behaviour. The test checks both directions: identical when only
    # the layout moved, DIFFERENT when a value changes and when only an object
    # identity changes -- a mode that just blanked the file would pass the first.
    add_test(
        NAME custom-luau-envdump-canonical-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/envdump-canonical-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/envdump_canonical_runtime.cmake"
    )

    # DockWidgetPluginGuiInfo stores seven values and exposes NONE of them, so
    # tostring is the only observable it has and its format is load-bearing.
    # Also pins that an out-of-range size saturates to INT32_MIN rather than
    # wrapping -- the two rules give visibly different numbers.
    add_test(
        NAME custom-luau-dock-widget-info-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dock_widget_info.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/dock-widget-info-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/dock_widget_info_runtime.cmake"
    )

    # CatalogSearchParams: fourteen writable members with FOUR different coercion
    # rules (numbers truncate, strings take a number, booleans take anything truthy,
    # enums refuse all but an enum item). None of them existed here and every write
    # was refused. Also pins the tostring rule where three members are omitted
    # while they hold their default.
    add_test(
        NAME custom-luau-catalog-search-params-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/catalog_search_params.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/catalog-search-params-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/catalog_search_params_runtime.cmake"
    )

    # Content. The host had a generic `new` a client does NOT have and none of
    # the four statics it does -- a tamper tell in both directions, so the fixture
    # asserts Content.new is ABSENT as well as that the four work.
    add_test(
        NAME custom-luau-content-datatype-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/content_datatype.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/content-datatype-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/content_datatype_runtime.cmake"
    )

    # SecurityCapabilities, and Instance.Capabilities on every instance.
    # Capabilities answered `number 0` where a client answers a
    # SecurityCapabilities value with an empty tostring, so typeof() disagreed on a
    # member EVERY Instance has. Measured at real LocalScript level, which is the
    # only level allowed to settle fromCurrent().
    add_test(
        NAME custom-luau-security-capabilities-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/security_capabilities.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/security-capabilities-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/security_capabilities_runtime.cmake"
    )

    # FloatCurveKey and RotationCurveKey, measured against a real client.
    # RotationCurveKey constructed an object with NO members at all -- all five a
    # client exposes answered "not a valid member" -- and FloatCurveKey had the
    # wrong arity, the wrong error sentence, and 0 where a client gives nil for an
    # unset tangent. None of it raised, so nothing stopped and nothing logged; the
    # answers were simply different. The fixture pins values AND error sentences.
    add_test(
        NAME custom-luau-curve-keys-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DEXECUTABLE=$<TARGET_FILE:custom-luau>"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/curve_keys.luau"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/curve-keys-runtime-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/curve_keys_runtime.cmake"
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
