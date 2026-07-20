# Build And Verification Pipeline

ElysiaScript requires GCC 16 with C++26 reflection support and CMake 4.0 or newer.
AppleClang and current LLVM-based clang-tidy builds do not compile the full reflection
surface, so local and CI C++ jobs must use a GCC 16 toolchain.

## Local Gates

Run the full local project gate with:

```sh
Scripts/check.sh
```

This performs the format diff check, configures with GCC 16, runs clang-tidy on the
reflection-free translation units, builds `elysc` and `elysc_tests`, runs CTest, smoke
tests the standalone fuzz drivers, and verifies the VS Code extension.

Run the sanitizer gate with:

```sh
Scripts/sancheck.sh
```

SanCheck treats ASan/UBSan as the local required sanitizer pass. It also configures a
separate TSan build and verifies that `-fsanitize=thread` reaches `elysc` and
`elysc_tests`. On macOS arm64 with Homebrew GCC 16, TSan may fail at link time with
missing `___tsan_*` runtime symbols; that is a local toolchain/runtime limitation, not a
CMake wiring failure. Set `ELYSC_REQUIRE_TSAN=1` on a runner with a working TSan runtime
to make TSan build or test failures fatal.

Useful overrides:

```sh
CC=/path/to/gcc-16 \
CXX=/path/to/g++-16 \
CMAKE=/path/to/cmake \
BUILD_DIR=Build/Optimization \
ASAN_BUILD_DIR=Build/SanitizeProbe \
TSAN_BUILD_DIR=Build/TSanProbe \
Scripts/sancheck.sh
```

## CI Requirements

C++ CI must run on a confirmed online runner that provides:

- GCC 16 C and C++ compilers with C++26 reflection support
- CMake 4.0 or newer
- a working ASan/UBSan runtime
- a working TSan runtime for the independent TSan job
- repository access to the GoogleTest submodule

Do not bind a required C++ workflow to `ubuntu-latest` or another generic image unless
that image is known to provide this toolchain. If no runner is available, keep the C++
gate documented through `Scripts/check.sh` and `Scripts/sancheck.sh` instead of adding a
permanently queued required check.

The intended CI split is:

- ASan+UBSan C++ job: `-DELYSC_ENABLE_SANITIZERS=ON -DELYSC_ENABLE_TSAN=OFF`
- TSan C++ job: `-DELYSC_ENABLE_SANITIZERS=OFF -DELYSC_ENABLE_TSAN=ON`
- Node job for `Tools/VSCode`: `npm ci`, `npm test`, `npm run lint`, `npm run build`, and `npm run audit`