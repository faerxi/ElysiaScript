#pragma once

#include "runtime/execution_limits.hpp"
#include "span.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace elysc
{

/// Owns source text for one file and provides line-indexed access.
class SourceManager
{
  public:
    explicit SourceManager(std::string source, std::string filename = "<input>",
                           SharedExecutionLimits limits = default_execution_limits());

    [[nodiscard]] std::string_view source() const noexcept { return _source; }
    [[nodiscard]] std::string_view filename() const noexcept { return _filename; }
    [[nodiscard]] bool valid() const noexcept { return _error.empty(); }
    [[nodiscard]] std::string_view error() const noexcept { return _error; }
    [[nodiscard]] uint32_t line_count() const noexcept
    {
        return static_cast<uint32_t>(_line_starts.size());
    }

    /// Text of line `line` (1-indexed), without the trailing newline.
    [[nodiscard]] std::string_view line_text(uint32_t line) const noexcept;

    /// Convert a byte offset to (line, column) — both 1-indexed.
    [[nodiscard]] std::pair<uint32_t, uint32_t> offset_to_line_col(uint32_t offset) const noexcept;

    /// Build a SourceSpan from a raw byte offset + length.
    [[nodiscard]] SourceSpan make_span(uint32_t offset, uint32_t length) const noexcept;

    /// Load a source file from disk.  Returns empty manager + error message on failure.
    [[nodiscard]] static SourceManager
    from_file(std::string_view path, std::string* err = nullptr,
              SharedExecutionLimits limits = default_execution_limits());

  private:
    void index_lines();

    std::string _source;
    std::string _filename;
    std::vector<uint32_t> _line_starts; ///< byte offset of the first char of each line
    SharedExecutionLimits _limits;
    std::string _error;
};

} // namespace elysc
