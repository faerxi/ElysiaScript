#!/usr/bin/env sh
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build_dir=${BUILD_DIR:-"$repo_root/Build/Optimization"}
cc=${CC:-/opt/homebrew/bin/gcc-16}
cxx=${CXX:-/opt/homebrew/bin/g++-16}
cmake_bin=${CMAKE:-cmake}
clang_format=${CLANG_FORMAT:-clang-format}
clang_tidy=${CLANG_TIDY:-clang-tidy}
git_clang_format=${GIT_CLANG_FORMAT:-git-clang-format}
format_base=${FORMAT_BASE:-main}

[ -x "$cc" ] || { echo "error: GCC 16 C compiler not found at $cc" >&2; exit 1; }
[ -x "$cxx" ] || { echo "error: GCC 16 C++ compiler not found at $cxx" >&2; exit 1; }

cd "$repo_root"

"$git_clang_format" --binary "$clang_format" --diff "$format_base"

CC="$cc" CXX="$cxx" "$cmake_bin" -S "$repo_root" -B "$build_dir" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DELYSC_BUILD_TESTS=ON \
    -DELYSC_ENABLE_SANITIZERS=ON \
    -DELYSC_ENABLE_TSAN=OFF \
    -DELYSC_WARNINGS_AS_ERRORS=ON

# LLVM 22 cannot parse the GCC 16 reflection syntax used by token.hpp and its
# dependants. Analyze the reflection-free translation units until LLVM gains
# compatible syntax support; GCC -Werror still covers every first-party target.
"$clang_tidy" \
    --checks='clang-analyzer-*' \
    --warnings-as-errors='clang-analyzer-*' \
    --removed-arg=-freflection \
    --extra-arg-before=-nostdinc++ \
    --extra-arg=-isystem \
    --extra-arg=/opt/homebrew/include/c++/16 \
    --extra-arg=-isystem \
    --extra-arg=/opt/homebrew/include/c++/16/aarch64-apple-darwin25 \
    --extra-arg=-isystem \
    --extra-arg=/opt/homebrew/include/c++/16/backward \
    -p "$build_dir" \
    "$repo_root/Source/src/diag/source_manager.cpp" \
    "$repo_root/Source/src/diag/diagnostic.cpp"

"$cmake_bin" --build "$build_dir" --target elysc_tests
ctest --test-dir "$build_dir" --output-on-failure
