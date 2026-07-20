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
    if (rhs == 0 || (lhs == std::numeric_limits<int64_t>::min() && rhs == -1))
    {
        return std::nullopt;
    }
    return lhs / rhs;
}

[[nodiscard]] inline std::optional<int64_t> checked_modulo(int64_t lhs, int64_t rhs) noexcept
{
    if (rhs == 0 || (lhs == std::numeric_limits<int64_t>::min() && rhs == -1))
    {
        return std::nullopt;
    }
    return lhs % rhs;
}

[[nodiscard]] inline std::optional<int64_t> checked_negate(int64_t value) noexcept
{
    return value == std::numeric_limits<int64_t>::min() ? std::nullopt
                                                        : std::optional<int64_t>{-value};
}

[[nodiscard]] inline bool is_decimal_digits(std::string_view text) noexcept
{
    if (text.empty())
    {
        return false;
    }
    for (char character : text)
    {
        if (character < '0' || character > '9')
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline std::optional<std::size_t> parse_field_index(std::string_view field) noexcept
{
    if (!is_decimal_digits(field))
    {
        return std::nullopt;
    }
    std::size_t value = 0;
    auto const [end, error] = std::from_chars(field.data(), field.data() + field.size(), value);
    if (error != std::errc{} || end != field.data() + field.size())
    {
        return std::nullopt;
    }
    return value;
}

} // namespace elysc
