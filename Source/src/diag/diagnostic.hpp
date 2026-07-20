#pragma once

#include "runtime/execution_limits.hpp"
#include "source_manager.hpp"
#include "span.hpp"

#include <ostream>
#include <string>
#include <vector>

namespace elysc
{

enum class DiagSeverity : uint8_t
{
    Note,
    Warning,
    Error
};

struct Diagnostic
{
    DiagSeverity severity{DiagSeverity::Error};
    SourceSpan span;
    std::string message;
    std::string hint; ///< optional fix hint shown after the caret line
};

/// Accumulates diagnostics during a compilation phase.
class DiagnosticEngine
{
  public:
    explicit DiagnosticEngine(SharedExecutionLimits limits = default_execution_limits())
        : _limits(limits ? std::move(limits) : default_execution_limits())
    {
    }

    void emit(Diagnostic d);
    void note(SourceSpan span, std::string msg);
    void warning(SourceSpan span, std::string msg);
    void error(SourceSpan span, std::string msg, std::string hint = {});

    [[nodiscard]] bool has_errors() const noexcept { return _error_count > 0; }
    [[nodiscard]] std::size_t error_count() const noexcept { return _error_count; }
    [[nodiscard]] const std::vector<Diagnostic>& diagnostics() const noexcept { return _diags; }

    /// Write all diagnostics to `os` using `sm` for source context.
    void render(std::ostream& os, const SourceManager& sm) const;

  private:
    std::vector<Diagnostic> _diags;
    std::size_t _error_count{0};
    SharedExecutionLimits _limits;
    bool _limit_reported{false};
};

} // namespace elysc
