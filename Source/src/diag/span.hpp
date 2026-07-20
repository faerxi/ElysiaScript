#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace elysc
{

[[nodiscard]] inline std::optional<uint32_t> checked_source_index(std::size_t value) noexcept
{
    if (value > std::numeric_limits<uint32_t>::max())
    {
        return std::nullopt;
    }
    return static_cast<uint32_t>(value);
}

/// A half-open byte range [offset, offset+length) inside a source file,
/// plus pre-computed line/column for fast rendering.
struct SourceSpan
{
    uint32_t offset{}; ///< Byte offset in source text.
    uint32_t line{};   ///< 1-indexed line number.
    uint32_t column{}; ///< 1-indexed column (byte offset within line).
    uint32_t length{}; ///< Byte length of the span.

    [[nodiscard]] static constexpr SourceSpan invalid() noexcept { return {}; }
    [[nodiscard]] bool is_valid() const noexcept { return line > 0; }

    /// Merge two spans into the smallest span that contains both.
    [[nodiscard]] static SourceSpan merge(SourceSpan a, SourceSpan b) noexcept
    {
        if (!a.is_valid())
        {
            return b;
        }
        if (!b.is_valid())
        {
            return a;
        }
        uint32_t start = std::min(a.offset, b.offset);
        uint32_t end = std::max(a.offset + a.length, b.offset + b.length);
        SourceSpan s = a.offset <= b.offset ? a : b;
        s.offset = start;
        s.length = end - start;
        return s;
    }
};

} // namespace elysc
