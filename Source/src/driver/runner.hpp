#pragma once

#include "lang/eval/evaluator.hpp"
#include "lang/module/module_registry.hpp"
#include "diag/source_manager.hpp"

#include <string>

namespace elysc {

/// Run a pre-loaded source file through the full pipeline (parse → check → eval).
/// `module_reg` may be nullptr; if provided, imports are resolved through it.
/// Returns 0 on success, non-zero on error.
int run_source(std::string_view source, std::string_view filename = "<input>",
               bool print_result = false,
               ModuleRegistry* module_reg = nullptr);

/// Run a script file from disk (creates a ModuleRegistry with the file's directory).
int run_file(std::string_view path, bool print_result = false);

}  // namespace elysc
