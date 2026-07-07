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
    Source/src/util/log.cpp
    Source/src/util/ptr.cpp
)

# ── Main binary ──────────────────────────────────────────────────────────────
add_executable(elysc
    Source/src/main.cpp
    ${ELYSC_LIB_SOURCES}
)
target_compile_options(elysc PRIVATE -freflection ${ELYSC_WARN_FLAGS})
target_include_directories(elysc PRIVATE Source/include Source/src ${CMAKE_CURRENT_BINARY_DIR}/generated)

# Sanitizers in Debug builds
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    target_compile_options(elysc PRIVATE -fsanitize=address,undefined)
    target_link_options(elysc PRIVATE -fsanitize=address,undefined)
endif()

# ── Tests ────────────────────────────────────────────────────────────────────
enable_testing()

# Build GoogleTest from source to avoid ABI mismatch with system-installed libs.
# We use a vendored copy from Unreal Engine's ShaderConductor; fall back to
# FetchContent if that path doesn't exist.
set(GTEST_SOURCE_DIR
    "$ENV{HOME}/UnrealEngine.nosync/Engine/Source/ThirdParty/ShaderConductor/ShaderConductor/External/googletest"
    CACHE PATH "Path to GoogleTest source tree")

if(EXISTS "${GTEST_SOURCE_DIR}/CMakeLists.txt")
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    add_subdirectory(${GTEST_SOURCE_DIR} ${CMAKE_BINARY_DIR}/_deps/googletest-build EXCLUDE_FROM_ALL)
else()
    find_package(GTest CONFIG QUIET)
    if(NOT GTest_FOUND)
        include(FetchContent)
        FetchContent_Declare(
            googletest
            GIT_REPOSITORY https://github.com/google/googletest.git
            GIT_TAG        v1.15.2
            GIT_SHALLOW    TRUE
        )
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(googletest)
    endif()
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
target_link_libraries(elysc_tests PRIVATE GTest::gtest_main GTest::gmock)

include(GoogleTest)
gtest_discover_tests(elysc_tests)
