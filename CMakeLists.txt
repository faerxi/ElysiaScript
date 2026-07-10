cmake_minimum_required(VERSION 4.0)

project(ElysiaScript VERSION 0.1 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ── Warning flags (CONTRIBUTING.md) ─────────────────────────────────────────
set(ELYSC_WARN_FLAGS
    -Wall -Wextra -Wpedantic
    -Wconversion -Wsign-conversion
    -Wshadow -Wnon-virtual-dtor -Wold-style-cast
    -Woverloaded-virtual -Wnull-dereference
)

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
    Source/src/lang/checker/checker.cpp
    # module system
    Source/src/lang/module/module_registry.cpp
    # metaprogramming / DSL expansion
    Source/src/lang/meta/dsl_expander.cpp
    # evaluator
    Source/src/lang/eval/value.cpp
    Source/src/lang/eval/environment.cpp
    Source/src/lang/eval/evaluator.cpp
    Source/src/lang/eval/builtins.cpp
    # driver
    Source/src/driver/runner.cpp
    Source/src/driver/repl.cpp
    # util
    Source/src/util/annot.hpp
    Source/src/util/overload.hpp
)

# ── Main binary ──────────────────────────────────────────────────────────────
add_executable(elysc
    Source/src/main.cpp
    ${ELYSC_LIB_SOURCES}
)
target_compile_options(elysc PRIVATE -freflection ${ELYSC_WARN_FLAGS})
target_include_directories(elysc PRIVATE Source/include Source/src ${CMAKE_CURRENT_BINARY_DIR}/generated)

install(TARGETS elysc RUNTIME DESTINATION bin)

# Sanitizers in Debug builds
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    target_compile_options(elysc PRIVATE -fsanitize=address,undefined)
    target_link_options(elysc PRIVATE -fsanitize=address,undefined)
endif()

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
    ${ELYSC_LIB_SOURCES}
)
target_compile_options(elysc_tests PRIVATE -freflection ${ELYSC_WARN_FLAGS})
target_include_directories(elysc_tests PRIVATE Source/include Source/src ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(elysc_tests PRIVATE GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(elysc_tests)
endif()
