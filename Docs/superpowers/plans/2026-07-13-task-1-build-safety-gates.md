# Task 1 Build Safety Gates Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Apply warnings and the selected sanitizer mode to both `elysc` and `elysc_tests`, and provide a reproducible GCC 16 local verification script.

**Architecture:** A single `elysc_project_options` interface target owns reflection, warning, warning-as-error, and sanitizer flags. Both first-party targets link it. `Scripts/check.sh` configures with Homebrew GCC 16, checks formatting and static diagnostics, builds the sanitizer-enabled tests, and runs CTest. GitHub Actions remains deferred because no compatible runner is confirmed.

**Tech Stack:** CMake 4, Homebrew GCC 16, Homebrew LLVM 22 (`clang-format`, `clang-tidy`), POSIX shell, GoogleTest/CTest.

---

### Task 1: Define reusable project options

**Files:**
- Create: `cmake/ElysiaOptions.cmake`
- Modify: `CMakeLists.txt:8-14,72-86,125-134`

- [ ] **Step 1: Record the current missing test sanitizer**

Run:

```sh
cmake -S . -B Build/Optimization-Before \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_COMPILER=/opt/homebrew/bin/gcc-16 \
  -DCMAKE_CXX_COMPILER=/opt/homebrew/bin/g++-16 \
  -DELYSC_BUILD_TESTS=ON
cmake --build Build/Optimization-Before --target elysc_tests --verbose
```

Expected: the `elysc_tests` compile and link commands do not contain
`-fsanitize=address,undefined`.

- [ ] **Step 2: Add the project-options interface**

Create `cmake/ElysiaOptions.cmake`:

```cmake
include_guard(GLOBAL)

option(ELYSC_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(ELYSC_ENABLE_TSAN "Enable ThreadSanitizer" OFF)
option(ELYSC_WARNINGS_AS_ERRORS "Treat first-party warnings as errors" OFF)

if(ELYSC_ENABLE_SANITIZERS AND ELYSC_ENABLE_TSAN)
    message(FATAL_ERROR
        "ELYSC_ENABLE_SANITIZERS and ELYSC_ENABLE_TSAN are mutually exclusive")
endif()

add_library(elysc_project_options INTERFACE)

target_compile_options(elysc_project_options INTERFACE
    -freflection
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wsign-conversion
    -Wshadow
    -Wnon-virtual-dtor
    -Wold-style-cast
    -Woverloaded-virtual
    -Wnull-dereference
)

if(ELYSC_WARNINGS_AS_ERRORS)
    target_compile_options(elysc_project_options INTERFACE -Werror)
endif()

if(ELYSC_ENABLE_SANITIZERS)
    target_compile_options(elysc_project_options INTERFACE
        -fsanitize=address,undefined
        -fno-omit-frame-pointer)
    target_link_options(elysc_project_options INTERFACE
        -fsanitize=address,undefined
        -fno-omit-frame-pointer)
elseif(ELYSC_ENABLE_TSAN)
    target_compile_options(elysc_project_options INTERFACE
        -fsanitize=thread
        -fno-omit-frame-pointer)
    target_link_options(elysc_project_options INTERFACE
        -fsanitize=thread
        -fno-omit-frame-pointer)
endif()
```

- [ ] **Step 3: Link project options to every first-party target**

In `CMakeLists.txt`, remove `ELYSC_WARN_FLAGS`, the per-target
`target_compile_options(... -freflection ...)` calls, and the Debug-only
sanitizer block. Add:

```cmake
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(ElysiaOptions)
```

Then link the interface alongside each target's existing dependencies:

```cmake
target_link_libraries(elysc PRIVATE elysc_project_options)
```

```cmake
target_link_libraries(elysc_tests PRIVATE
    elysc_project_options
    GTest::gtest_main)
```

- [ ] **Step 4: Verify incompatible modes fail at configure time**

Run:

```sh
CC=/opt/homebrew/bin/gcc-16 CXX=/opt/homebrew/bin/g++-16 \
cmake -S . -B Build/Optimization-Invalid \
  -DELYSC_ENABLE_SANITIZERS=ON \
  -DELYSC_ENABLE_TSAN=ON
```

Expected: configuration fails with
`ELYSC_ENABLE_SANITIZERS and ELYSC_ENABLE_TSAN are mutually exclusive`.

- [ ] **Step 5: Verify GCC 16 sanitizer flags reach tests**

Run:

```sh
CC=/opt/homebrew/bin/gcc-16 CXX=/opt/homebrew/bin/g++-16 \
cmake -S . -B Build/Optimization \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DELYSC_BUILD_TESTS=ON \
  -DELYSC_ENABLE_SANITIZERS=ON \
  -DELYSC_ENABLE_TSAN=OFF \
  -DELYSC_WARNINGS_AS_ERRORS=ON
cmake --build Build/Optimization --target elysc_tests --verbose
```

