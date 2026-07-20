#!/usr/bin/env sh
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cc=${CC:-/opt/homebrew/bin/gcc-16}
cxx=${CXX:-/opt/homebrew/bin/g++-16}
cmake_bin=${CMAKE:-cmake}
asan_build_dir=${ASAN_BUILD_DIR:-"$repo_root/Build/SanitizeProbe"}
tsan_build_dir=${TSAN_BUILD_DIR:-"$repo_root/Build/TSanProbe"}
require_tsan=${ELYSC_REQUIRE_TSAN:-0}

[ -x "$cc" ] || { echo "error: GCC 16 C compiler not found at $cc" >&2; exit 1; }
[ -x "$cxx" ] || { echo "error: GCC 16 C++ compiler not found at $cxx" >&2; exit 1; }

cd "$repo_root"

echo "==> ASan/UBSan build and CTest"
CC="$cc" CXX="$cxx" "$cmake_bin" -S "$repo_root" -B "$asan_build_dir" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DELYSC_BUILD_TESTS=ON \
    -DELYSC_ENABLE_SANITIZERS=ON \
    -DELYSC_ENABLE_TSAN=OFF \
    -DELYSC_WARNINGS_AS_ERRORS=OFF
"$cmake_bin" --build "$asan_build_dir" --target elysc elysc_tests
ctest --test-dir "$asan_build_dir" -j 8 --output-on-failure --quiet

echo "==> TSan build probe"
CC="$cc" CXX="$cxx" "$cmake_bin" -S "$repo_root" -B "$tsan_build_dir" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DELYSC_BUILD_TESTS=ON \
    -DELYSC_ENABLE_SANITIZERS=OFF \
    -DELYSC_ENABLE_TSAN=ON \
    -DELYSC_WARNINGS_AS_ERRORS=OFF

tsan_log="$tsan_build_dir/tsan-build.log"
if "$cmake_bin" --build "$tsan_build_dir" --target elysc elysc_tests >"$tsan_log" 2>&1; then
    ctest --test-dir "$tsan_build_dir" -j 8 --output-on-failure --quiet
else
    if grep -q '___tsan_' "$tsan_log"; then
        echo "warning: TSan instrumentation flags are wired, but this toolchain cannot link the TSan runtime." >&2
        echo "warning: use a GCC 16/CMake 4 runner with a working ThreadSanitizer runtime, or set ELYSC_REQUIRE_TSAN=1 in CI to make this fatal." >&2
        if [ "$require_tsan" = "1" ]; then
            cat "$tsan_log" >&2
            exit 1
        fi
    else
        cat "$tsan_log" >&2
        exit 1
    fi
fi