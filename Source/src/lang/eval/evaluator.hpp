#pragma once

#include "diag/diagnostic.hpp"
#include "environment.hpp"
#include "lang/ast/node.hpp"
#include "runtime/execution_limits.hpp"
#include "runtime/host_capabilities.hpp"
#include "value.hpp"

#include <expected>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <variant>

namespace elysc
{
class ModuleRegistry;
class ModuleLoader;
class EnvironmentDomain;
struct RuntimeLifetimeToken;
} // namespace elysc

namespace elysc
{

// ── Evaluation signals (control flow + errors) ────────────────────────────────
/// Language-level thrown error (from T?E, `throw` expression).
struct ThrowSignal
{
    Value error;
};
/// `return` from a function body.
struct ReturnSignal
{
    Value value;
};
/// `guard` early exit (the else-block evaluated to this).
struct GuardExitSignal
{
    Value value;
};
/// Host / runtime error (bug, type mismatch that shouldn't happen at runtime).
struct RuntimeError
{
    std::string message;
    SourceSpan span;
};

using EvalSignal = std::variant<ThrowSignal, ReturnSignal, GuardExitSignal, RuntimeError>;
using EvalResult = std::expected<Value, EvalSignal>;

// ── Helpers ───────────────────────────────────────────────────────────────────
[[nodiscard]] inline EvalResult ok(Value v)
{
    return v;
}
[[nodiscard]] inline EvalResult throw_err(Value err)
{
    return std::unexpected(EvalSignal{ThrowSignal{std::move(err)}});
}
[[nodiscard]] inline EvalResult runtime_err(std::string msg, SourceSpan span = {})
{
    return std::unexpected(EvalSignal{RuntimeError{std::move(msg), span}});
}

// ── Evaluator ─────────────────────────────────────────────────────────────────
/// Tree-walking evaluator.  Operates on the `ast::Node` tree produced by the
/// `Parser`.  Uses `EvalResult` (std::expected) for all control flow signals
/// so that C++ exceptions are reserved for host/internal faults.
class Evaluator
{
  public:
    explicit Evaluator(DiagnosticEngine& diag);
    Evaluator(DiagnosticEngine& diag, std::shared_ptr<HostSession> host,
              SharedExecutionLimits limits = default_execution_limits());
    Evaluator(DiagnosticEngine& diag, std::shared_ptr<Environment> environment,
              std::weak_ptr<RuntimeLifetimeToken> token);
    Evaluator(DiagnosticEngine& diag, std::shared_ptr<Environment> environment,
              std::weak_ptr<RuntimeLifetimeToken> token, std::shared_ptr<HostSession> host,
              SharedExecutionLimits limits = default_execution_limits());
    Evaluator(DiagnosticEngine& diag, std::shared_ptr<Environment> environment,
              std::weak_ptr<RuntimeLifetimeToken> token, std::shared_ptr<EnvironmentDomain> domain,
              std::shared_ptr<HostSession> host,
              SharedExecutionLimits limits = default_execution_limits());
    ~Evaluator();

    void set_module_registry(ModuleRegistry* reg);
    void set_module_loader(ModuleLoader* loader) noexcept { _module_loader = loader; }
    void clear_module_loader(const ModuleLoader* expected) noexcept
    {
        if (_module_loader == expected)
        {
            _module_loader = nullptr;
        }
    }
    [[nodiscard]] bool has_module_loader() const noexcept { return _module_loader != nullptr; }
    [[nodiscard]] std::set<std::string> module_exports() const;
    [[nodiscard]] std::set<std::string> module_internals() const;

    /// Evaluate a node in the given environment.
    [[nodiscard]] EvalResult eval(ast::Node const& node, Environment& env);
    [[nodiscard]] EvalResult eval(ast::NodePtr const& node, Environment& env);

    /// Evaluate a whole program block and return the last value.
    [[nodiscard]] EvalResult eval_program(ast::NodePtr program);

    [[nodiscard]] std::shared_ptr<Environment> global_env() const { return _global; }
    [[nodiscard]] std::weak_ptr<RuntimeLifetimeToken> weak_token() const noexcept
    {
        return _lifetime_token;
    }
    [[nodiscard]] std::shared_ptr<EnvironmentDomain> environment_domain() const noexcept
    {
        return _environment_domain;
    }

