#pragma once

#include "lang/eval/evaluator.hpp"
#include "runtime/execution_limits.hpp"
#include "runtime/host_capabilities.hpp"

#include <filesystem>

namespace elysc
{

/// Start an interactive REPL session on stdin/stdout.
void run_repl(HostCapabilities capabilities = {}, std::filesystem::path host_root = {},
              SharedExecutionLimits limits = default_execution_limits());

} // namespace elysc
