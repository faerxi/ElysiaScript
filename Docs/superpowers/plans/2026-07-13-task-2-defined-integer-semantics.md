# Task 2 Defined Integer Semantics Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make integer arithmetic, integer literal parsing, range collection, `abs`, and numeric field parsing defined at every `int64_t` boundary.

**Architecture:** A header-only `util/checked_integer.hpp` owns checked integer primitives and non-throwing field-index parsing. The evaluator and builtins convert arithmetic overflow into `RuntimeError("integer overflow")`; the lexer converts literal overflow into its existing `Error` token and diagnostic. Range collection uses comparison-before-increment so neither empty exclusive ranges nor `INT64_MAX` termination perform overflow.

**Tech Stack:** C++26, GCC 16 overflow builtins, `std::from_chars`, GoogleTest, ASan/UBSan.

---

### Task 1: Define and apply checked runtime arithmetic

**Files:**
- Create: `Source/src/util/checked_integer.hpp`
- Modify: `Source/src/lang/eval/evaluator.cpp:1-18,3887-4011`
- Modify: `Source/tests/test_eval.cpp:18-55,993-1019`

- [ ] **Step 1: Add a runtime-error test helper and failing boundary tests**

Add beside `eval_ok` in `Source/tests/test_eval.cpp`:

```cpp
static RuntimeError eval_runtime_error(std::string_view src)
{
    EvalHarness h{src};
    auto result = h.run();
    EXPECT_FALSE(result.has_value());
    if (result)
    {
        return {};
    }
    auto* error = std::get_if<RuntimeError>(&result.error());
    EXPECT_NE(error, nullptr);
    return error ? *error : RuntimeError{};
}
```

Add after the existing integer arithmetic tests:

```cpp
TEST(Eval, IntAddOverflow)
{
    auto error = eval_runtime_error("9223372036854775807 + 1");
    EXPECT_EQ(error.message, "integer overflow");
    EXPECT_TRUE(error.span.is_valid());
}

TEST(Eval, IntSubUnderflow)
{
    EXPECT_EQ(eval_runtime_error("(-9223372036854775807 - 1) - 1").message,
              "integer overflow");
}

TEST(Eval, IntMulOverflow)
{
    EXPECT_EQ(eval_runtime_error("3037000500 * 3037000500").message, "integer overflow");
}

TEST(Eval, IntDivMinByNegativeOne)
{
    EXPECT_EQ(eval_runtime_error("(-9223372036854775807 - 1) / -1").message,
              "integer overflow");
}

TEST(Eval, IntModMinByNegativeOne)
{
    EXPECT_EQ(eval_runtime_error("(-9223372036854775807 - 1) % -1").message,
              "integer overflow");
}

TEST(Eval, IntUnaryNegateMin)
{
    EXPECT_EQ(eval_runtime_error("-(-9223372036854775807 - 1)").message, "integer overflow");
}
```

- [ ] **Step 2: Run the boundary tests and verify RED**

Run:

```sh
cmake --build Build/Optimization --target elysc_tests
Build/Optimization/elysc_tests --gtest_filter='Eval.Int*Overflow:Eval.Int*Underflow:Eval.Int*NegativeOne:Eval.IntUnaryNegateMin'
```

Expected: the new tests fail; under UBSan, old raw operations may terminate with signed-overflow diagnostics. Do not proceed unless normal arithmetic tests remain green.

- [ ] **Step 3: Add the checked integer primitives**

Create `Source/src/util/checked_integer.hpp`:

```cpp
#pragma once

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <system_error>

namespace elysc
{

[[nodiscard]] inline std::optional<int64_t> checked_add(int64_t lhs, int64_t rhs) noexcept
{
    int64_t result = 0;
    return __builtin_add_overflow(lhs, rhs, &result) ? std::nullopt
                                                     : std::optional<int64_t>{result};
}

[[nodiscard]] inline std::optional<int64_t> checked_subtract(int64_t lhs, int64_t rhs) noexcept
{
    int64_t result = 0;
    return __builtin_sub_overflow(lhs, rhs, &result) ? std::nullopt
                                                     : std::optional<int64_t>{result};
}

[[nodiscard]] inline std::optional<int64_t> checked_multiply(int64_t lhs, int64_t rhs) noexcept
{
    int64_t result = 0;
    return __builtin_mul_overflow(lhs, rhs, &result) ? std::nullopt
                                                     : std::optional<int64_t>{result};
}

[[nodiscard]] inline std::optional<int64_t> checked_divide(int64_t lhs, int64_t rhs) noexcept
{
    if (rhs == 0 ||
        (lhs == std::numeric_limits<int64_t>::min() && rhs == -1))
    {
        return std::nullopt;
    }
    return lhs / rhs;
}

[[nodiscard]] inline std::optional<int64_t> checked_modulo(int64_t lhs, int64_t rhs) noexcept
{
    if (rhs == 0 ||
        (lhs == std::numeric_limits<int64_t>::min() && rhs == -1))
    {
        return std::nullopt;
    }
    return lhs % rhs;
}

[[nodiscard]] inline std::optional<int64_t> checked_negate(int64_t value) noexcept
{
    return value == std::numeric_limits<int64_t>::min()
               ? std::nullopt
               : std::optional<int64_t>{-value};
}

[[nodiscard]] inline std::optional<std::size_t>
parse_field_index(std::string_view field) noexcept
{
    if (field.empty())
    {
        return std::nullopt;
    }
    std::size_t value = 0;
    auto const [end, error] =
        std::from_chars(field.data(), field.data() + field.size(), value);
    if (error != std::errc{} || end != field.data() + field.size())
    {
        return std::nullopt;
    }
    return value;
}

} // namespace elysc
```