    /// Public entry point for calling a closure — used by builtins.
    [[nodiscard]] EvalResult invoke(ClosureVal& fn, std::vector<Value> args);
    [[nodiscard]] EvalResult force_async(Value& value, SourceSpan span);
    void shutdown_async();

  private:
    void initialize_runtime();

    // ── Expression evaluation ─────────────────────────────────────────────────
    [[nodiscard]] EvalResult eval_block(ast::Block const&, Environment&);
    [[nodiscard]] EvalResult eval_let_decl(ast::LetDecl const&, Environment&);
    [[nodiscard]] EvalResult eval_func_expr(ast::FuncExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_struct_expr(ast::StructExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_call(ast::CallExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_field(ast::FieldAccess const&, Environment&);
    [[nodiscard]] EvalResult eval_if(ast::IfExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_guard(ast::GuardExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_guard_let(ast::GuardLetExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_match(ast::MatchExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_try(ast::TryExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_catch(ast::CatchExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_pipe(ast::PipeExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_binop(ast::BinExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_unop(ast::UnExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_string_lit(ast::StringLit const&, Environment&);
    [[nodiscard]] EvalResult eval_tuple_lit(ast::TupleLit const&, Environment&);
    [[nodiscard]] EvalResult eval_dict_lit(ast::DictLit const&, Environment&);
    [[nodiscard]] EvalResult eval_closure(ast::ClosureExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_case_closure(ast::CaseClosure const&, Environment&);
    [[nodiscard]] EvalResult eval_range(ast::RangeExpr const&, Environment&);
    [[nodiscard]] EvalResult eval_pack_broadcast(ast::PackBroadcast const&, Environment&);
    [[nodiscard]] EvalResult eval_assign(ast::AssignExpr const&, Environment&);

    // ── Call helpers ──────────────────────────────────────────────────────────
    [[nodiscard]] EvalResult call_closure(ClosureVal& fn, std::vector<Value> args,
                                          std::vector<std::string> arg_names, SourceSpan call_site,
                                          Environment* caller_env = nullptr,
                                          std::vector<std::string> ref_sources = {},
                                          bool force_async_body = false);
    [[nodiscard]] EvalResult call_struct_type(StructTypeVal& st, std::vector<Value> args,
                                              std::vector<std::string> arg_names);
    [[nodiscard]] EvalResult launch_async(Value& value, SourceSpan span);
    [[nodiscard]] AsyncRunPolicy select_async_run_policy(AsyncVal const& async) const;
    [[nodiscard]] EvalResult dispatch_async_task(AsyncVal& async, SourceSpan span, bool wait);
    [[nodiscard]] EvalResult run_async_task_inline(AsyncVal& async, SourceSpan span);
    [[nodiscard]] EvalResult start_async_task_host_worker(AsyncVal& async, SourceSpan span,
                                                          bool wait);
    [[nodiscard]] EvalResult await_async_task(AsyncVal& async, SourceSpan span);
    [[nodiscard]] EvalResult execute_async_task_body(AsyncVal& async, SourceSpan span);
    struct AsyncTaskPayload
    {
        Value callable;
        std::vector<Value> args;
        std::vector<std::string> arg_names;
        SourceSpan call_site;
        std::shared_ptr<Environment> caller_env;
        std::vector<std::string> ref_sources;
    };
    struct AsyncExecutorContext
    {
        explicit AsyncExecutorContext(Evaluator& owner) : evaluator(&owner) {}

        [[nodiscard]] EvalResult execute(AsyncTaskPayload payload,
                                         std::shared_ptr<AsyncTaskTerminal> terminal,
                                         SourceSpan span);
        void register_task(std::shared_ptr<AsyncTaskHandle> task);
        void shutdown();
        void prune_expired_tasks_locked();

      private:
        std::mutex mutex;
        std::vector<std::weak_ptr<AsyncTaskHandle>> tasks;
        Evaluator* evaluator{nullptr};
    };
    [[nodiscard]] EvalResult execute_async_task_body(AsyncTaskPayload payload,
                                                     std::shared_ptr<AsyncTaskTerminal> terminal,
                                                     SourceSpan span);
    void apply_async_terminal(AsyncVal& async, std::shared_ptr<AsyncTaskTerminal> const& terminal);

    // ── Method dispatch (extend / trait / some) ─────────────────────────────
    /// Dispatch `receiver.name(args)` against vtables, the extend method
    /// registry, struct/tuple closure fields, or a UFCS free function.
    [[nodiscard]] EvalResult dispatch_method(Value receiver, std::string const& name,
                                             std::vector<Value> args,
                                             std::vector<std::string> arg_names, SourceSpan span,
                                             Environment& env);
    /// Dispatch `Trait.method(receiver, args...)` against the named trait only.
    [[nodiscard]] EvalResult dispatch_trait_method(Value receiver, std::string const& trait,
                                                   std::string const& name, std::vector<Value> args,
                                                   std::vector<std::string> arg_names,
                                                   SourceSpan span);
    /// Apply a `let` type annotation at runtime: box into `some`, or wrap in an
    /// owned/shared/weak ARC reference.  No-op for plain annotations.
    [[nodiscard]] Value coerce_to_annotation(Value v, const ast::Node* annot);
    [[nodiscard]] Value coerce_to_annotation(Value v, RuntimeTypeAnnotation const& annot);

    // ── Pattern matching ──────────────────────────────────────────────────────
    [[nodiscard]] bool match_pattern(ast::Node const& pat, Value const& val, Environment& out_env);
    [[nodiscard]] bool value_matches_type_pattern(Value const& val,
                                                  const ast::Node* type_expr) const;
    [[nodiscard]] bool value_implements_trait(Value const& val, std::string const& trait) const;

    // ── Arithmetic helpers ────────────────────────────────────────────────────
    [[nodiscard]] EvalResult numeric_binop(std::string_view op, Value const& lhs, Value const& rhs,
                                           SourceSpan span);

    // ── Module support ─────────────────────────────────────────────────────
    [[nodiscard]] EvalResult eval_import(ast::ImportDecl const&, Environment&);
    [[nodiscard]] EvalResult clone_runtime_value(const Value& value, SourceSpan span) const;

    // ── Entity definition helpers ───────────────────────────────────────────
    struct EntityDefinitions
    {
        explicit EntityDefinitions(Evaluator& evaluator) : _evaluator(evaluator) {}

        void define_trait(std::string name);
        void define_trait_method(std::string trait_name, std::string method_name);
        void define_method(std::string type_name, std::string method_name, Value method);
        void define_trait_extension_method(std::string trait_name, std::string method_name,
                                           Value method);
        void define_trait_impl(std::string type_name, std::string trait_name);
        void derive_trait_impls_from_methods(std::string const& type_name);

      private:
        Evaluator& _evaluator;
    };

    DiagnosticEngine& _diag;
    SharedExecutionLimits _limits;
    std::shared_ptr<HostSession> _host;
    std::shared_ptr<EnvironmentDomain> _environment_domain;
    std::shared_ptr<Environment> _global;
    std::shared_ptr<RuntimeLifetimeToken> _owned_lifetime_token;
    std::weak_ptr<RuntimeLifetimeToken> _lifetime_token;
    std::shared_ptr<ast::Node> _program_keepalive;
    ModuleRegistry* _module_reg{nullptr};
    ModuleLoader* _module_loader{nullptr};
    mutable std::mutex _module_mutex;
    std::set<std::string> _module_exports;   ///< names exported by THIS module
    std::set<std::string> _module_internals; ///< names internal to THIS module's package
    std::set<std::string> _declared_traits;
    std::set<std::string> _user_declared_traits;
    std::set<std::string> _trait_aliases;
    std::unordered_map<std::string, std::string> _trait_alias_targets;
    std::unordered_map<std::string, std::string> _type_alias_targets;
    mutable std::mutex _entity_mutex;
    std::shared_ptr<AsyncExecutorContext> _async_executor;
    /// Method registry populated by `extend` blocks: type name → (method → closure).
    std::unordered_map<std::string, std::map<std::string, Value>> _methods;
    /// Trait support for constrained extensions and `some Trait` boxing.
    std::unordered_map<std::string, std::set<std::string>> _trait_methods;
    std::unordered_map<std::string, std::set<std::string>> _type_methods;
    std::unordered_map<std::string, std::set<std::string>> _type_traits;
    std::unordered_map<std::string, std::map<std::string, Value>> _trait_methods_impls;
    EntityDefinitions _entities;
};

} // namespace elysc
