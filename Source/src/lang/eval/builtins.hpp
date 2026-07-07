#pragma once

#include "environment.hpp"

namespace elysc {

class Evaluator;

/// Register all built-in functions into `env`.
void register_builtins(Environment& env, Evaluator& ev);

}  // namespace elysc
