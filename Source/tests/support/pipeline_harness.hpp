#pragma once

#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "lang/eval/intrinsic_registry.hpp"
#include "lang/eval/value.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/module/module_loader.hpp"
#include "lang/module/module_registry.hpp"
#include "lang/parser/parser.hpp"
#include "runtime/execution_limits.hpp"
#include "runtime/host_capabilities.hpp"

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace elysc::test
{

class PipelineHarness
{
  public:
    explicit PipelineHarness(std::string_view source, std::string filename = "<input>",
                             SharedExecutionLimits limits = default_execution_limits(),
                             std::shared_ptr<HostSession> host = {})
        : source_{source}, filename_{std::move(filename)}, limits_{std::move(limits)},
          diagnostic_{limits_}, intrinsics_{IntrinsicRegistry::from_standard_sources(diagnostic_)},
          loader_{registry_, intrinsics_, nullptr, std::move(host), limits_}
    {
    }

    PipelineHarness(const PipelineHarness&) = delete;
    PipelineHarness& operator=(const PipelineHarness&) = delete;

    void add_search_path(const std::filesystem::path& path)
    {
        registry_.add_search_path(path.string());
    }

    [[nodiscard]] std::shared_ptr<CompiledModule> compile()
    {
        return loader_.compile_source(source_, filename_, diagnostic_);
    }

    [[nodiscard]] SourceRunResult run()
    {
        auto compiled = compile();
        if (!compiled)
        {
            return std::unexpected(EvalSignal{RuntimeError{last_diagnostic_message(), {}}});
        }
        auto instantiated = loader_.instantiate(compiled);
        if (!instantiated)
        {
            return std::unexpected(std::move(instantiated.error()));
        }
        return RunResult{instantiated->runtime, std::move(instantiated->value)};
    }

    [[nodiscard]] bool check()
    {
        return static_cast<bool>(compile()) && !diagnostic_.has_errors();
    }

    [[nodiscard]] EvalResult run_eval_only()
    {
        SourceManager source{source_, filename_, limits_};
        Lexer lexer{source, diagnostic_};
        Parser parser{lexer, diagnostic_, limits_};
        auto program = parser.parse_program();
        Evaluator evaluator{diagnostic_, HostSession::deny_all(), limits_};
        return evaluator.eval_program(std::move(program));
    }

    [[nodiscard]] DiagnosticEngine& diagnostic() noexcept { return diagnostic_; }
    [[nodiscard]] const DiagnosticEngine& diagnostic() const noexcept { return diagnostic_; }
    [[nodiscard]] ModuleRegistry& registry() noexcept { return registry_; }
    [[nodiscard]] ModuleLoader& loader() noexcept { return loader_; }

    [[nodiscard]] std::string last_diagnostic_message() const
    {
        return diagnostic_.diagnostics().empty() ? "pipeline failed"
                                                : diagnostic_.diagnostics().back().message;
    }

  private:
    std::string source_;
    std::string filename_;
    SharedExecutionLimits limits_;
    DiagnosticEngine diagnostic_;
    ModuleRegistry registry_;
    IntrinsicRegistry intrinsics_;
    ModuleLoader loader_;
};

} // namespace elysc::test