- [ ] **Step 4: Replace raw evaluator arithmetic**

Include `util/checked_integer.hpp` in `evaluator.cpp`. In `numeric_binop`, preserve the existing zero-specific messages, then map absent checked results to `runtime_err("integer overflow", span)`:

```cpp
auto checked_result = [&](std::optional<int64_t> result) -> EvalResult
{
    return result ? ok(Value::from_int(*result)) : runtime_err("integer overflow", span);
};

if (op == "+") { return checked_result(checked_add(li, ri)); }
if (op == "-") { return checked_result(checked_subtract(li, ri)); }
if (op == "*") { return checked_result(checked_multiply(li, ri)); }
if (op == "/")
{
    if (ri == 0) { return runtime_err("integer division by zero", span); }
    return checked_result(checked_divide(li, ri));
}
if (op == "%")
{
    if (ri == 0) { return runtime_err("integer modulo by zero", span); }
    return checked_result(checked_modulo(li, ri));
}
```

For unary integer `-`, use `checked_negate` and the operand span:

```cpp
if (operand->kind() == ValueKind::Int)
{
    auto value = checked_negate(operand->as_int());
    return value ? finish(ok(Value::from_int(*value)))
                 : runtime_err("integer overflow", d.operand->span);
}
```

- [ ] **Step 5: Verify GREEN**

Run:

```sh
cmake --build Build/Optimization --target elysc_tests
Build/Optimization/elysc_tests --gtest_filter='Eval.AddInts:Eval.SubInts:Eval.MulInts:Eval.DivInts:Eval.ModInts:Eval.Int*Overflow:Eval.Int*Underflow:Eval.Int*NegativeOne:Eval.IntUnaryNegateMin'
```

Expected: all selected tests pass with no UBSan diagnostics.

### Task 2: Make integer literal accumulation checked

**Files:**
- Modify: `Source/src/lang/lexer/lexer.cpp:1-12,318-411`
- Modify: `Source/tests/test_lexer.cpp:40-95`

- [ ] **Step 1: Add a lexer overflow helper and failing tests**

Add to `Source/tests/test_lexer.cpp`:

```cpp
static std::vector<Token> lex_integer_overflow(std::string_view src)
{
    SourceManager sm{std::string{src}};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    auto tokens = lexer.tokenize_all();
    EXPECT_TRUE(diag.has_errors());
    if (diag.diagnostics().empty())
    {
        ADD_FAILURE() << "expected integer literal overflow diagnostic";
        return tokens;
    }
    EXPECT_EQ(diag.diagnostics().front().message, "integer literal overflow");
    return tokens;
}
```

Add:

```cpp
TEST(Lexer, DecimalIntMax)
{
    auto tokens = lex("9223372036854775807");
    EXPECT_EQ(tokens[0].kind, TokenKind::Integral);
    EXPECT_EQ(tokens[0].int_val, std::numeric_limits<int64_t>::max());
}

TEST(Lexer, DecimalIntOverflow)
{
    EXPECT_EQ(lex_integer_overflow("9223372036854775808")[0].kind, TokenKind::Error);
}

TEST(Lexer, HexIntMax)
{
    EXPECT_EQ(lex("0x7FFFFFFFFFFFFFFF")[0].int_val,
              std::numeric_limits<int64_t>::max());
}

TEST(Lexer, HexIntOverflow)
{
    EXPECT_EQ(lex_integer_overflow("0x8000000000000000")[0].kind, TokenKind::Error);
}

TEST(Lexer, BinaryIntMax)
{
    auto text = std::string{"0b"} + std::string(63, '1');
    EXPECT_EQ(lex(text)[0].int_val, std::numeric_limits<int64_t>::max());
}

TEST(Lexer, BinaryIntOverflow)
{
    auto text = std::string{"0b1"} + std::string(63, '0');
    EXPECT_EQ(lex_integer_overflow(text)[0].kind, TokenKind::Error);
}

TEST(Lexer, IntegerLiteralTenThousandDigits)
{
    EXPECT_EQ(lex_integer_overflow(std::string(10'000, '9'))[0].kind, TokenKind::Error);
}
```

