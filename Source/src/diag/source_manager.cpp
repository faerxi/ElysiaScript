#include "source_manager.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace elysc {

SourceManager::SourceManager(std::string source, std::string filename)
    : _source(std::move(source)), _filename(std::move(filename)) {
    index_lines();
}

void SourceManager::index_lines() {
    _line_starts.clear();
    _line_starts.push_back(0u);
    for (uint32_t i = 0; i < static_cast<uint32_t>(_source.size()); ++i) {
        if (_source[i] == '\n') {
            _line_starts.push_back(i + 1u);
        }
    }
}

std::string_view SourceManager::line_text(uint32_t line) const noexcept {
    if (line == 0 || line > static_cast<uint32_t>(_line_starts.size())) {
        return {};
    }
    uint32_t start = _line_starts[line - 1u];
    uint32_t end;
    if (line < static_cast<uint32_t>(_line_starts.size())) {
        end = _line_starts[line];
        // Strip trailing \n (and \r\n on Windows)
        if (end > start && _source[end - 1u] == '\n') { --end; }
        if (end > start && _source[end - 1u] == '\r') { --end; }
    } else {
        end = static_cast<uint32_t>(_source.size());
    }
    return std::string_view{_source}.substr(start, end - start);
}

std::pair<uint32_t, uint16_t> SourceManager::offset_to_line_col(uint32_t offset) const noexcept {
    if (_line_starts.empty()) { return {1u, 1u}; }
    // Binary search for the last line_start <= offset
    auto it = std::upper_bound(_line_starts.begin(), _line_starts.end(), offset);
    if (it != _line_starts.begin()) { --it; }
    uint32_t line   = static_cast<uint32_t>(it - _line_starts.begin()) + 1u;
    uint16_t column = static_cast<uint16_t>(offset - *it + 1u);
    return {line, column};
}

SourceSpan SourceManager::make_span(uint32_t offset, uint16_t length) const noexcept {
    auto [line, column] = offset_to_line_col(offset);
    return SourceSpan{offset, line, column, length};
}

SourceManager SourceManager::from_file(std::string_view path, std::string* err) {
    std::ifstream file{std::string{path}};
    if (!file) {
        if (err) { *err = "cannot open file: " + std::string{path}; }
        return SourceManager{"", std::string{path}};
    }
    std::ostringstream buf;
    buf << file.rdbuf();
    return SourceManager{buf.str(), std::string{path}};
}

}  // namespace elysc
