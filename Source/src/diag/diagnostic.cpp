#include "diagnostic.hpp"

#include <iomanip>
#include <ostream>

namespace elysc {

void DiagnosticEngine::emit(Diagnostic d) {
    if (d.severity == DiagSeverity::Error) { ++_error_count; }
    _diags.push_back(std::move(d));
}

void DiagnosticEngine::note(SourceSpan span, std::string msg) {
    emit(Diagnostic{DiagSeverity::Note, span, std::move(msg), {}});
}

void DiagnosticEngine::warning(SourceSpan span, std::string msg) {
    emit(Diagnostic{DiagSeverity::Warning, span, std::move(msg), {}});
}

void DiagnosticEngine::error(SourceSpan span, std::string msg, std::string hint) {
    emit(Diagnostic{DiagSeverity::Error, span, std::move(msg), std::move(hint)});
}

static std::string_view severity_label(DiagSeverity s) {
    switch (s) {
        case DiagSeverity::Note:    return "note";
        case DiagSeverity::Warning: return "warning";
        case DiagSeverity::Error:   return "error";
    }
    return "error";
}

void DiagnosticEngine::render(std::ostream& os, const SourceManager& sm) const {
    for (const auto& d : _diags) {
        // Header: file:line:col: severity: message
        if (d.span.is_valid()) {
            os << sm.filename() << ':' << d.span.line << ':' << d.span.column << ": ";
        }
        os << severity_label(d.severity) << ": " << d.message << '\n';

        // Source line + caret
        if (d.span.is_valid()) {
            auto text = sm.line_text(d.span.line);
            os << "  " << text << '\n';
            os << "  ";
            uint16_t col =
                d.span.column > 0 ? static_cast<uint16_t>(d.span.column - 1u) : uint16_t{0};
            for (uint16_t i = 0; i < col; ++i) { os << ' '; }
            // First caret ^ then tildes ~~~ for span length
            uint16_t len = std::max<uint16_t>(d.span.length, 1u);
            os << '^';
            for (uint16_t i = 1; i < len; ++i) { os << '~'; }
            os << '\n';
        }
        if (!d.hint.empty()) {
            os << "  hint: " << d.hint << '\n';
        }
    }
}

}  // namespace elysc