Add `<limits>` to the test includes.

- [ ] **Step 2: Run literal tests and verify RED**

Run:

```sh
cmake --build Build/Optimization --target elysc_tests
Build/Optimization/elysc_tests --gtest_filter='Lexer.*IntMax:Lexer.*IntOverflow:Lexer.IntegerLiteralTenThousandDigits'
```

Expected: decimal cases pass; hex/binary overflow tests fail or UBSan reports signed overflow.

- [ ] **Step 3: Replace hex and binary accumulation**

Include `util/checked_integer.hpp`. Replace both `value = value * base + digit` loops with:

```cpp
auto append_digit = [&](int base, int digit) -> bool
{
    auto multiplied = checked_multiply(value, base);
    if (!multiplied)
    {
        return false;
    }
    auto added = checked_add(*multiplied, digit);
    if (!added)
    {
        return false;
    }
    value = *added;
    return true;
};
```

Use the helper in each loop; on failure, consume the remaining valid digits and return:

```cpp
return error_tok(start, "integer literal overflow");
```

Keep decimal `std::from_chars` behavior unchanged.

- [ ] **Step 4: Verify GREEN**

Run the filter from Step 2. Expected: every case passes and the 10,000-digit input completes without exception or sanitizer output.

### Task 3: Make `abs` and range collection boundary-safe

**Files:**
- Modify: `Source/src/lang/eval/builtins.cpp:1-18,119-140,271-287,457-486`
- Modify: `Source/tests/test_eval.cpp:1707-1718,2902-2905`

- [ ] **Step 1: Add failing `abs` and extreme-range tests**

```cpp
TEST(Eval, BuiltinAbsMinOverflow)
{
    EXPECT_EQ(eval_runtime_error("abs(-9223372036854775807 - 1)").message,
              "integer overflow");
}

TEST(Eval, RangeInclusiveInt64MaxSingleton)
{
    auto value = eval_ok("collect(9223372036854775807...9223372036854775807)");
    ASSERT_EQ(value.as_list().size(), 1u);
    EXPECT_EQ(value.as_list()[0].as_int(), std::numeric_limits<int64_t>::max());
}

TEST(Eval, RangeExclusiveInt64MinEmpty)
{
    auto value = eval_ok(R"(
        let min = -9223372036854775807 - 1
        collect(min..min)
    )");
    EXPECT_TRUE(value.as_list().empty());
}
```

Add `<limits>` to `test_eval.cpp`.

- [ ] **Step 2: Run and verify RED**

Run:

```sh
cmake --build Build/Optimization --target elysc_tests
Build/Optimization/elysc_tests --gtest_filter='Eval.BuiltinAbsMinOverflow:Eval.Range*Int64*'
```

Expected: old `abs`, `end - 1`, or `++INT64_MAX` behavior fails under UBSan.

- [ ] **Step 3: Make `abs` return a runtime error**

Change only the `abs` registration to `define_native_result_function_entity`. Return `NativeCallResult::value(...)` for successful paths and:

```cpp
if (args[0].kind() == ValueKind::Int)
{
    auto value = args[0].as_int();
    if (value < 0)
    {
        auto magnitude = checked_negate(value);
        if (!magnitude)
        {
            return NativeCallResult::runtime_error("integer overflow");
        }
        value = *magnitude;
    }
    return NativeCallResult::value(Value::from_int(value));
}
```

Preserve existing float and invalid-argument behavior by wrapping their `Value` results in `NativeCallResult::value`.

- [ ] **Step 4: Rewrite range iteration without endpoint arithmetic**

Replace `end - 1` and `i <= end; ++i` with:

```cpp
int64_t current = *range.start;
int64_t end = *range.end;
while (range.inclusive ? current <= end : current < end)
{
    out.push_back(Value::from_int(current));
    if (current == std::numeric_limits<int64_t>::max())
    {
        break;
    }
    ++current;
}
```

This intentionally does not introduce Task 5's collection budget.

- [ ] **Step 5: Verify GREEN**

Run the filter from Step 2 plus `Eval.RangeCollect:Eval.RangeInclusiveCollect`. Expected: all pass without sanitizer diagnostics.

