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
npm_bin=${NPM:-npm}

[ -x "$cc" ] || { echo "error: GCC 16 C compiler not found at $cc" >&2; exit 1; }
[ -x "$cxx" ] || { echo "error: GCC 16 C++ compiler not found at $cxx" >&2; exit 1; }

cd "$repo_root"

format_paths=$(git diff --name-only --diff-filter=ACMR "$format_base" -- \
    '*.c' '*.cc' '*.cpp' '*.cxx' '*.h' '*.hh' '*.hpp' '*.hxx')
if [ -n "$format_paths" ]; then
    # shellcheck disable=SC2086 # paths come from git and are intentionally split line-by-line.
    "$git_clang_format" --binary "$clang_format" --diff "$format_base" -- $format_paths
fi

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

"$cmake_bin" --build "$build_dir" --target elysc elysc_tests
ctest --test-dir "$build_dir" --output-on-failure

fuzz_build_dir=${FUZZ_BUILD_DIR:-"$repo_root/Build/Fuzz"}
CC="$cc" CXX="$cxx" "$cmake_bin" -S "$repo_root" -B "$fuzz_build_dir" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DELYSC_BUILD_TESTS=OFF \
    -DELYSC_BUILD_FUZZERS=ON \
    -DELYSC_USE_LIBFUZZER=OFF
"$cmake_bin" --build "$fuzz_build_dir" --target fuzz_lexer_parser fuzz_module_manifest
"$fuzz_build_dir/fuzz_lexer_parser" "$repo_root"/Source/fuzz/corpus/lexer_parser/*
"$fuzz_build_dir/fuzz_module_manifest" "$repo_root"/Source/fuzz/corpus/module_manifest/*

"$npm_bin" --prefix "$repo_root/Tools/VSCode" ci
"$npm_bin" --prefix "$repo_root/Tools/VSCode" run compile
"$npm_bin" --prefix "$repo_root/Tools/VSCode" run lint
"$npm_bin" --prefix "$repo_root/Tools/VSCode" test
"$npm_bin" --prefix "$repo_root/Tools/VSCode" run audit
