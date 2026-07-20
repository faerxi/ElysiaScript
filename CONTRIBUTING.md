# Code Convention

## Toolchain and Build Baseline
- **Compiler**: GCC 16
- **Language standard**: C++26 (`-std=c++26`)
- **Primary goals**: readability, correctness, maintainability, modern C++ idioms

### Recommended warning flags
Use at minimum:
- `-Wall -Wextra -Wpedantic`
- `-Wconversion -Wsign-conversion`
- `-Wshadow -Wnon-virtual-dtor -Wold-style-cast`
- `-Woverloaded-virtual -Wnull-dereference`

Treat warnings as errors in CI:
- `-Werror`

### Build profiles
- **Debug/local gate**: ASan + UBSan enabled with frame pointers
- **Thread-safety gate**: TSan enabled in a separate build, never mixed with ASan/UBSan
- **Release**: optimized (`-O3`) and optionally LTO

### CMake test dependency
GoogleTest is tracked as a repository submodule at `ThirdParty/googletest` and built from source
with the active compiler by default. This avoids ABI mismatches on macOS when the project is
compiled with GCC 16 but a package-manager GTest was built with AppleClang/libc++.

Recommended configure command:

```sh
cmake -S . -B Build/Mac/Debug \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_COMPILER=/opt/homebrew/bin/gcc-16 \
    -DCMAKE_CXX_COMPILER=/opt/homebrew/bin/g++-16 \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
```

After cloning the repository, initialize submodules before configuring tests:

```sh
git submodule update --init --recursive
```

If the machine cannot use the submodule checkout, provide a local GoogleTest source checkout
explicitly:

```sh
cmake -S . -B Build/Mac/Debug \
    -DELYSC_GTEST_SOURCE_DIR=/path/to/googletest
```

To configure only the compiler executable while offline, disable tests temporarily:

```sh
cmake -S . -B Build/Mac/Debug -DELYSC_BUILD_TESTS=OFF
```

Project-level warnings and sanitizers are attached through `elysc_project_options`.
Use `ELYSC_ENABLE_SANITIZERS=ON` for ASan/UBSan, `ELYSC_ENABLE_TSAN=ON` for TSan, and
`ELYSC_WARNINGS_AS_ERRORS=ON` for CI-style warning enforcement. ASan/UBSan and TSan are
mutually exclusive.

Using an installed GTest package is opt-in and should only be used when it was built with a
compatible compiler and C++ standard library:

```sh
cmake -S . -B Build/Mac/Debug -DELYSC_USE_SYSTEM_GTEST=ON
```

---

## Formatting (Mandatory)
All C++ code must be formatted with `clang-format` using the repository `.clang-format`.

- 4 spaces indentation, no tabs
- 100-char line limit
- Braces required for control statements (`if/for/while`)
- Keep functions short and focused
- One declaration per line

---

## Naming Rules
- **Types / classes / structs / enums / concepts**: `PascalCase`
- **Functions / methods / variables / files**: `snake_case`
- **Constants**: `kPascalCase`
- **Private members**: trailing underscore (e.g. `size_`)
- **Namespaces**: `snake_case`, concise

---

## Modern C++26 Usage
Prefer modern standard facilities over legacy patterns.

### Prefer
- `constexpr`, `consteval`, `constinit` where appropriate
- `std::expected<T, E>` for recoverable errors
- `std::optional<T>` for optional values
- `std::string_view`, `std::span<T>` for non-owning views
- `std::ranges` algorithms and views
- `enum class` over unscoped enums
- RAII for all resources
- `[[nodiscard]]` on return values that should not be ignored
- Concepts for template constraints

### Avoid
- Raw `new` / `delete` outside low-level internals
- C-style casts
- Macro-heavy metaprogramming
- Unconstrained templates in public APIs
- “Type trait pyramids” where concepts/reflection are clearer

---

## Static Reflection Policy (Preferred over old TMP)
Since this project targets C++26, use **static reflection** for type introspection tasks when available.

Use static reflection for:
- Serialization/deserialization field traversal
- Enum ↔ string mapping
- Structural adaptation / schema-like metadata
- Boilerplate elimination around member inspection

Do **not** build custom macro registries or deep SFINAE detection layers when reflection can solve it more directly.

Guidelines:
- Keep reflection code centralized (e.g., `reflection_utils.hpp`)
- Wrap reflection-heavy logic in small, testable APIs
- Document generated behavior clearly
- Ensure compile errors remain understandable

---

## Error Handling
- Use `std::expected<T, E>` for expected failures in domain logic
- Use exceptions only for truly exceptional/unrecoverable construction/runtime failures
- Add context to propagated errors
- Never swallow errors silently

---

## API and Ownership Design
- Pass non-owning string data as `std::string_view`
- Pass contiguous non-owning ranges as `std::span<T>`
- Return owning objects by value or `std::unique_ptr`
- Use `std::shared_ptr` only when shared ownership is required
- Explicitly document lifetime assumptions for all non-owning references/views

---

## Templates and Generic Code
- Constrain templates with concepts
- Prefer `if constexpr` for compile-time branching
- Keep diagnostics readable
- Minimize compile-time complexity
- Favor clarity over cleverness

---

## Concurrency
- Prefer `std::jthread` + `std::stop_token` for cancellable async work
- Avoid detached threads
- Protect shared mutable state with RAII locking (`std::scoped_lock`, etc.)
- Document thread-safety guarantees per type:
    - `thread-safe`
    - `thread-compatible`
    - `not thread-safe`

---

## Testing and CI
Required checks:
- Formatting dry-run through `git-clang-format`
- Static analysis with `clang-tidy` on reflection-free translation units
- `elysc` and `elysc_tests` build with GCC 16
- CTest
- Standalone fuzz-driver smoke tests
- VS Code extension compile, lint, test, and audit
- Sanitizer test runs with ASan + UBSan; TSan runs in an independent configuration

Run the local gate with:

```sh
Scripts/check.sh
```

Run the sanitizer gate with:

```sh
Scripts/sancheck.sh
```

Use `CC`, `CXX`, `BUILD_DIR`, `FUZZ_BUILD_DIR`, `CLANG_FORMAT`, `CLANG_TIDY`, and `NPM`
to override local tool paths without editing the script.

See [Docs/PIPELINE.md](Docs/PIPELINE.md) for CI runner requirements and the required
ASan/UBSan, TSan, and Node job split.

Recommended:
- Property/fuzz tests for parsing and untrusted input boundaries

---

## Documentation
- Document all public APIs (purpose, params, return, failure modes)
- Comments should explain **why**, not restate **what**
- Add usage examples for complex generic/reflection-based APIs

---

## Pull Request Expectations
PRs should:
- Be small and focused
- Include tests for behavioral changes
- Keep formatting/lint/tests green
- Explain intent and tradeoffs in the PR description