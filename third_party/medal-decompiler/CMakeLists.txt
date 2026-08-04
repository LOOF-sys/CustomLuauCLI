cmake_minimum_required(VERSION 3.25)

project(
    medal_decompiler
    VERSION 2.0.0
    DESCRIPTION "Safe C++20 Lua 5.1 and Luau bytecode decompiler"
    LANGUAGES CXX
)

include(GNUInstallDirs)
include(CTest)
include(CMakePackageConfigHelpers)
include(cmake/MedalWarnings.cmake)

set_property(GLOBAL PROPERTY USE_FOLDERS ON)

option(MEDAL_BUILD_CLI "Build the medal command-line client" ON)
option(MEDAL_BUILD_SERVER "Build the local HTTP decompiler server" ON)
option(MEDAL_BUILD_TESTS "Build unit and integration tests" ON)
option(MEDAL_BUILD_EXAMPLES "Build C++ API examples" OFF)
option(MEDAL_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(MEDAL_STATIC_CRT "Use the static MSVC runtime (/MT)" OFF)

set(
    MEDAL_INSTALL_CMAKEDIR
    "${CMAKE_INSTALL_LIBDIR}/cmake/medal_decompiler"
    CACHE STRING
    "Install location for medal_decompiler CMake package files"
)

if(MSVC AND MEDAL_STATIC_CRT)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_library(medal_decompiler STATIC
    src/decompiler.cpp
    src/format.cpp
    src/lua51_parser.cpp
    src/luau_parser.cpp
    src/emitter.cpp
)
add_library(medal::decompiler ALIAS medal_decompiler)

set_target_properties(medal_decompiler PROPERTIES
    CXX_EXTENSIONS OFF
    EXPORT_NAME decompiler
    FOLDER "Medal/Libraries"
)

target_compile_features(medal_decompiler PUBLIC cxx_std_20)
target_include_directories(medal_decompiler
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(medal_decompiler PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>
)
medal_enable_warnings(medal_decompiler)

if(MEDAL_BUILD_CLI)
    add_executable(medal src/cli.cpp)
    target_link_libraries(medal PRIVATE medal::decompiler)
    target_compile_features(medal PRIVATE cxx_std_20)
    set_target_properties(medal PROPERTIES CXX_EXTENSIONS OFF FOLDER "Medal/Applications")
    medal_enable_warnings(medal)
endif()

if(MEDAL_BUILD_SERVER)
    find_package(Threads REQUIRED)
    add_executable(medal-server src/server.cpp)
    target_link_libraries(medal-server PRIVATE medal::decompiler Threads::Threads)
    target_compile_features(medal-server PRIVATE cxx_std_20)
    set_target_properties(medal-server PROPERTIES CXX_EXTENSIONS OFF FOLDER "Medal/Applications")
    if(WIN32)
        target_link_libraries(medal-server PRIVATE ws2_32)
    endif()
    medal_enable_warnings(medal-server)
endif()

if(MEDAL_BUILD_EXAMPLES)
    add_executable(medal-library-example examples/library_example.cpp)
    target_link_libraries(medal-library-example PRIVATE medal::decompiler)
    target_compile_features(medal-library-example PRIVATE cxx_std_20)
    set_target_properties(medal-library-example PROPERTIES CXX_EXTENSIONS OFF FOLDER "Medal/Examples")
    medal_enable_warnings(medal-library-example)
endif()

if(BUILD_TESTING AND MEDAL_BUILD_TESTS)
    add_executable(medal-tests tests/tests.cpp)
    target_link_libraries(medal-tests PRIVATE medal::decompiler)
    target_compile_features(medal-tests PRIVATE cxx_std_20)
    set_target_properties(medal-tests PROPERTIES CXX_EXTENSIONS OFF FOLDER "Medal/Tests")
    medal_enable_warnings(medal-tests)
    add_test(NAME medal-tests COMMAND medal-tests)

    if(TARGET medal-server)
        find_package(Python3 COMPONENTS Interpreter QUIET)
        if(Python3_Interpreter_FOUND)
            add_test(
                NAME medal-server-e2e
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/server_e2e.py"
                        "$<TARGET_FILE:medal-server>"
            )
            set_tests_properties(medal-server-e2e PROPERTIES TIMEOUT 15)
        endif()
    endif()
endif()

configure_package_config_file(
    cmake/medal_decompilerConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/medal_decompilerConfig.cmake"
    INSTALL_DESTINATION "${MEDAL_INSTALL_CMAKEDIR}"
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/medal_decompilerConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion
)

install(TARGETS medal_decompiler
    EXPORT medal_decompiler_targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
if(TARGET medal)
    install(TARGETS medal RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
if(TARGET medal-server)
    install(TARGETS medal-server RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT medal_decompiler_targets
    FILE medal_decompiler_targets.cmake
    NAMESPACE medal::
    DESTINATION "${MEDAL_INSTALL_CMAKEDIR}"
)
install(
    FILES
        "${CMAKE_CURRENT_BINARY_DIR}/medal_decompilerConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/medal_decompilerConfigVersion.cmake"
    DESTINATION "${MEDAL_INSTALL_CMAKEDIR}"
)
install(
    FILES
        README.md
        LICENSE.txt
        CREDITS.md
        PORTING_NOTES.md
        SECURITY.md
        VALIDATION.md
    DESTINATION "${CMAKE_INSTALL_DOCDIR}"
)
