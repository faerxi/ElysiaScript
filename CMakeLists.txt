cmake_minimum_required(VERSION 4.0)

project(ElysiaScript VERSION 0.3 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Threads REQUIRED)
option(ELYSC_BUILD_FUZZERS "Build libFuzzer fuzz targets" OFF)
option(ELYSC_USE_LIBFUZZER "Build fuzz targets with libFuzzer entry point" OFF)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(ElysiaOptions)

# ── Standard library sources ─────────────────────────────────────────────────
set(ELYSC_STDLIB_SOURCE_FILES
    Source/stdlib/Core.ely
    Source/stdlib/OS.ely
    Source/stdlib/OS/Shell.ely
    Source/stdlib/Collections/Query.ely
    Source/stdlib/Concurrency.ely
    Source/stdlib/Std/Macros.ely
)
foreach(ELYSC_STDLIB_SOURCE_FILE IN LISTS ELYSC_STDLIB_SOURCE_FILES)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/${ELYSC_STDLIB_SOURCE_FILE}")
endforeach()

# ── Standard intrinsic sources ───────────────────────────────────────────────
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/Source/stdlib/Core.ely" ELYSC_CORE_SOURCE)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/Source/stdlib/OS.ely" ELYSC_OS_SOURCE)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/Source/stdlib/OS/Shell.ely" ELYSC_OS_SHELL_SOURCE)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/Source/stdlib/Collections/Query.ely"
    ELYSC_COLLECTIONS_QUERY_SOURCE)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/Source/stdlib/Concurrency.ely" ELYSC_CONCURRENCY_SOURCE)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated/lang/eval")