Expected: test compilation and linking contain
`-fsanitize=address,undefined` and `-fno-omit-frame-pointer`.

- [ ] **Step 6: Run the sanitizer-enabled baseline**

Run:

```sh
ctest --test-dir Build/Optimization --output-on-failure
```

Expected: all 935 existing tests pass without sanitizer diagnostics.

### Task 2: Add the local verification entry point

**Files:**
- Create: `Scripts/check.sh`
- Verify unchanged: `.gitignore`

- [ ] **Step 1: Add the GCC 16 verification script**

Create `Scripts/check.sh`:

```sh
#!/usr/bin/env sh
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build_dir=${BUILD_DIR:-"$repo_root/Build/Optimization"}
cc=${CC:-/opt/homebrew/bin/gcc-16}
cxx=${CXX:-/opt/homebrew/bin/g++-16}
cmake_bin=${CMAKE:-cmake}
clang_format=${CLANG_FORMAT:-clang-format}
clang_tidy=${CLANG_TIDY:-clang-tidy}

[ -x "$cc" ] || { echo "error: GCC 16 C compiler not found at $cc" >&2; exit 1; }
[ -x "$cxx" ] || { echo "error: GCC 16 C++ compiler not found at $cxx" >&2; exit 1; }

cd "$repo_root"

git ls-files '*.cpp' '*.hpp' '*.h' |
    while IFS= read -r file; do
        case "$file" in
            ThirdParty/*|Build/*) continue ;;
        esac
        "$clang_format" --dry-run --Werror "$file"
    done

CC="$cc" CXX="$cxx" "$cmake_bin" -S "$repo_root" -B "$build_dir" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DELYSC_BUILD_TESTS=ON \
    -DELYSC_ENABLE_SANITIZERS=ON \
    -DELYSC_ENABLE_TSAN=OFF \
    -DELYSC_WARNINGS_AS_ERRORS=ON

git ls-files 'Source/src/*.cpp' 'Source/src/**/*.cpp' |
    while IFS= read -r file; do
        "$clang_tidy" -p "$build_dir" "$repo_root/$file"
    done

"$cmake_bin" --build "$build_dir" --target elysc_tests
ctest --test-dir "$build_dir" --output-on-failure
```

The configure step intentionally precedes `clang-tidy`: a fresh checkout has
no compilation database, and static analysis cannot reliably resolve generated
headers or GCC 16 reflection flags without it.

- [ ] **Step 2: Make the script executable and run it**

Run:

```sh
chmod +x Scripts/check.sh
CC=/opt/homebrew/bin/gcc-16 \
CXX=/opt/homebrew/bin/g++-16 \
BUILD_DIR=Build/Optimization \
Scripts/check.sh
```

Expected: formatting, configure, clang-tidy, build, and all tests pass.

- [ ] **Step 3: Prove the sanitizer gate detects an injected defect**

Temporarily add this test to `Source/tests/test_eval.cpp`:

```cpp
TEST(SanitizerProbe, DetectsStackBufferOverflow)
{
    volatile int index = 1;
    int values[1] = {0};
    values[index] = 1;
}
```

Build and run only the probe:

```sh
cmake --build Build/Optimization --target elysc_tests
Build/Optimization/elysc_tests \
  --gtest_filter=SanitizerProbe.DetectsStackBufferOverflow
```

Expected: the process fails and AddressSanitizer reports a stack buffer
overflow. Remove the probe immediately, rebuild, and rerun CTest.

- [ ] **Step 4: Confirm CI remains deferred**

Run:

```sh
git status --short
```

Expected: there is no `.github/workflows/ci.yml` change. `.github/` remains
ignored until a compatible online runner and its labels are confirmed.

### Task 3: Final Task 1 verification

**Files:**
- Verify: `CMakeLists.txt`
- Verify: `cmake/ElysiaOptions.cmake`
- Verify: `Scripts/check.sh`

- [ ] **Step 1: Run the complete local gate from a clean build directory**

Run:

```sh
CC=/opt/homebrew/bin/gcc-16 \
CXX=/opt/homebrew/bin/g++-16 \
BUILD_DIR=Build/Optimization-Final \
Scripts/check.sh
```

Expected: all checks pass and CTest reports 935 passing tests.

- [ ] **Step 2: Commit the complete Task 1 gate**

```sh
git add CMakeLists.txt cmake/ElysiaOptions.cmake Scripts/check.sh
git commit -m "build: enforce warnings and sanitizers for all targets"
```

- [ ] **Step 3: Inspect the final diff and repository state**

Run:

```sh
git diff main...HEAD --check
git status --short --branch
```

Expected: no whitespace errors and no uncommitted probe or generated build
artifacts.
