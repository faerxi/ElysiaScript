#pragma once

#include "diag/source_manager.hpp"
#include "lang/eval/evaluator.hpp"
#include "lang/module/module_registry.hpp"
#include "runtime/execution_limits.hpp"
#include "runtime/host_capabilities.hpp"

#include <filesystem>
#include <string>

namespace elysc
{

/// Run a pre-loaded source file through the full pipeline (parse → check → eval).
/// `module_reg` may be nullptr; if provided, imports are resolved through it.
/// Returns 0 on success, non-zero on error.
int run_source(std::string_view source, std::string_view filename = "<input>",
               bool print_result = false, ModuleRegistry* module_reg = nullptr,
               HostCapabilities capabilities = {}, std::filesystem::path host_root = {},
               SharedExecutionLimits limits = default_execution_limits());

/// Run a script file from disk (creates a ModuleRegistry with the file's directory).
int run_file(std::string_view path, bool print_result = false, HostCapabilities capabilities = {},
             SharedExecutionLimits limits = default_execution_limits());

} // namespace elysc
