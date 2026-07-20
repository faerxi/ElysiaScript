# ElysiaScript

See [language specification](Docs/LANGUAGE.md) for the language reference.

## Requirements

- CMake 4.0 or newer
- GCC 16 with C++26 reflection support
- Git, for initializing the GoogleTest submodule when building tests
- Node.js and npm, only if you want to build the VS Code extension in `Tools/VSCode`

On macOS with Homebrew GCC, the expected compiler paths are usually:

```sh
/opt/homebrew/bin/gcc-16
/opt/homebrew/bin/g++-16
```

## Build And Install

Clone with submodules, or initialize them after cloning:

```sh
git submodule update --init --recursive
```

The recommended installer builds `elysc` and installs it under the build directory by default:

```sh
Scripts/install.sh
```

By default this uses `Build` as the CMake build directory and installs to `Build/install/bin/elysc`.
Use `--build-dir` and `--prefix` to choose explicit locations:

```sh
Scripts/install.sh --build-dir Build/Mac/Release --prefix ~/.local
```

To build and run the C++ test suite during installation:

```sh
Scripts/install.sh --with-tests --run-tests
```

If GCC 16 is not on `PATH`, force the Homebrew-style compiler paths:

```sh
Scripts/install.sh --compiler gcc16
```

## Manual CMake Build

```sh
cmake -S . -B Build/Mac/Debug \
	-DCMAKE_BUILD_TYPE=Debug \
	-DCMAKE_C_COMPILER=/opt/homebrew/bin/gcc-16 \
	-DCMAKE_CXX_COMPILER=/opt/homebrew/bin/g++-16
cmake --build Build/Mac/Debug --target elysc
```

Run a file with:

```sh
Build/Mac/Debug/elysc Examples/01_basics.ely
```

## Verification

The local project gate configures GCC 16, runs format/static-analysis checks, builds
`elysc` and `elysc_tests` with ASan/UBSan, runs CTest, smoke-tests the standalone fuzz
drivers, and verifies the VS Code extension:

```sh
Scripts/check.sh
```

Run sanitizer checks directly with:

```sh
Scripts/sancheck.sh
```

Pipeline requirements and CI runner expectations are documented in
[Docs/PIPELINE.md](Docs/PIPELINE.md).

Useful environment overrides include `CC`, `CXX`, `CMAKE`, `BUILD_DIR`,
`FUZZ_BUILD_DIR`, `CLANG_FORMAT`, `CLANG_TIDY`, and `NPM`.

For a narrower C++ loop:

```sh
cmake --build Build/Optimization --target elysc elysc_tests
ctest --test-dir Build/Optimization -j 8 --output-on-failure
```

To verify sanitizer linkage explicitly, configure with `-DELYSC_ENABLE_SANITIZERS=ON`
and build `elysc_tests` with `--verbose`; the test link command should contain
`-fsanitize=address,undefined -fno-omit-frame-pointer`.

## Examples

The `Examples` directory contains small executable language samples. After building, check them
with:

```sh
for file in Examples/*.ely; do
	Build/install/bin/elysc "$file"
done
```

## VS Code Extension

The VS Code extension lives in `Tools/VSCode`:

```sh
cd Tools/VSCode
npm install
npm run compile
npm run lint
npm test
npm run audit
```
