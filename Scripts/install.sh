#!/usr/bin/env sh
set -eu

usage() {
    cat <<'EOF'
Usage: Scripts/install.sh [options]

Build and install ElysiaScript.

Options:
  --build-dir <path>     CMake build directory (default: Build)
  --prefix <path>        Install prefix (default: <build-dir>/install)
  --build-type <type>    CMake build type (default: Release)
  --with-tests           Build tests as well as elysc
  --run-tests            Build and run tests after building
  --compiler <auto|gcc16|system>
                         Compiler selection (default: auto)
  -h, --help             Show this help text

Examples:
  Scripts/install.sh
  Scripts/install.sh --build-dir Build/Mac/Release --prefix ~/.local
  Scripts/install.sh --with-tests --run-tests
EOF
}

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build_dir="Build"
build_type="Release"
with_tests="OFF"
run_tests="OFF"
compiler="auto"
prefix=""

while [ "$#" -gt 0 ]; do
    case "$1" in
        --build-dir)
            [ "$#" -ge 2 ] || { echo "error: --build-dir requires a value" >&2; exit 2; }
            build_dir=$2
            shift 2
            ;;
        --prefix)
            [ "$#" -ge 2 ] || { echo "error: --prefix requires a value" >&2; exit 2; }
            prefix=$2
            shift 2
            ;;
        --build-type)
            [ "$#" -ge 2 ] || { echo "error: --build-type requires a value" >&2; exit 2; }
            build_type=$2
            shift 2
            ;;
        --with-tests)
            with_tests="ON"
            shift
            ;;
        --run-tests)
            with_tests="ON"
            run_tests="ON"
            shift
            ;;
        --compiler)
            [ "$#" -ge 2 ] || { echo "error: --compiler requires a value" >&2; exit 2; }
            compiler=$2
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "error: unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

case "$build_dir" in
    /*) ;;
    *) build_dir="$repo_root/$build_dir" ;;
esac

if [ -z "$prefix" ]; then
    prefix="$build_dir/install"
fi
case "$prefix" in
    /*) ;;
    *) prefix="$repo_root/$prefix" ;;
esac

cmake_args=""
case "$compiler" in
    auto)
        if command -v g++-16 >/dev/null 2>&1 && command -v gcc-16 >/dev/null 2>&1; then
            cmake_args="$cmake_args -DCMAKE_C_COMPILER=$(command -v gcc-16) -DCMAKE_CXX_COMPILER=$(command -v g++-16)"
        elif [ -x /opt/homebrew/bin/g++-16 ] && [ -x /opt/homebrew/bin/gcc-16 ]; then
            cmake_args="$cmake_args -DCMAKE_C_COMPILER=/opt/homebrew/bin/gcc-16 -DCMAKE_CXX_COMPILER=/opt/homebrew/bin/g++-16"
        fi
        ;;
    gcc16)
        cc=${CC:-/opt/homebrew/bin/gcc-16}
        cxx=${CXX:-/opt/homebrew/bin/g++-16}
        [ -x "$cc" ] || { echo "error: GCC 16 C compiler not found at $cc" >&2; exit 1; }
        [ -x "$cxx" ] || { echo "error: GCC 16 C++ compiler not found at $cxx" >&2; exit 1; }
        cmake_args="$cmake_args -DCMAKE_C_COMPILER=$cc -DCMAKE_CXX_COMPILER=$cxx"
        ;;
    system)
        ;;
    *)
        echo "error: unknown compiler mode: $compiler" >&2
        exit 2
        ;;
esac

if [ -f "$repo_root/.gitmodules" ] && command -v git >/dev/null 2>&1; then
    git -C "$repo_root" submodule update --init --recursive
fi

cmake -S "$repo_root" -B "$build_dir" \
    -DCMAKE_BUILD_TYPE="$build_type" \
    -DCMAKE_INSTALL_PREFIX="$prefix" \
    -DELYSC_BUILD_TESTS="$with_tests" \
    $cmake_args

cmake --build "$build_dir" --target elysc

if [ "$with_tests" = "ON" ]; then
    cmake --build "$build_dir" --target elysc_tests
fi

if [ "$run_tests" = "ON" ]; then
    "$build_dir/elysc_tests" --gtest_brief=1
fi

cmake --install "$build_dir"
printf 'elysc installed to %s/bin/elysc\n' "$prefix"
