#pragma once

#include <algorithm>
#include <cstdint>

namespace elysc {

/// A half-open byte range [offset, offset+length) inside a source file,
/// plus pre-computed line/column for fast rendering.
struct SourceSpan {
    uint32_t offset{};   ///< Byte offset in source text.
    uint32_t line{};     ///< 1-indexed line number.
    uint16_t column{};   ///< 1-indexed column (byte offset within line).
    uint16_t length{};   ///< Byte length of the span.

    [[nodiscard]] static constexpr SourceSpan invalid() noexcept { return {}; }
    [[nodiscard]] bool is_valid() const noexcept { return line > 0; }

    /// Merge two spans into the smallest span that contains both.
    [[nodiscard]] static SourceSpan merge(SourceSpan a, SourceSpan b) noexcept {
        if (!a.is_valid()) { return b; }
        if (!b.is_valid()) { return a; }
        uint32_t start = std::min(a.offset, b.offset);
        uint32_t end   = std::max(a.offset + a.length, b.offset + b.length);
        SourceSpan s   = a.offset <= b.offset ? a : b;
        s.offset       = start;
        s.length       = static_cast<uint16_t>(std::min<uint32_t>(end - start, 0xFFFFu));
        return s;
    }
};

}  // namespace elysc