### Task 4: Replace throwing field-index parsing

**Files:**
- Modify: `Source/src/lang/eval/evaluator.cpp:25-42`
- Modify: `Source/src/lang/checker/checker.cpp:1-34`
- Modify: `Source/tests/test_eval.cpp`
- Modify: `Source/tests/test_checker.cpp:18-53,1204-1222`

- [ ] **Step 1: Add 10,000-digit field regression tests**

In `test_eval.cpp`:

```cpp
TEST(Eval, HugeNumericFieldDoesNotThrow)
{
    auto source = std::string{"let xs = (1, 2); xs.`"} + std::string(10'000, '9') + "`";
    EXPECT_NO_THROW({
        EvalHarness harness{source};
        auto result = harness.run();
        EXPECT_FALSE(result.has_value());
    });
}
```

In `test_checker.cpp`:

```cpp
TEST(Checker, HugeNumericFieldDoesNotThrow)
{
    auto source = std::string{"let xs : *Int = (1, 2); xs.`"} +
                  std::string(10'000, '9') + "`";
    EXPECT_NO_THROW({
        CheckHarness harness{source};
        harness.run();
        EXPECT_TRUE(harness.has_errors());
    });
}
```

- [ ] **Step 2: Run and verify RED**

Run:

```sh
cmake --build Build/Optimization --target elysc_tests
Build/Optimization/elysc_tests --gtest_filter='Eval.HugeNumericFieldDoesNotThrow:Checker.HugeNumericFieldDoesNotThrow'
```

Expected: the old `std::stoull` path throws `std::out_of_range`, causing both tests to fail.

- [ ] **Step 3: Use the shared non-throwing parser**

Delete both anonymous `field_index` implementations. Include `util/checked_integer.hpp` in `evaluator.cpp` and `checker.cpp`, then replace every `field_index(...)` call with `parse_field_index(...)`.

The shared helper returns `nullopt` for empty, non-digit, partially parsed, or out-of-range values. Existing caller fallbacks must produce their normal language diagnostic/runtime error rather than a C++ exception.

- [ ] **Step 4: Verify GREEN**

Run the filter from Step 2 plus the existing `Checker.MutIndexAssign_Ok` and `Checker.MutIndexAssign_ChainedField_Ok`. Expected: no C++ exception and all selected tests pass.

### Task 5: Full Task 2 verification and commit

**Files:**
- Verify: `Source/src/util/checked_integer.hpp`
- Verify: `Source/src/lang/eval/evaluator.cpp`
- Verify: `Source/src/lang/eval/builtins.cpp`
- Verify: `Source/src/lang/lexer/lexer.cpp`
- Verify: `Source/src/lang/checker/checker.cpp`
- Verify: `Source/tests/test_eval.cpp`
- Verify: `Source/tests/test_lexer.cpp`
- Verify: `Source/tests/test_checker.cpp`

- [ ] **Step 1: Run focused tests under ASan/UBSan**

```sh
cmake --build Build/Optimization --target elysc_tests
Build/Optimization/elysc_tests --gtest_filter='Eval.Int*:Eval.Range*Int64*:Eval.BuiltinAbsMinOverflow:Eval.HugeNumericFieldDoesNotThrow:Lexer.*IntMax:Lexer.*IntOverflow:Lexer.IntegerLiteralTenThousandDigits:Checker.HugeNumericFieldDoesNotThrow'
```

Expected: all selected tests pass and stderr has no sanitizer runtime error.

- [ ] **Step 2: Run the complete gate**

```sh
CC=/opt/homebrew/bin/gcc-16 \
CXX=/opt/homebrew/bin/g++-16 \
BUILD_DIR=Build/Optimization \
Scripts/check.sh
```

Expected: changed-line formatting, supported clang-analyzer units, GCC `-Werror`, ASan/UBSan build, and all tests pass.

- [ ] **Step 3: Inspect the diff**

```sh
git diff --check
git status --short
```

Expected: only the files listed above and this plan are changed; no generated files, sanitizer probe, or broad formatting changes exist.

- [ ] **Step 4: Commit the behavior fix**

```sh
git add Source/src/util/checked_integer.hpp \
  Source/src/lang/eval/evaluator.cpp \
  Source/src/lang/eval/builtins.cpp \
  Source/src/lang/lexer/lexer.cpp \
  Source/src/lang/checker/checker.cpp \
  Source/tests/test_eval.cpp \
  Source/tests/test_lexer.cpp \
  Source/tests/test_checker.cpp
git commit -m "fix: make integer evaluation defined at numeric limits"
```

The plan document remains a separate documentation commit so the behavior commit matches the boundary required by `OPTIMIZATION.md`.
