#include "source_manager.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>

namespace elysc
{

namespace
{
std::string limit_message(std::string_view resource, std::size_t limit)
{
    return std::string{resource} + " exceeds " + std::to_string(limit) + " byte limit";
}
} // namespace

SourceManager::SourceManager(std::string source, std::string filename, SharedExecutionLimits limits)
    : _source(std::move(source)), _filename(std::move(filename)),
      _limits(limits ? std::move(limits) : default_execution_limits())
{
    if (_source.size() > _limits->source_bytes)
    {
        _source.clear();
        _error = limit_message("source", _limits->source_bytes);
        return;
    }
    if (_source.size() >= std::numeric_limits<uint32_t>::max())
    {
        _source.clear();
        _error = "source exceeds 32-bit span capacity";
        return;
    }
    index_lines();
}

void SourceManager::index_lines()
{
    _line_starts.clear();
    _line_starts.push_back(0u);
    std::size_t line_start = 0;
    for (std::size_t i = 0; i < _source.size(); ++i)
    {
        if (i - line_start > _limits->line_bytes)
        {
            _line_starts.clear();
            _source.clear();
            _error = limit_message("line", _limits->line_bytes);
            return;
        }
        if (_source[i] == '\n')
        {
            const auto next = i + 1U;
            if (next > std::numeric_limits<uint32_t>::max())
            {
                _line_starts.clear();
                _source.clear();
                _error = "source offset exceeds 32-bit span capacity";
                return;
            }
            _line_starts.push_back(static_cast<uint32_t>(next));
            line_start = next;
        }
    }
    if (_source.size() - line_start > _limits->line_bytes)
    {
        _line_starts.clear();
        _source.clear();
        _error = limit_message("line", _limits->line_bytes);
    }
}

std::string_view SourceManager::line_text(uint32_t line) const noexcept
{
    if (line == 0 || line > static_cast<uint32_t>(_line_starts.size()))
    {
        return {};
    }
    uint32_t start = _line_starts[line - 1u];
    uint32_t end;
    if (line < static_cast<uint32_t>(_line_starts.size()))
    {
        end = _line_starts[line];
        // Strip trailing \n (and \r\n on Windows)
        if (end > start && _source[end - 1u] == '\n')
        {
            --end;
        }
        if (end > start && _source[end - 1u] == '\r')
        {
            --end;
        }
    }
    else
    {
        end = static_cast<uint32_t>(_source.size());
    }
    return std::string_view{_source}.substr(start, end - start);
}

std::pair<uint32_t, uint32_t> SourceManager::offset_to_line_col(uint32_t offset) const noexcept
{
    if (_line_starts.empty())
    {
        return {1u, 1u};
    }
    // Binary search for the last line_start <= offset
    auto it = std::upper_bound(_line_starts.begin(), _line_starts.end(), offset);
    if (it != _line_starts.begin())
    {
        --it;
    }
    uint32_t line = static_cast<uint32_t>(it - _line_starts.begin()) + 1u;
    uint32_t column = offset - *it + 1u;
    return {line, column};
}

SourceSpan SourceManager::make_span(uint32_t offset, uint32_t length) const noexcept
{
    auto [line, column] = offset_to_line_col(offset);
    return SourceSpan{offset, line, column, length};
}

SourceManager SourceManager::from_file(std::string_view path, std::string* err,
                                       SharedExecutionLimits limits)
{
    auto active_limits = limits ? std::move(limits) : default_execution_limits();
    auto failed = [&](std::string message)
    {
        if (err)
        {
            *err = message;
        }
        SourceManager result{"", std::string{path}, active_limits};
        result._error = std::move(message);
        return result;
    };
    if (err)
    {
        err->clear();
    }
    std::ifstream file{std::string{path}, std::ios::binary | std::ios::ate};
    if (!file)
    {
        return failed("cannot open file: " + std::string{path});
    }
    const auto end = file.tellg();
    if (end < 0)
    {
        return failed("cannot determine file size: " + std::string{path});
    }
    const auto size = static_cast<std::uintmax_t>(end);
    if (size > active_limits->source_bytes)
    {
        return failed(limit_message("source", active_limits->source_bytes));
    }
    if (size >= std::numeric_limits<uint32_t>::max())
    {
        return failed("source exceeds 32-bit span capacity");
    }
    file.seekg(0, std::ios::beg);
    std::string source;
    source.reserve(
        static_cast<std::size_t>(std::min<std::uintmax_t>(size, active_limits->line_bytes)));
    std::array<char, 64U * 1024U> chunk{};
    std::size_t line_size = 0;
    while (file)
    {
        file.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto count = file.gcount();
        if (count <= 0)
        {
            break;
        }
        const auto added = static_cast<std::size_t>(count);
        if (added > active_limits->source_bytes - source.size())
        {
            return failed(limit_message("source", active_limits->source_bytes));
        }
        for (std::size_t index = 0; index < added; ++index)
        {
            if (chunk[index] == '\n')
            {
                line_size = 0;
            }
            else if (line_size >= active_limits->line_bytes)
            {
                return failed(limit_message("line", active_limits->line_bytes));
            }
            else
            {
                ++line_size;
            }
        }
        source.append(chunk.data(), added);
    }
    if (file.bad())
    {
        return failed("cannot read file: " + std::string{path});
    }
    SourceManager result{std::move(source), std::string{path}, active_limits};
    if (!result.valid() && err)
    {
        *err = std::string{result.error()};
    }
    return result;
}

} // namespace elysc