set(ELYSC_STANDARD_INTRINSIC_HEADER
"#pragma once

#include <array>
#include <string_view>

namespace elysc
{
struct StandardIntrinsicSource
{
    std::string_view module;
    std::string_view filename;
    std::string_view source;
};

inline constexpr std::array<StandardIntrinsicSource, 5> standard_intrinsic_sources{{
    {\"Core\", \"Core.ely\", R\"elysc(${ELYSC_CORE_SOURCE})elysc\"},
    {\"OS\", \"OS.ely\", R\"elysc(${ELYSC_OS_SOURCE})elysc\"},
    {\"OS.Shell\", \"OS/Shell.ely\", R\"elysc(${ELYSC_OS_SHELL_SOURCE})elysc\"},
    {\"Collections.Query\", \"Collections/Query.ely\", R\"elysc(${ELYSC_COLLECTIONS_QUERY_SOURCE})elysc\"},
    {\"Concurrency\", \"Concurrency.ely\", R\"elysc(${ELYSC_CONCURRENCY_SOURCE})elysc\"},
}};
} // namespace elysc
")
file(CONFIGURE
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/lang/eval/standard_intrinsic_sources.hpp"
    CONTENT "${ELYSC_STANDARD_INTRINSIC_HEADER}"
    @ONLY)

# ── Standard library macro sources ───────────────────────────────────────────
set(ELYSC_STANDARD_MACROS_FILE "${CMAKE_CURRENT_SOURCE_DIR}/Source/stdlib/Std/Macros.ely")
file(READ "${ELYSC_STANDARD_MACROS_FILE}" ELYSC_STANDARD_MACROS_SOURCE)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated/lang/meta")
configure_file(
    Source/src/lang/meta/standard_macros_source.hpp.in
    "${CMAKE_CURRENT_BINARY_DIR}/generated/lang/meta/standard_macros_source.hpp"
    @ONLY)

# ── Library sources (shared between elysc binary and test binary) ────────────
set(ELYSC_LIB_SOURCES
    # diagnostics
    Source/src/diag/source_manager.cpp
    Source/src/diag/diagnostic.cpp
    # lexer
    Source/src/lang/lexer/lexer.cpp
    # AST
    Source/src/lang/ast/node.cpp
    Source/src/lang/ast/printer.cpp
    # parser
    Source/src/lang/parser/parser.cpp
    Source/src/lang/parser/pratt_helper.hpp
    # type system
    Source/src/lang/types/type_info.cpp
    # type checker
    Source/src/lang/checker/checker_core.cpp
    Source/src/lang/checker/checker_calls.cpp
    Source/src/lang/checker/checker_modules.cpp
    Source/src/lang/checker/checker_types.cpp
    # module system
    Source/src/lang/module/module_loader.cpp
    Source/src/lang/module/module_registry.cpp
    Source/src/lang/module/module_runtime.cpp
    # metaprogramming / DSL expansion
    Source/src/lang/meta/dsl_expander.cpp
    # evaluator
    Source/src/lang/eval/value.cpp
    Source/src/lang/eval/environment.cpp
    Source/src/lang/eval/environment_domain.cpp
    Source/src/lang/eval/evaluator_core.cpp
    Source/src/lang/eval/evaluator_async.cpp
    Source/src/lang/eval/evaluator_calls.cpp
    Source/src/lang/eval/evaluator_modules.cpp
    Source/src/lang/eval/builtins.cpp
    Source/src/lang/eval/intrinsic_registry.cpp
    # driver
    Source/src/driver/cli_options.cpp
    Source/src/driver/runner.cpp
    Source/src/driver/repl.cpp
    # platform
    Source/src/platform/process_posix.cpp
    Source/src/platform/sandbox_fs_posix.cpp
    # runtime host boundary
    Source/src/runtime/host_capabilities.cpp
)

# ── Core library ─────────────────────────────────────────────────────────────
add_library(elysc_lib STATIC
    ${ELYSC_LIB_SOURCES}
)
target_include_directories(elysc_lib PUBLIC
    Source/src
    ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(elysc_lib PUBLIC elysc_project_options Threads::Threads)

# ── Main binary ──────────────────────────────────────────────────────────────
add_executable(elysc
    Source/src/main.cpp
)
target_link_libraries(elysc PRIVATE elysc_lib)

install(TARGETS elysc RUNTIME DESTINATION bin)

# ── Tests ────────────────────────────────────────────────────────────────────
option(ELYSC_BUILD_TESTS "Build ElysiaScript unit tests" ON)

if(ELYSC_BUILD_TESTS)
enable_testing()

# Build GoogleTest with the active compiler by default to avoid C++ standard-library
# ABI mismatches on macOS. Prefer the repository submodule when present so local
# test builds do not block on FetchContent. System/package-manager GTest is opt-in.
set(ELYSC_DEFAULT_GTEST_SOURCE_DIR "")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/googletest/CMakeLists.txt")
    set(ELYSC_DEFAULT_GTEST_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/googletest")
endif()

set(ELYSC_GTEST_SOURCE_DIR "${ELYSC_DEFAULT_GTEST_SOURCE_DIR}" CACHE PATH "Optional path to a local GoogleTest source tree")
option(ELYSC_USE_SYSTEM_GTEST "Use an installed GTest package instead of FetchContent" OFF)
if(NOT ELYSC_USE_SYSTEM_GTEST AND NOT ELYSC_GTEST_SOURCE_DIR AND ELYSC_DEFAULT_GTEST_SOURCE_DIR)
    set(ELYSC_GTEST_SOURCE_DIR "${ELYSC_DEFAULT_GTEST_SOURCE_DIR}" CACHE PATH "Optional path to a local GoogleTest source tree" FORCE)
endif()

if(ELYSC_GTEST_SOURCE_DIR AND EXISTS "${ELYSC_GTEST_SOURCE_DIR}/CMakeLists.txt")
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    add_subdirectory(${ELYSC_GTEST_SOURCE_DIR} ${CMAKE_BINARY_DIR}/_deps/googletest-build EXCLUDE_FROM_ALL)
elseif(ELYSC_USE_SYSTEM_GTEST)
    find_package(GTest CONFIG REQUIRED)
else()
    include(FetchContent)
    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.17.0.tar.gz
        URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
    )
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
endif()

add_executable(elysc_tests
    Source/tests/test_lexer.cpp
    Source/tests/test_parser.cpp
    Source/tests/test_eval.cpp
    Source/tests/test_checker.cpp
    Source/tests/test_module_loader.cpp
    Source/tests/test_platform.cpp
    Source/tests/test_host_capabilities.cpp
    Source/tests/test_runtime_lifecycle.cpp
    Source/tests/test_runner.cpp
)
target_include_directories(elysc_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source/tests)
target_link_libraries(elysc_tests PRIVATE
    elysc_lib
    GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(elysc_tests)
endif()

if(ELYSC_BUILD_FUZZERS)
    if(ELYSC_USE_LIBFUZZER AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "ELYSC_USE_LIBFUZZER requires a Clang compiler with libFuzzer support")
    endif()

    add_executable(fuzz_lexer_parser Source/fuzz/fuzz_lexer_parser.cpp)
    target_link_libraries(fuzz_lexer_parser PRIVATE elysc_lib)

    add_executable(fuzz_module_manifest Source/fuzz/fuzz_module_manifest.cpp)
    target_link_libraries(fuzz_module_manifest PRIVATE elysc_lib)

    if(ELYSC_USE_LIBFUZZER)
        target_compile_options(fuzz_lexer_parser PRIVATE -fsanitize=fuzzer,address,undefined)
        target_link_options(fuzz_lexer_parser PRIVATE -fsanitize=fuzzer,address,undefined)
        target_compile_options(fuzz_module_manifest PRIVATE -fsanitize=fuzzer,address,undefined)
        target_link_options(fuzz_module_manifest PRIVATE -fsanitize=fuzzer,address,undefined)
    else()
        target_compile_definitions(fuzz_lexer_parser PRIVATE ELYSC_STANDALONE_FUZZ_DRIVER=1)
        target_compile_definitions(fuzz_module_manifest PRIVATE ELYSC_STANDALONE_FUZZ_DRIVER=1)
    endif()
endif()
