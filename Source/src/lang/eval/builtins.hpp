#pragma once

#include "environment.hpp"
#include "intrinsic_registry.hpp"
#include "runtime/execution_limits.hpp"
#include "runtime/host_capabilities.hpp"

namespace elysc
{

class Evaluator;
struct RuntimeLifetimeToken;

/// Register factories for every linked standard-library intrinsic.
void register_builtin_factories(NativeFactoryMap& factories);

/// Register all built-in functions into `env`.
void register_builtins(Environment& env, std::weak_ptr<RuntimeLifetimeToken> token,
                       std::shared_ptr<HostSession> host = {},
                       SharedExecutionLimits limits = default_execution_limits());

} // namespace elysc
