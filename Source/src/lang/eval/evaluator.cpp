#include "evaluator.hpp"

#include "builtins.hpp"
#include "diag/source_manager.hpp"
#include "environment_domain.hpp"
#include "lang/eval/intrinsic_registry.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/meta/dsl_expander.hpp"
#include "lang/module/module_loader.hpp"
#include "lang/module/module_registry.hpp"
#include "lang/module/module_runtime.hpp"
#include "lang/parser/parser.hpp"
#include "util/checked_integer.hpp"
#include "util/overload.hpp"

#include <algorithm>
#include <cassert>
#include <cctype>
#include <cmath>
#include <optional>
#include <set>
#include <string_view>
#include <unordered_map>
#include <variant>

namespace elysc
{

using namespace ast;

// ── File-local helpers ────────────────────────────────────────────────────────
namespace
{
struct FieldRefSource
{
    std::string object_name;
    std::vector<std::string> field_path;
};

std::string property_setter_name(const std::string& property)
{
    return "__set_" + property;
}

std::optional<FieldRefSource> parse_field_ref_source(std::string_view source)
{
    auto dot = source.find('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 >= source.size())
    {
        return std::nullopt;
    }
    FieldRefSource result{std::string{source.substr(0, dot)}, {}};
    std::size_t start = dot + 1;
    while (start < source.size())
    {
        auto next = source.find('.', start);
        auto part = source.substr(start, next == std::string_view::npos ? source.size() - start
                                                                        : next - start);
        if (part.empty())
        {
            return std::nullopt;
        }
        result.field_path.emplace_back(part);
        if (next == std::string_view::npos)
        {
            break;
        }
        start = next + 1;
    }
    return result;
}

std::optional<RuntimeError> validate_module_declaration_layout(const Node* node, bool top_level,
                                                               bool& seen_module)
{
    if (!node) return std::nullopt;
    if (node->is<Block>())
    {
        const auto& block = node->get<Block>();
        for (std::size_t i = 0; i < block.stmts.size(); ++i)
        {
            const auto& stmt = block.stmts[i];
            if (stmt && stmt->is<ModuleDecl>())
            {
                if (seen_module)
                {
                    return RuntimeError{"module declaration may appear only once per file",
                                        stmt->span};
                }
                if (!top_level || i != 0)
                {
                    return RuntimeError{"module declaration must appear at the top of the file",
                                        stmt->span};
                }
                seen_module = true;
                continue;
            }
            if (auto err = validate_module_declaration_layout(stmt.get(), false, seen_module))
            {
                return err;
            }
        }
        return std::nullopt;
    }

    if (node->is<ModuleDecl>())
    {
        if (seen_module)
        {
            return RuntimeError{"module declaration may appear only once per file", node->span};
        }
        if (!top_level)
        {
            return RuntimeError{"module declaration must appear at the top of the file",
                                node->span};
        }
        seen_module = true;
    }
    return std::nullopt;
}

std::optional<std::string> field_ref_source_name(const ast::Node* node)
{
    if (!node)
    {
        return std::nullopt;
    }
    if (node->is<Ident>())
    {
        return node->get<Ident>().name;
    }
    if (node->is<FieldAccess>())
    {
        const auto& field = node->get<FieldAccess>();
        if (field.optional)
        {
            return std::nullopt;
        }
        auto base = field_ref_source_name(field.object.get());
        if (!base)
        {
            return std::nullopt;
        }
        return *base + "." + field.field;
    }
    return std::nullopt;
}

EvalResult eval_case_guard(const ast::Node* guard, Environment& scope, Evaluator& evaluator,
                           std::string_view label)
{
    auto result = evaluator.eval(*guard, scope);
    if (!result)
    {
        return result;
    }
    if (result->kind() == ValueKind::Async)
    {
        auto forced = evaluator.force_async(*result, guard ? guard->span : SourceSpan{});
        if (!forced)
        {
            return forced;
        }
        result = std::move(forced);
    }
    if (result->kind() != ValueKind::Bool)
    {
        return runtime_err(std::string(label) + " guard must be Bool, got " + result->type_name(),
                           guard ? guard->span : SourceSpan{});
    }
    return result;
}

bool ref_annotation_allows_write(const RuntimeTypeAnnotation& annot)
{
    return annot.kind == RuntimeTypeAnnotation::Kind::Ref && annot.inner &&
           annot.inner->kind == RuntimeTypeAnnotation::Kind::Mut;
}

bool is_async_annotation(const RuntimeTypeAnnotation& annot)
{
    return annot.kind == RuntimeTypeAnnotation::Kind::Async;
}

bool is_ref_annotation(const RuntimeTypeAnnotation& annot)
{
    return annot.kind == RuntimeTypeAnnotation::Kind::Ref;
}

const std::string* trailing_ref_return_name(const ast::Node* node)
{
    if (!node)
    {
        return nullptr;
    }
    if (node->is<Ident>())
    {
        return &node->get<Ident>().name;
    }
    if (node->is<ReturnExpr>())
    {
        return trailing_ref_return_name(node->get<ReturnExpr>().value.get());
    }
    if (node->is<Block>())
    {
        const auto& block = node->get<Block>();
        return block.stmts.empty() ? nullptr : trailing_ref_return_name(block.stmts.back().get());
    }
    return nullptr;
}

std::optional<Value> lookup_field_ref_value(Environment& env, const FieldRefSource& source,
                                            SharedExecutionLimits limits)
{
    auto object = env.lookup(source.object_name);
    if (!object || source.field_path.empty())
    {
        return std::nullopt;
    }
    Value current = std::move(*object);
    for (const auto& field_name : source.field_path)
    {
        if (auto index = parse_field_index(field_name))
        {
            if (current.kind() != ValueKind::List)
            {
                return std::nullopt;
            }
            const auto& values = current.as_list();
            if (*index >= values.size())
            {
                return std::nullopt;
            }
            auto next = values[*index].clone_bounded(limits);
            if (!next)
            {
                return std::nullopt;
            }
            current = std::move(*next);
            continue;
        }
        if (current.kind() != ValueKind::StructInstance)
        {
            return std::nullopt;
        }
        auto& fields = current.as_struct_instance().fields;
        if (!fields)
        {
            return std::nullopt;
        }
        auto found = fields->find(field_name);
        if (found == fields->end())
        {
            return std::nullopt;
        }
        auto next = found->second.clone_bounded(limits);
        if (!next)
        {
            return std::nullopt;
        }
        current = std::move(*next);
    }
    return current;
}

bool write_field_ref_value(Environment& env, const FieldRefSource& source, Value value)
{
    if (!env.is_mutable_binding(source.object_name))
    {
        return false;
    }
    auto object = env.lookup(source.object_name);
    if (!object || source.field_path.empty())
    {
        return false;
    }
    auto assign_path = [&](this auto&& self, Value& current, std::size_t path_index,
                           Value& new_value) -> bool
    {
        const auto& field_name = source.field_path[path_index];
        const bool final_field = path_index + 1 == source.field_path.size();
        if (auto index = parse_field_index(field_name))
        {
            if (current.kind() != ValueKind::List)
            {
                return false;
            }
            return current.mutate_list(
                [&](auto& values)
                {
                    if (*index >= values.size())
                    {
                        return false;
                    }
                    if (final_field)
                    {
                        values[*index] = std::move(new_value);
                        return true;
                    }
                    return self(values[*index], path_index + 1, new_value);
                });
        }
        if (current.kind() != ValueKind::StructInstance)
        {
            return false;
        }
        return current.mutate_struct_instance(
            [&](auto& instance)
            {
                if (!instance.fields)
                {
                    return false;
                }
                auto found = instance.fields->find(field_name);
                if (final_field)
                {
                    (*instance.fields)[field_name] = std::move(new_value);
                    return true;
                }
                if (found == instance.fields->end())
                {
                    return false;
                }
                return self(found->second, path_index + 1, new_value);
            });
    };
    if (!assign_path(*object, 0, value))
    {
        return false;
    }
    return env.assign(source.object_name, std::move(*object));
}

/// Extract the base type name from a type-expression node, stripping the
/// `mut`/`owned`/`shared`/`weak`/`some`/`any` qualifiers.
std::string type_node_name(const ast::Node* n)
{
    if (!n)
    {
        return {};
    }
    return variant_visit<std::string>(
        n->data,
        overloads{
            [](const NamedTypeExpr& nd) -> std::string { return nd.name; },
            [](const Ident& nd) -> std::string { return nd.name; },
            [](const MutTypeExpr& nd) -> std::string { return type_node_name(nd.inner.get()); },
            [](const RefTypeExpr& nd) -> std::string { return type_node_name(nd.inner.get()); },
            [](const OwnedTypeExpr& nd) -> std::string { return type_node_name(nd.inner.get()); },
            [](const SharedTypeExpr& nd) -> std::string { return type_node_name(nd.inner.get()); },
            [](const WeakTypeExpr& nd) -> std::string { return type_node_name(nd.inner.get()); },
            [](const SomeTypeExpr& nd) -> std::string { return type_node_name(nd.trait.get()); },
            [](const AnyTypeExpr& nd) -> std::string { return type_node_name(nd.trait.get()); },
            [](const auto&) -> std::string { return {}; }});
}

RuntimeTypeAnnotation runtime_type_annotation_from_ast(const ast::Node* node)
{
    RuntimeTypeAnnotation annot;
    if (!node)
    {
        return annot;
    }
    auto inner_from = [](const ast::NodePtr& inner)
    {
        return std::make_shared<RuntimeTypeAnnotation>(
            runtime_type_annotation_from_ast(inner.get()));
    };
    return std::visit(overloads{[&](const AsyncTypeExpr& d)
                                {
                                    annot.kind = RuntimeTypeAnnotation::Kind::Async;
                                    annot.inner = inner_from(d.inner);
                                    return annot;
                                },
                                [&](const MutTypeExpr& d)
                                {
                                    annot.kind = RuntimeTypeAnnotation::Kind::Mut;
                                    annot.inner = inner_from(d.inner);
                                    return annot;
                                },
                                [&](const RefTypeExpr& d)
                                {
                                    annot.kind = RuntimeTypeAnnotation::Kind::Ref;
                                    annot.inner = inner_from(d.inner);
                                    return annot;
                                },
                                [&](const OptTypeExpr& d)
                                {
                                    annot.kind = RuntimeTypeAnnotation::Kind::Opt;
                                    annot.inner = inner_from(d.inner);
                                    return annot;
                                },
                                [&](const ThrowTypeExpr& d)
                                {
                                    annot.kind = RuntimeTypeAnnotation::Kind::Throw;
                                    annot.inner = inner_from(d.value_type);
                                    annot.secondary = inner_from(d.error_type);
                                    return annot;
                                },
                                [&](const PackTypeExpr& d)
                                {
                                    annot.kind = RuntimeTypeAnnotation::Kind::Pack;
                                    annot.inner = inner_from(d.inner);
                                    return annot;
                                },
                                [&](const SomeTypeExpr& d)
                                {
                                    annot.kind = RuntimeTypeAnnotation::Kind::Some;
                                    annot.name = type_node_name(d.trait.get());
                                    return annot;
                                },
                                [&](const OwnedTypeExpr& d)
                                {
                                    annot.kind = RuntimeTypeAnnotation::Kind::Owned;
                                    annot.inner = inner_from(d.inner);
                                    return annot;
                                },
                                [&](const SharedTypeExpr& d)
                                {
                                    annot.kind = RuntimeTypeAnnotation::Kind::Shared;
                                    annot.inner = inner_from(d.inner);
                                    return annot;
                                },
                                [&](const WeakTypeExpr& d)
                                {
                                    annot.kind = RuntimeTypeAnnotation::Kind::Weak;
                                    annot.inner = inner_from(d.inner);
                                    return annot;
                                },
                                [&](const NamedTypeExpr& d)
                                {
                                    annot.kind = RuntimeTypeAnnotation::Kind::Other;
                                    annot.name = d.name;
                                    return annot;
                                },
                                [&](const Ident& d)
                                {
                                    annot.kind = RuntimeTypeAnnotation::Kind::Other;
                                    annot.name = d.name;
                                    return annot;
                                },
                                [&](const auto&) { return annot; }},
                      node->data);
}

ClosureNodeRef closure_node_ref(const ast::NodePtr& node,
                                const std::shared_ptr<ast::Node>& keepalive)
{
    if (!node)
    {
        return {};
    }
    if (keepalive)
    {
        return ClosureNodeRef{std::shared_ptr<const ast::Node>(keepalive, node.get())};
    }
    return ClosureNodeRef{std::shared_ptr<const ast::Node>{ast::clone_node(node)}};
}

ClosureParamVal closure_param_from_ast(const ast::Param& param,
                                       const std::shared_ptr<ast::Node>& keepalive)
{
    return ClosureParamVal{.name = param.name,
                           .type_annot = runtime_type_annotation_from_ast(param.type_annot.get()),
                           .default_val = closure_node_ref(param.default_val, keepalive),
                           .is_ref = param.is_ref};
}

ClosureCaseArmVal closure_case_arm_from_ast(const ast::CaseArm& arm,
                                            const std::shared_ptr<ast::Node>& keepalive)
{
    return ClosureCaseArmVal{.body = closure_node_ref(arm.body, keepalive),
                             .guard = closure_node_ref(arm.guard, keepalive),
                             .result = closure_node_ref(arm.result, keepalive)};
}

EvalResult eval_closure_fragment(const ClosureNodeRef& ref, Evaluator& evaluator, Environment& env)
{
    return ref ? evaluator.eval(*ref, env) : ok(Value::nil());
}

EvalResult eval_closure_guard(const ClosureNodeRef& ref, Environment& env, Evaluator& evaluator,
                              std::string_view label)
{
    return eval_case_guard(ref.get(), env, evaluator, label);
}

void collect_pack_names(const ast::Node* n, const Environment& env, std::set<std::string>& out)
{
    if (!n)
    {
        return;
    }
    std::visit(
        overloads{[&](const Ident& id)
                  {
                      if (auto value = env.lookup(id.name);
                          value && value->kind() == ValueKind::List)
                      {
                          out.insert(id.name);
                      }
                  },
                  [&](const BinExpr& nd)
                  {
                      collect_pack_names(nd.left.get(), env, out);
                      collect_pack_names(nd.right.get(), env, out);
                  },
                  [&](const UnExpr& nd) { collect_pack_names(nd.operand.get(), env, out); },
                  [&](const FieldAccess& nd) { collect_pack_names(nd.object.get(), env, out); },
                  [&](const CallExpr& nd)
                  {
                      collect_pack_names(nd.callee.get(), env, out);
                      for (const auto& arg : nd.args) collect_pack_names(arg.value.get(), env, out);
                  },
                  [&](const PipeExpr& nd)
                  {
                      collect_pack_names(nd.left.get(), env, out);
                      collect_pack_names(nd.right.get(), env, out);
                  },
                  [&](const TryExpr& nd) { collect_pack_names(nd.expr.get(), env, out); },
                  [&](const AwaitExpr& nd) { collect_pack_names(nd.expr.get(), env, out); },
                  [&](const PackBroadcast& nd) { collect_pack_names(nd.expr.get(), env, out); },
                  [&](const NullCoalExpr& nd)
                  {
                      collect_pack_names(nd.opt.get(), env, out);
                      collect_pack_names(nd.fallback.get(), env, out);
                  },
                  [&](const IsExpr& nd) { collect_pack_names(nd.expr.get(), env, out); },
                  [&](const TupleLit& nd)
                  {
                      for (const auto& elem : nd.elements)
                      {
                          collect_pack_names(elem.value.get(), env, out);
                      }
                  },
                  [&](const DictLit& nd)
                  {
                      for (const auto& entry : nd.entries)
                      {
                          collect_pack_names(entry.key.get(), env, out);
                          collect_pack_names(entry.value.get(), env, out);
                      }
                  },
                  [](const auto&) {}},
        n->data);
}
} // namespace

Evaluator::Evaluator(DiagnosticEngine& diag)
    : _diag(diag), _limits(default_execution_limits()), _host(HostSession::deny_all()),
      _environment_domain(std::make_shared<EnvironmentDomain>()),
      _global(Environment::make_root(_environment_domain)),
      _owned_lifetime_token(std::make_shared<RuntimeLifetimeToken>()),
      _lifetime_token(_owned_lifetime_token), _entities(*this)
{
    {
        std::scoped_lock lock{_owned_lifetime_token->mutex};
        _owned_lifetime_token->evaluator = this;
    }
    initialize_runtime();
}

Evaluator::Evaluator(DiagnosticEngine& diag, std::shared_ptr<HostSession> host,
                     SharedExecutionLimits limits)
    : Evaluator(diag, Environment::make_root(std::make_shared<EnvironmentDomain>()), {},
                std::move(host), std::move(limits))
{
}

Evaluator::Evaluator(DiagnosticEngine& diag, std::shared_ptr<Environment> environment,
                     std::weak_ptr<RuntimeLifetimeToken> token)
    : Evaluator(diag, std::move(environment), std::move(token), HostSession::deny_all(),
                default_execution_limits())
{
}

Evaluator::Evaluator(DiagnosticEngine& diag, std::shared_ptr<Environment> environment,
                     std::weak_ptr<RuntimeLifetimeToken> token, std::shared_ptr<HostSession> host,
                     SharedExecutionLimits limits)
    : Evaluator(diag, std::move(environment), std::move(token),
                environment ? environment->domain() : nullptr, std::move(host), std::move(limits))
{
}

Evaluator::Evaluator(DiagnosticEngine& diag, std::shared_ptr<Environment> environment,
                     std::weak_ptr<RuntimeLifetimeToken> token,
                     std::shared_ptr<EnvironmentDomain> domain, std::shared_ptr<HostSession> host,
                     SharedExecutionLimits limits)
    : _diag(diag), _limits(limits ? std::move(limits) : default_execution_limits()),
      _host(host ? std::move(host) : HostSession::deny_all()),
      _environment_domain(domain ? std::move(domain) : std::make_shared<EnvironmentDomain>()),
      _global(std::move(environment)), _lifetime_token(std::move(token)), _entities(*this)
{
    initialize_runtime();
}

void Evaluator::initialize_runtime()
{
    _async_executor = std::make_shared<AsyncExecutorContext>(*this);
    if (!_global)
    {
        _global = Environment::make_root(_environment_domain);
    }
    if (!_global->domain())
    {
        _environment_domain->register_environment(_global);
    }
    for (const auto& trait : {"Equatable", "Comparable", "Hashable", "Printable", "Numeric"})
    {
        _entities.define_trait(trait);
    }

    auto builtin_type = [&](std::string name, std::initializer_list<const char*> traits)
    {
        StructTypeVal type_value;
        type_value.name = name;
        _global->define_value_entity(name, Value::from_struct_type(std::move(type_value)));
        for (const auto& trait : traits)
        {
            _entities.define_trait_impl(name, trait);
        }
    };

    builtin_type("Int", {"Equatable", "Comparable", "Hashable", "Printable", "Numeric"});
    builtin_type("Float", {"Equatable", "Comparable", "Hashable", "Printable", "Numeric"});
    builtin_type("String", {"Equatable", "Comparable", "Hashable", "Printable"});
    builtin_type("Bool", {"Equatable", "Hashable", "Printable"});
    builtin_type("Char", {"Equatable", "Comparable", "Hashable", "Printable"});
    builtin_type("Path", {"Equatable", "Hashable", "Printable"});
    builtin_type("Nil", {"Equatable", "Printable"});

    register_builtins(*_global, _lifetime_token, _host, _limits);
}

Evaluator::~Evaluator()
{
    if (_owned_lifetime_token)
    {
        std::unique_lock lock{_owned_lifetime_token->mutex};
        _owned_lifetime_token->accepting = false;
        _owned_lifetime_token->cv.wait(lock,
                                       [this] { return _owned_lifetime_token->active_calls == 0; });
    }
    shutdown_async();
    if (_owned_lifetime_token)
    {
        std::scoped_lock lock{_owned_lifetime_token->mutex};
        _owned_lifetime_token->evaluator = nullptr;
    }
}

void Evaluator::EntityDefinitions::define_trait(std::string name)
{
    std::scoped_lock lock(_evaluator._entity_mutex);
    _evaluator._declared_traits.insert(std::move(name));
}

void Evaluator::EntityDefinitions::define_trait_method(std::string trait_name,
                                                       std::string method_name)
{
    std::scoped_lock lock(_evaluator._entity_mutex);
    _evaluator._trait_methods[std::move(trait_name)].insert(std::move(method_name));
}

void Evaluator::EntityDefinitions::define_method(std::string type_name, std::string method_name,
                                                 Value method)
{
    std::scoped_lock lock(_evaluator._entity_mutex);
    _evaluator._methods[type_name][method_name] = std::move(method);
    _evaluator._type_methods[std::move(type_name)].insert(std::move(method_name));
}

void Evaluator::EntityDefinitions::define_trait_extension_method(std::string trait_name,
                                                                 std::string method_name,
                                                                 Value method)
{
    std::scoped_lock lock(_evaluator._entity_mutex);
    _evaluator._trait_methods_impls[std::move(trait_name)][std::move(method_name)] =
        std::move(method);
}

void Evaluator::EntityDefinitions::define_trait_impl(std::string type_name, std::string trait_name)
{
    std::scoped_lock lock(_evaluator._entity_mutex);
    _evaluator._type_traits[std::move(type_name)].insert(std::move(trait_name));
}

void Evaluator::EntityDefinitions::derive_trait_impls_from_methods(const std::string& type_name)
{
    std::scoped_lock lock(_evaluator._entity_mutex);
    const auto& provided = _evaluator._type_methods[type_name];
    for (const auto& [trait, reqs] : _evaluator._trait_methods)
    {
        if (reqs.empty())
        {
            continue;
        }
        bool all = true;
        for (const auto& req : reqs)
        {
            if (!provided.contains(req))
            {
                all = false;
                break;
            }
        }
        if (all)
        {
            _evaluator._type_traits[type_name].insert(trait);
        }
    }
}

// ── Main dispatch
// ─────────────────────────────────────────────────────────────
EvalResult Evaluator::eval(const NodePtr& node, Environment& env)
{
    if (!node)
    {
        return ok(Value::nil());
    }
    return eval(*node, env);
}

EvalResult Evaluator::clone_runtime_value(const Value& value, SourceSpan span) const
{
    auto cloned = value.clone_bounded(_limits);
    if (!cloned)
    {
        return runtime_err(cloned.error(), span);
    }
    return ok(std::move(*cloned));
}

EvalResult Evaluator::eval(const Node& node, Environment& env)
{
    using DepthMap = std::unordered_map<const Evaluator*, std::size_t>;
    thread_local DepthMap recursion_depths;
    auto& depth = recursion_depths[this];
    struct DepthCleanup
    {
        DepthMap& depths;
        const Evaluator* evaluator;
        ~DepthCleanup()
        {
            auto found = depths.find(evaluator);
            if (found != depths.end() && found->second == 0)
            {
                depths.erase(found);
            }
        }
    } cleanup{recursion_depths, this};
    RecursionGuard recursion{depth, _limits->evaluator_recursion};
    if (!recursion)
    {
        return runtime_err("evaluator recursion limit exceeded", node.span);
    }
    return variant_visit<EvalResult>(
        node.data,
        overloads{
            [&](const IntLit& d) -> EvalResult { return ok(Value::from_int(d.value)); },
            [&](const FloatLit& d) -> EvalResult { return ok(Value::from_float(d.value)); },
            [&](const BoolLit& d) -> EvalResult { return ok(Value::from_bool(d.value)); },
            [&](const NilLit&) -> EvalResult { return ok(Value::nil()); },
            [&](const EmptyLit&) -> EvalResult { return ok(Value::from_list({})); },
            [&](const PathLit& d) -> EvalResult { return ok(Value::from_path(d.value)); },
            [&](const StringLit& d) -> EvalResult { return eval_string_lit(d, env); },
            [&](const EnvVar& d) -> EvalResult
            {
                const char* val = std::getenv(d.name.c_str());
                if (!val)
                {
                    return ok(Value::nil());
                }
                return ok(Value::from_string(val));
            },
            [&](const Ident& d) -> EvalResult
            {
                auto v = env.lookup(d.name);
                if (!v)
                {
                    return runtime_err("undefined name '" + d.name + "'", node.span);
                }
                return ok(std::move(*v));
            },
            [&](const WildcardPat&) -> EvalResult { return ok(Value::nil()); },
            [&](const ClosureArgRef& d) -> EvalResult
            {
                if (d.is_all)
                {
                    auto v = env.lookup("$");
                    return v ? ok(*v) : ok(Value::nil());
                }
                auto v = env.lookup("$" + std::to_string(d.index));
                return v ? ok(*v)
                         : runtime_err("closure arg $" + std::to_string(d.index) + " not in scope",
                                       node.span);
            },
            [&](const ClosureArgDynamic& d) -> EvalResult
            {
                auto idx_res = eval(d.index_expr, env);
                if (!idx_res)
                {
                    return idx_res;
                }
                if (idx_res->kind() != ValueKind::Int)
                {
                    return runtime_err("closure arg index must be Int", node.span);
                }
                auto v = env.lookup("$" + std::to_string(idx_res->as_int()));
                return v ? ok(*v) : runtime_err("closure arg index out of range", node.span);
            },
            [&](const BinExpr& d) -> EvalResult { return eval_binop(d, env); },
            [&](const UnExpr& d) -> EvalResult { return eval_unop(d, env); },
            [&](const AssignExpr& d) -> EvalResult { return eval_assign(d, env); },
            [&](const Block& d) -> EvalResult { return eval_block(d, env); },
            [&](const IfExpr& d) -> EvalResult { return eval_if(d, env); },
            [&](const GuardExpr& d) -> EvalResult { return eval_guard(d, env); },
            [&](const GuardLetExpr& d) -> EvalResult { return eval_guard_let(d, env); },
            [&](const LetDecl& d) -> EvalResult
            {
                auto result = eval_let_decl(d, env);
                if (result && d.modifier.is_export && !d.name.empty())
                {
                    std::scoped_lock lock(_module_mutex);
                    _module_exports.insert(d.name);
                }
                if (result && d.modifier.is_internal && !d.name.empty())
                {
                    std::scoped_lock lock(_module_mutex);
                    _module_internals.insert(d.name);
                }
                return result;
            },
            [&](const LazyExpr& d) -> EvalResult
            {
                ClosureVal cv;
                cv.body = closure_node_ref(d.body, _program_keepalive);
                cv.env = env.shared_from_this();
                return ok(Value::from_closure(std::move(cv)));
            },
            [&](const ReturnExpr& d) -> EvalResult
            {
                Value v = Value::nil();
                if (d.value)
                {
                    auto res = eval(d.value, env);
                    if (!res)
                    {
                        return res;
                    }
                    v = std::move(*res);
                }
                return std::unexpected(EvalSignal{ReturnSignal{std::move(v)}});
            },
            [&](const ThrowExpr& d) -> EvalResult
            {
                Value inner = Value::nil();
                if (d.value)
                {
                    auto res = eval(d.value, env);
                    if (!res)
                    {
                        return res;
                    }
                    inner = std::move(*res);
                }
                std::string type_name;
                if (d.type_ && d.type_->template is<Ident>())
                {
                    type_name = d.type_->template get<Ident>().name;
                }
                else
                {
                    type_name = inner.type_name();
                }
                return throw_err(Value::from_error(std::move(type_name), std::move(inner)));
            },
            [&](const RefExpr& d) -> EvalResult
            {
                if (!d.target)
                {
                    return runtime_err("ref expression target must be a binding or field",
                                       node.span);
                }
                RefVal rv;
                rv.mode = RefVal::Mode::Borrow;
                std::weak_ptr<Environment> weak_env = env.shared_from_this();
                if (d.target->template is<Ident>())
                {
                    std::string name = d.target->template get<Ident>().name;
                    rv.borrow_get = [weak_env, name]() -> std::shared_ptr<Value>
                    {
                        auto captured = weak_env.lock();
                        if (!captured) return nullptr;
                        auto value = captured->lookup(name);
                        return value ? std::make_shared<Value>(std::move(*value)) : nullptr;
                    };
                    rv.borrow_set = [weak_env, name](std::shared_ptr<Value> value) -> bool
                    {
                        auto captured = weak_env.lock();
                        return captured && value ? captured->assign(name, std::move(*value))
                                                 : false;
                    };
                    return ok(Value::from_ref(std::move(rv)));
                }
                if (auto source_name = field_ref_source_name(d.target.get()))
                {
                    auto source = parse_field_ref_source(*source_name);
                    if (!source)
                    {
                        return runtime_err("ref expression target must be a binding or field",
                                           node.span);
                    }
                    FieldRefSource field_source = std::move(*source);
                    auto limits = _limits;
                    rv.borrow_get = [weak_env, field_source, limits]() -> std::shared_ptr<Value>
                    {
                        auto captured = weak_env.lock();
                        if (!captured) return nullptr;
                        auto value = lookup_field_ref_value(*captured, field_source, limits);
                        return value ? std::make_shared<Value>(std::move(*value)) : nullptr;
                    };
                    rv.borrow_set = [weak_env, field_source](std::shared_ptr<Value> value) -> bool
                    {
                        auto captured = weak_env.lock();
                        return captured && value ? write_field_ref_value(*captured, field_source,
                                                                         std::move(*value))
                                                 : false;
                    };
                    return ok(Value::from_ref(std::move(rv)));
                }
                return runtime_err("ref expression target must be a binding or field", node.span);
            },
            [&](const FuncExpr& d) -> EvalResult { return eval_func_expr(d, env); },
            [&](const StructExpr& d) -> EvalResult { return eval_struct_expr(d, env); },
            [&](const EnumExpr&) -> EvalResult { return ok(Value::nil()); },
            [&](const CallExpr& d) -> EvalResult { return eval_call(d, env); },
            [&](const FieldAccess& d) -> EvalResult { return eval_field(d, env); },
            [&](const PipeExpr& d) -> EvalResult { return eval_pipe(d, env); },
            [&](const NullCoalExpr& d) -> EvalResult
            {
                auto lhs = eval(d.opt, env);
                if (!lhs)
                {
                    return lhs;
                }
                bool async_result = false;
                if (lhs->kind() == ValueKind::Async)
                {
                    auto forced = force_async(*lhs, d.opt ? d.opt->span : SourceSpan{});
                    if (!forced)
                    {
                        return forced;
                    }
                    *lhs = std::move(*forced);
                    async_result = true;
                }
                if (!lhs->is_nil())
                {
                    return async_result ? ok(Value::from_async(std::move(*lhs))) : lhs;
                }
                auto fallback = eval(d.fallback, env);
                if (!fallback || !async_result)
                {
                    return fallback;
                }
                if (fallback->kind() == ValueKind::Async)
                {
                    return fallback;
                }
                return ok(Value::from_async(std::move(*fallback)));
            },
            [&](const IsExpr& d) -> EvalResult
            {
                auto lhs = eval(d.expr, env);
                if (!lhs)
                {
                    return lhs;
                }
                bool async_result = false;
                if (lhs->kind() == ValueKind::Async)
                {
                    auto forced = force_async(*lhs, d.expr ? d.expr->span : SourceSpan{});
                    if (!forced)
                    {
                        return forced;
                    }
                    *lhs = std::move(*forced);
                    async_result = true;
                }
                auto finish = [&](Value value) -> EvalResult
                {
                    return async_result ? ok(Value::from_async(std::move(value)))
                                        : ok(std::move(value));
                };
                if (d.type_expr && d.type_expr->template is<NamedTypeExpr>())
                {
                    const auto& nt = d.type_expr->template get<NamedTypeExpr>();
                    return finish(Value::from_bool(lhs->type_name() == nt.name));
                }
                return finish(Value::from_bool(false));
            },
            [&](const MatchExpr& d) -> EvalResult { return eval_match(d, env); },
            [&](const ClosureExpr& d) -> EvalResult { return eval_closure(d, env); },
            [&](const CaseClosure& d) -> EvalResult { return eval_case_closure(d, env); },
            [&](const TryExpr& d) -> EvalResult { return eval_try(d, env); },
            [&](const CatchExpr& d) -> EvalResult { return eval_catch(d, env); },
            [&](const AwaitExpr& d) -> EvalResult
            {
                auto awaited = eval(d.expr, env);
                if (!awaited)
                {
                    return awaited;
                }
                if (awaited->kind() != ValueKind::Async)
                {
                    if (awaited->kind() == ValueKind::List)
                    {
                        std::vector<Value> joined;
                        joined.reserve(awaited->as_list().size());
                        for (const auto& elem : awaited->as_list())
                        {
                            if (elem.kind() != ValueKind::Async)
                            {
                                return runtime_err("await pack element is not async",
                                                   d.expr ? d.expr->span : SourceSpan{});
                            }
                            Value forced_elem = elem;
                            auto forced =
                                force_async(forced_elem, d.expr ? d.expr->span : SourceSpan{});
                            if (!forced)
                            {
                                return forced;
                            }
                            joined.push_back(std::move(*forced));
                        }
                        return ok(Value::from_list(std::move(joined)));
                    }
                    return runtime_err("await operand is not async",
                                       d.expr ? d.expr->span : SourceSpan{});
                }
                return force_async(*awaited, d.expr ? d.expr->span : SourceSpan{});
            },
            [&](const TupleLit& d) -> EvalResult { return eval_tuple_lit(d, env); },
            [&](const DictLit& d) -> EvalResult { return eval_dict_lit(d, env); },
            [&](const RangeExpr& d) -> EvalResult { return eval_range(d, env); },
            [&](const PackBroadcast& d) -> EvalResult { return eval_pack_broadcast(d, env); },
            [&](const ModuleDecl& d) -> EvalResult
            {
                if (_module_reg) _module_reg->set_current(d.path);
                return ok(Value::nil());
            },
            [&](const ImportDecl& d) -> EvalResult { return eval_import(d, env); },
            [&](const ExportDecl& d) -> EvalResult
            {
                auto result = eval(d.inner, env);
                if (d.inner && d.inner->template is<LetDecl>())
                {
                    std::scoped_lock lock(_module_mutex);
                    _module_exports.insert(d.inner->template get<LetDecl>().name);
                }
                return result;
            },
            [&](const ExtendDecl& d) -> EvalResult
            {
                std::string tn = type_node_name(d.target_type.get());
                std::string constrained_trait;
                std::string constrained_param;
                if (d.type_params && d.type_params->template is<GenericTypeParams>())
                {
                    const auto& g = d.type_params->template get<GenericTypeParams>();
                    if (!g.params.empty())
                    {
                        const auto& tp = g.params.front();
                        constrained_param = tp.name;
                        if (tp.is_any && tp.constraint)
                        {
                            constrained_trait = type_node_name(tp.constraint.get());
                        }
                    }
                }
                const bool is_trait_scoped = !constrained_trait.empty() &&
                                             !constrained_param.empty() && constrained_param == tn;
                std::set<std::string> seen_methods;
                for (const auto& m : d.members)
                {
                    if (!m || !m->template is<LetDecl>())
                    {
                        continue;
                    }
                    const auto& ld = m->template get<LetDecl>();
                    if (!ld.value || !ld.value->template is<FuncExpr>())
                    {
                        continue;
                    }
                    if (!seen_methods.insert(ld.name).second)
                    {
                        return runtime_err("duplicate method '" + ld.name + "'",
                                           ld.value ? ld.value->span : SourceSpan{});
                    }
                    auto cl = eval(ld.value, env);
                    if (cl && cl->kind() == ValueKind::Closure)
                    {
                        cl->as_closure().name = ld.name;
                        Value method = std::move(*cl);
                        if (is_trait_scoped)
                        {
                            std::scoped_lock lock(_entity_mutex);
                            if (_trait_methods_impls[constrained_trait].contains(ld.name))
                            {
                                return runtime_err("duplicate method '" + ld.name + "'",
                                                   ld.value->span);
                            }
                            _trait_methods_impls[constrained_trait][ld.name] = std::move(method);
                        }
                        else
                        {
                            std::scoped_lock lock(_entity_mutex);
                            if (_methods[tn].contains(ld.name))
                            {
                                return runtime_err("duplicate method '" + ld.name + "'",
                                                   ld.value->span);
                            }
                            _methods[tn][ld.name] = std::move(method);
                            _type_methods[tn].insert(ld.name);
                            const auto& provided = _type_methods[tn];
                            for (const auto& [trait, reqs] : _trait_methods)
                            {
                                if (reqs.empty())
                                {
                                    continue;
                                }
                                bool all = true;
                                for (const auto& req : reqs)
                                {
                                    if (!provided.contains(req))
                                    {
                                        all = false;
                                        break;
                                    }
                                }
                                if (all)
                                {
                                    _type_traits[tn].insert(trait);
                                }
                            }
                        }
                    }
                }
                return ok(Value::nil());
            },
            [&](const TraitDecl& d) -> EvalResult
            {
                {
                    std::scoped_lock lock(_entity_mutex);
                    if (env.has_local(d.name) || _user_declared_traits.contains(d.name) ||
                        _trait_aliases.contains(d.name))
                    {
                        return runtime_err("duplicate binding '" + d.name + "'",
                                           d.type_params ? d.type_params->span : SourceSpan{});
                    }
                    _declared_traits.insert(d.name);
                    _user_declared_traits.insert(d.name);
                }
                std::set<std::string> seen_members;
                std::set<std::string> seen_methods;
                for (const auto& m : d.members)
                {
                    if (m && m->template is<LetDecl>())
                    {
                        const auto& ld = m->template get<LetDecl>();
                        if (ld.value && ld.value->template is<FuncExpr>())
                        {
                            if (!seen_methods.insert(ld.name).second)
                            {
                                return runtime_err("duplicate method '" + ld.name + "'",
                                                   ld.value->span);
                            }
                            if (!seen_members.insert(ld.name).second)
                            {
                                return runtime_err("duplicate trait member '" + ld.name + "'",
                                                   ld.value->span);
                            }
                            _entities.define_trait_method(d.name, ld.name);
                        }
                    }
                    else if (m && m->template is<AssociatedTypeDecl>())
                    {
                        const auto& at = m->template get<AssociatedTypeDecl>();
                        if (!seen_members.insert(at.name).second)
                        {
                            return runtime_err("duplicate trait member '" + at.name + "'",
                                               at.type ? at.type->span : SourceSpan{});
                        }
                    }
                }
                return ok(Value::nil());
            },
            [&](const AssociatedTypeDecl&) -> EvalResult { return ok(Value::nil()); },
            [&](const TraitAliasDecl& d) -> EvalResult
            {
                if (env.has_local(d.name) || _user_declared_traits.contains(d.name) ||
                    _trait_aliases.contains(d.name))
                {
                    return runtime_err("duplicate binding '" + d.name + "'",
                                       d.type ? d.type->span : SourceSpan{});
                }
                std::string target = type_node_name(d.type.get());
                _trait_aliases.insert(d.name);
                if (!target.empty())
                {
                    _trait_alias_targets[d.name] = std::move(target);
                }
                return ok(Value::nil());
            },
            [&](const UseDecl& d) -> EvalResult
            {
                if (!d.is_expression)
                {
                    std::string target = type_node_name(d.replacement.get());
                    if (!target.empty())
                    {
                        std::scoped_lock lock(_entity_mutex);
                        _type_alias_targets[d.name] = std::move(target);
                    }
                }
                return ok(Value::nil());
            },
            [&](const Decorated& d) -> EvalResult
            {
                return runtime_err(
                    "unexpanded decorator '@" + d.decorator + "' cannot be evaluated", node.span);
            },
            [&](const MacroDecl& d) -> EvalResult
            {
                return runtime_err("macro declaration '" + d.name +
                                       "' requires macro collection before evaluation",
                                   node.span);
            },
            [&](const ScopedAnnot& d) -> EvalResult { return eval(d.inner, env); },
            [&](const DslBlock& d) -> EvalResult
            {
                return runtime_err("unexpanded " + std::string{dsl_block_context_name(d.context)} +
                                       " DSL block '#" + d.plugin + "' cannot be evaluated",
                                   node.span);
            },
            [&](const QuoteExpr&) -> EvalResult
            {
                return runtime_err("quote expression requires static macro expansion context",
                                   node.span);
            },
            [&](const SpliceExpr&) -> EvalResult
            {
                return runtime_err("splice expression requires surrounding quote context",
                                   node.span);
            },
            [&](const EmitExpr&) -> EvalResult
            {
                return runtime_err("emit expression requires static macro expansion context",
                                   node.span);
            },
            [&](const EmitDecl&) -> EvalResult
            {
                return runtime_err("emit declaration requires static macro expansion context",
                                   node.span);
            },
            [&](const NamedTypeExpr& d) -> EvalResult { return ok(Value::from_string(d.name)); },
            [&](const BindPat&) -> EvalResult { return ok(Value::nil()); },
            [&](const auto&) -> EvalResult
            { return runtime_err("unimplemented node kind in evaluator", node.span); }});
}

// ── Block
// ─────────────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_block(const Block& blk, Environment& env)
{
    auto scope = Environment::make_child(env.shared_from_this());
    Value last = Value::nil();
    for (const auto& stmt : blk.stmts)
    {
        auto res = eval(stmt, *scope);
        if (!res)
        {
            return res;
        }
        last = std::move(*res);
    }
    return ok(std::move(last));
}

// ── Let declaration
// ───────────────────────────────────────────────────────────
EvalResult Evaluator::eval_let_decl(const LetDecl& d, Environment& env)
{
    if (!d.name.empty() && !env.parent())
    {
        std::scoped_lock lock(_entity_mutex);
        if (_user_declared_traits.contains(d.name) || _trait_aliases.contains(d.name))
        {
            return runtime_err("duplicate binding '" + d.name + "'",
                               d.value ? d.value->span : SourceSpan{});
        }
    }

    Value val = Value::nil();
    bool is_mut = d.is_mut || (d.type_annot && d.type_annot->is<MutTypeExpr>());
    if (d.value && d.value->is<EnumExpr>())
    {
        const auto& enum_expr = d.value->get<EnumExpr>();
        env.define_value_entity(d.name, Value::nil(), is_mut);
        for (const auto& enum_case : enum_expr.cases)
        {
            if (enum_case.fields.empty())
            {
                env.define_value_entity(enum_case.name,
                                        Value::from_enum(EnumVal{d.name, enum_case.name, {}}));
                continue;
            }
            std::vector<std::string> field_names;
            field_names.reserve(enum_case.fields.size());
            for (const auto& field : enum_case.fields)
            {
                field_names.push_back(field.name);
            }
            ClosureVal cv;
            cv.name = enum_case.name;
            cv.native = [enum_name = d.name, case_name = enum_case.name,
                         field_names = std::move(field_names)](std::vector<Value> args)
            {
                auto fields = std::make_shared<std::map<std::string, Value>>();
                for (std::size_t i = 0; i < field_names.size(); ++i)
                {
                    (*fields)[field_names[i]] = i < args.size() ? std::move(args[i]) : Value::nil();
                }
                return std::make_unique<NativeCallResult>(NativeCallResult::value(
                    Value::from_enum(EnumVal{enum_name, case_name, std::move(fields)})));
            };
            env.define_value_entity(enum_case.name, Value::from_closure(std::move(cv)));
        }
        return ok(Value::nil());
    }
    if (d.value)
    {
        auto res = eval(d.value, env);
        if (!res)
        {
            return res;
        }
        val = std::move(*res);
        // If value is a closure, give it the name of the binding for better
        // errors
        if (val.kind() == ValueKind::Closure)
        {
            val.as_closure().name = d.name;
        }
        if (val.kind() == ValueKind::StructType)
        {
            val.as_struct_type().name = d.name;
        }
        // Apply ownership / `some` boxing implied by the type annotation.
        val = coerce_to_annotation(std::move(val), d.type_annot.get());
    }
    if (d.pattern)
    {
        if (!match_pattern(*d.pattern, val, env))
        {
            return runtime_err("pattern binding did not match", d.pattern->span);
        }
        return ok(Value::nil());
    }
    env.define_value_entity(d.name, std::move(val), is_mut);
    return ok(Value::nil());
}

// ── FuncExpr
// ──────────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_func_expr(const FuncExpr& d, Environment& env)
{
    ClosureVal cv;
    cv.has_signature_params = true;
    cv.params.reserve(d.params.size());
    for (const auto& param : d.params)
    {
        cv.params.push_back(closure_param_from_ast(param, _program_keepalive));
    }
    cv.body = closure_node_ref(d.body, _program_keepalive);
    cv.return_type = runtime_type_annotation_from_ast(d.return_type.get());
    cv.env = env.shared_from_this();
    return ok(Value::from_closure(std::move(cv)));
}

// ── Struct declaration
// ────────────────────────────────────────────────────────
EvalResult Evaluator::eval_struct_expr(const StructExpr& d, Environment& env)
{
    std::set<std::string> seen_fields;
    for (const auto& field : d.fields)
    {
        if (!seen_fields.insert(field.name).second)
        {
            return runtime_err("duplicate field '" + field.name + "'",
                               field.type_annot ? field.type_annot->span : SourceSpan{});
        }
    }

    StructTypeVal sv;
    if (d.type_params && d.type_params->is<GenericTypeParams>())
    {
        for (const auto& param : d.type_params->get<GenericTypeParams>().params)
        {
            sv.type_param_names.push_back(param.name);
        }
    }
    sv.field_names.reserve(d.fields.size());
    for (const auto& field : d.fields)
    {
        sv.field_names.push_back(field.name);
    }
    sv.env = env.shared_from_this();
    return ok(Value::from_struct_type(std::move(sv)));
}

EvalResult Evaluator::call_closure(ClosureVal& fn, std::vector<Value> args,
                                   std::vector<std::string> arg_names, SourceSpan call_site,
                                   Environment* caller_env, std::vector<std::string> ref_sources,
                                   bool force_async_body)
{
    // Native functions
    if (fn.native)
    {
        auto native_result = fn.native(std::move(args));
        if (!native_result)
        {
            return ok(Value::nil());
        }
        switch (native_result->kind())
        {
            case NativeCallResult::Kind::Value:
                return ok(std::move(native_result->value()));
            case NativeCallResult::Kind::Throw:
                return throw_err(std::move(native_result->value()));
            case NativeCallResult::Kind::RuntimeError:
            {
                auto span = native_result->span();
                return runtime_err(native_result->message(), span.is_valid() ? span : call_site);
            }
        }
    }

    // Case closures — pattern dispatch
    if (fn.is_case_closure)
    {
        Value subject = args.empty() ? Value::nil() : std::move(args[0]);
        if (!fn.arms.empty())
        {
            for (const auto& arm : fn.arms)
            {
                auto scope = Environment::make_child(fn.env);
                if (arm.body && match_pattern(*arm.body, subject, *scope))
                {
                    if (arm.guard)
                    {
                        auto g = eval_closure_guard(arm.guard, *scope, *this, "case");
                        if (!g)
                        {
                            return g;
                        }
                        if (!g->as_bool())
                        {
                            continue;
                        }
                    }
                    auto res = eval_closure_fragment(arm.result, *this, *scope);
                    if (!res)
                    {
                        if (std::holds_alternative<ReturnSignal>(res.error()))
                        {
                            return ok(std::get<ReturnSignal>(res.error()).value);
                        }
                        return res;
                    }
                    return res;
                }
            }
        }
        return runtime_err("no matching case arm", call_site);
    }

    if (!force_async_body && is_async_annotation(fn.return_type))
    {
        Value callable = Value::from_closure(std::move(fn));
        return ok(Value::from_async_call(
            std::move(callable), std::move(args), std::move(arg_names), call_site,
            caller_env ? caller_env->shared_from_this() : nullptr, std::move(ref_sources)));
    }

    // Regular closure
    if (!fn.body)
    {
        return ok(Value::nil());
    }
    bool async_arg_result = false;
    if (fn.has_signature_params)
    {
        for (std::size_t i = 0; i < args.size() && i < fn.params.size(); ++i)
        {
            if (args[i].kind() == ValueKind::Async && !is_async_annotation(fn.params[i].type_annot))
            {
                auto forced = force_async(args[i], call_site);
                if (!forced)
                {
                    return forced;
                }
                args[i] = std::move(*forced);
                async_arg_result = true;
            }
        }
    }
    auto make_return_ref = [&](const std::string& param_name) -> std::optional<Value>
    {
        if (!is_ref_annotation(fn.return_type) || !fn.has_signature_params || !caller_env)
        {
            return std::nullopt;
        }
        for (std::size_t i = 0; i < fn.params.size(); ++i)
        {
            if (fn.params[i].name != param_name || !fn.params[i].is_ref || i >= ref_sources.size())
            {
                continue;
            }
            RefVal rv;
            rv.mode = RefVal::Mode::Borrow;
            std::weak_ptr<Environment> weak_env = caller_env->shared_from_this();
            std::string source_name = ref_sources[i];
            if (auto field_source = parse_field_ref_source(source_name))
            {
                FieldRefSource source = std::move(*field_source);
                auto limits = _limits;
                rv.borrow_get = [weak_env, source, limits]() -> std::shared_ptr<Value>
                {
                    auto captured = weak_env.lock();
                    if (!captured) return nullptr;
                    auto value = lookup_field_ref_value(*captured, source, limits);
                    return value ? std::make_shared<Value>(std::move(*value)) : nullptr;
                };
                rv.borrow_set = [weak_env, source](std::shared_ptr<Value> value) -> bool
                {
                    auto captured = weak_env.lock();
                    return captured && value
                               ? write_field_ref_value(*captured, source, std::move(*value))
                               : false;
                };
                return Value::from_ref(std::move(rv));
            }
            if (!source_name.empty())
            {
                rv.borrow_get = [weak_env, source_name]() -> std::shared_ptr<Value>
                {
                    auto captured = weak_env.lock();
                    if (!captured) return nullptr;
                    auto value = captured->lookup(source_name);
                    return value ? std::make_shared<Value>(std::move(*value)) : nullptr;
                };
                rv.borrow_set = [weak_env, source_name](std::shared_ptr<Value> value) -> bool
                {
                    auto captured = weak_env.lock();
                    return captured && value ? captured->assign(source_name, std::move(*value))
                                             : false;
                };
                return Value::from_ref(std::move(rv));
            }
        }
        return std::nullopt;
    };
    auto finish_regular_closure = [&](Value value) -> EvalResult
    {
        if (const auto* return_name = trailing_ref_return_name(fn.body.get()))
        {
            if (auto ref = make_return_ref(*return_name))
            {
                return ok(std::move(*ref));
            }
        }
        Value coerced = coerce_to_annotation(std::move(value), fn.return_type);
        if (async_arg_result && coerced.kind() != ValueKind::Async)
        {
            return ok(Value::from_async(std::move(coerced)));
        }
        return ok(std::move(coerced));
    };
    auto scope = Environment::make_child(fn.env);
    std::vector<std::pair<std::string, FieldRefSource>> pending_field_ref_writebacks;

    // Bind parameters
    if (fn.has_signature_params)
    {
        // Use named matching only if the CALLER supplied at least one named
        // arg. Positional calling (e.g. double(21)) should always work.
        bool caller_named = std::any_of(arg_names.begin(), arg_names.end(),
                                        [](const std::string& n) { return !n.empty(); });
        if (caller_named)
        {
            std::set<std::string> param_names;
            for (const auto& p : fn.params)
            {
                if (!p.name.empty()) param_names.insert(p.name);
            }
            std::set<std::string> seen_arg_names;
            for (const auto& name : arg_names)
            {
                if (name.empty()) continue;
                if (!param_names.contains(name))
                {
                    return runtime_err("unknown named argument '" + name + "'", call_site);
                }
                if (!seen_arg_names.insert(name).second)
                {
                    return runtime_err("duplicate named argument '" + name + "'", call_site);
                }
            }
        }
        bool named = caller_named && !fn.params.empty() && !fn.params[0].name.empty();
        if (named)
        {
            for (std::size_t i = 0; i < fn.params.size(); ++i)
            {
                const auto& p = fn.params[i];
                Value val = Value::nil();
                bool found = false;
                for (std::size_t j = 0; j < arg_names.size(); ++j)
                {
                    if (arg_names[j] == p.name)
                    {
                        val = std::move(args[j]);
                        found = true;
                        break;
                    }
                }
                if (!found && p.default_val)
                {
                    auto dv = eval_closure_fragment(p.default_val, *this, *scope);
                    if (!dv)
                    {
                        return dv;
                    }
                    val = std::move(*dv);
                    found = true;
                }
                if (!found)
                {
                    return runtime_err("missing named argument '" + p.name + "'", call_site);
                }
                if (p.is_ref)
                {
                    bool is_mut_ref = ref_annotation_allows_write(p.type_annot);
                    if (!is_mut_ref)
                    {
                        scope->define(p.name, std::move(val));
                        continue;
                    }
                    std::string source_name;
                    for (std::size_t j = 0; j < arg_names.size() && j < ref_sources.size(); ++j)
                    {
                        if (arg_names[j] == p.name)
                        {
                            source_name = ref_sources[j];
                            break;
                        }
                    }
                    if (auto field_source = parse_field_ref_source(source_name))
                    {
                        auto field_value =
                            caller_env ? lookup_field_ref_value(*caller_env, *field_source, _limits)
                                       : std::nullopt;
                        if (!field_value)
                        {
                            return runtime_err("ref argument must be a mutable "
                                               "binding or field",
                                               call_site);
                        }
                        scope->define(p.name, std::move(*field_value), true);
                        pending_field_ref_writebacks.emplace_back(p.name, std::move(*field_source));
                    }
                    else if (!caller_env || source_name.empty() ||
                             !scope->define_alias(p.name, *caller_env, source_name))
                    {
                        return runtime_err("ref argument must be a mutable binding or field",
                                           call_site);
                    }
                }
                else
                {
                    scope->define(p.name, std::move(val));
                }
            }
        }
        else
        {
            for (std::size_t i = 0; i < fn.params.size(); ++i)
            {
                const auto& p = fn.params[i];
                Value val = Value::nil();
                if (i < args.size())
                {
                    val = std::move(args[i]);
                }
                else if (p.default_val)
                {
                    auto dv = eval_closure_fragment(p.default_val, *this, *scope);
                    if (!dv)
                    {
                        return dv;
                    }
                    val = std::move(*dv);
                }
                else
                {
                    return runtime_err("too few arguments", call_site);
                }
                std::string param_name = p.name.empty() ? ("_p" + std::to_string(i)) : p.name;
                if (p.is_ref)
                {
                    bool is_mut_ref = ref_annotation_allows_write(p.type_annot);
                    if (!is_mut_ref)
                    {
                        scope->define(param_name, std::move(val));
                        continue;
                    }
                    std::string source_name =
                        i < ref_sources.size() ? ref_sources[i] : std::string{};
                    if (auto field_source = parse_field_ref_source(source_name))
                    {
                        auto field_value =
                            caller_env ? lookup_field_ref_value(*caller_env, *field_source, _limits)
                                       : std::nullopt;
                        if (!field_value)
                        {
                            return runtime_err("ref argument must be a mutable "
                                               "binding or field",
                                               call_site);
                        }
                        scope->define(param_name, std::move(*field_value), true);
                        pending_field_ref_writebacks.emplace_back(param_name,
                                                                  std::move(*field_source));
                    }
                    else if (!caller_env || source_name.empty() ||
                             !scope->define_alias(param_name, *caller_env, source_name))
                    {
                        return runtime_err("ref argument must be a mutable binding or field",
                                           call_site);
                    }
                }
                else
                {
                    scope->define(param_name, std::move(val));
                }
            }
        }
    }
    else
    {
        // ClosureExpr — plain string param names
        for (std::size_t i = 0; i < fn.param_names.size(); ++i)
        {
            Value val = i < args.size() ? std::move(args[i]) : Value::nil();
            scope->define(fn.param_names[i], std::move(val));
        }
    }

    // Bind $0, $1, … and $ for closure-shorthand access
    for (std::size_t i = 0; i < args.size(); ++i)
    {
        scope->define("$" + std::to_string(i), args.size() > i ? args[i] : Value::nil());
    }
    scope->define("$", Value::from_list(std::vector<Value>{args}));

    auto res = eval_closure_fragment(fn.body, *this, *scope);
    for (const auto& [param_name, source] : pending_field_ref_writebacks)
    {
        auto updated = scope->lookup(param_name);
        if (!caller_env || !updated ||
            !write_field_ref_value(*caller_env, source, std::move(*updated)))
        {
            return runtime_err("ref argument field writeback failed", call_site);
        }
    }
    if (!res)
    {
        if (std::holds_alternative<ReturnSignal>(res.error()))
        {
            Value returned = std::move(std::get<ReturnSignal>(res.error()).value);
            return finish_regular_closure(std::move(returned));
        }
        return res;
    }
    return finish_regular_closure(std::move(*res));
}

// ── If expression
// ─────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_if(const IfExpr& d, Environment& env)
{
    auto cond = eval(d.cond, env);
    if (!cond)
    {
        return cond;
    }
    bool async_result = false;
    if (cond->kind() == ValueKind::Async)
    {
        auto forced = force_async(*cond, d.cond ? d.cond->span : SourceSpan{});
        if (!forced)
        {
            return forced;
        }
        *cond = std::move(*forced);
        async_result = true;
    }
    auto finish = [&](EvalResult result) -> EvalResult
    {
        if (!result || !async_result || result->kind() == ValueKind::Async)
        {
            return result;
        }
        return ok(Value::from_async(std::move(*result)));
    };
    if (cond->is_truthy())
    {
        return finish(eval(d.then_, env));
    }
    if (d.else_)
    {
        return finish(eval(d.else_, env));
    }
    return finish(ok(Value::nil()));
}

// ── Guard
// ─────────────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_guard(const GuardExpr& d, Environment& env)
{
    auto cond = eval(d.cond, env);
    if (!cond)
    {
        return cond;
    }
    if (cond->kind() == ValueKind::Async)
    {
        auto forced = force_async(*cond, d.cond ? d.cond->span : SourceSpan{});
        if (!forced)
        {
            return forced;
        }
        *cond = std::move(*forced);
    }
    if (cond->is_truthy())
    {
        return ok(Value::nil());
    }
    // Condition failed — run else block which must exit (return / throw)
    auto res = eval(d.else_, env);
    if (!res)
    {
        return res;
    }
    return runtime_err("guard else block must exit", d.else_ ? d.else_->span : SourceSpan{});
}

EvalResult Evaluator::eval_guard_let(const GuardLetExpr& d, Environment& env)
{
    auto val = eval(d.value, env);
    if (!val)
    {
        return val;
    }
    if (val->kind() == ValueKind::Async)
    {
        auto forced = force_async(*val, d.value ? d.value->span : SourceSpan{});
        if (!forced)
        {
            return forced;
        }
        *val = std::move(*forced);
    }
    if (!val->is_nil())
    {
        env.define_value_entity(d.name, std::move(*val));
        return ok(Value::nil());
    }
    // Nil — run else
    auto res = eval(d.else_, env);
    if (!res)
    {
        return res;
    }
    return runtime_err("guard else block must exit", d.else_ ? d.else_->span : SourceSpan{});
}

// ── Pattern matching
// ──────────────────────────────────────────────────────────
bool Evaluator::match_pattern(const Node& pat, const Value& val, Environment& out_env)
{
    return variant_visit<bool>(
        pat.data,
        overloads{[](const WildcardPat&) -> bool { return true; },
                  [&](const BindPat& d) -> bool
                  {
                      out_env.define_value_entity(d.name, val);
                      return true;
                  },
                  [&](const ValuePat& d) -> bool
                  {
                      if (val.kind() == ValueKind::Enum && d.expr && d.expr->is<Ident>())
                      {
                          return val.as_enum().case_name == d.expr->get<Ident>().name;
                      }
                      auto res = eval(d.expr, out_env);
                      if (!res)
                      {
                          return false;
                      }
                      return *res == val;
                  },
                  [&](const TypePat& d) -> bool
                  {
                      if (d.strict)
                      {
                          std::string expected;
                          if (d.type_expr && d.type_expr->template is<NamedTypeExpr>())
                          {
                              expected = d.type_expr->template get<NamedTypeExpr>().name;
                          }
                          bool matches = val.type_name() == expected;
                          if (matches && !d.binding.empty())
                          {
                              Value bound = (val.kind() == ValueKind::Error && val.as_error().inner)
                                                ? *val.as_error().inner
                                                : val;
                              out_env.define_value_entity(d.binding, std::move(bound));
                          }
                          return matches;
                      }
                      if (!value_matches_type_pattern(val, d.type_expr.get()))
                      {
                          return false;
                      }
                      return !d.pattern || match_pattern(*d.pattern, val, out_env);
                  },
                  [&](const NestedPat& d) -> bool
                  {
                      if (val.kind() == ValueKind::Enum && d.base && d.nested &&
                          match_pattern(*d.base, val, out_env))
                      {
                          Value payload = Value::from_named_tuple(
                              val.as_enum().fields ? *val.as_enum().fields
                                                   : std::map<std::string, Value>{});
                          return match_pattern(*d.nested, payload, out_env);
                      }
                      return match_pattern(*d.base, val, out_env) &&
                             match_pattern(*d.nested, val, out_env);
                  },
                  [&](const NamedTuplePat& d) -> bool
                  {
                      if (val.kind() != ValueKind::NamedTuple &&
                          val.kind() != ValueKind::StructInstance)
                      {
                          return false;
                      }
                      for (const auto& f : d.fields)
                      {
                          Value field_val;
                          if (val.kind() == ValueKind::NamedTuple)
                          {
                              const auto& tup = val.as_named_tuple();
                              auto it = tup.find(f.name);
                              if (it == tup.end())
                              {
                                  return false;
                              }
                              field_val = it->second;
                          }
                          else
                          {
                              const auto& fields = val.as_struct_instance().fields;
                              if (!fields)
                              {
                                  return false;
                              }
                              auto it = fields->find(f.name);
                              if (it == fields->end())
                              {
                                  return false;
                              }
                              field_val = it->second;
                          }
                          if (f.value_pat)
                          {
                              if (!match_pattern(*f.value_pat, field_val, out_env))
                              {
                                  return false;
                              }
                          }
                          else
                          {
                              out_env.define_value_entity(f.name, field_val);
                          }
                      }
                      return true;
                  },
                  [&](const ListPat& d) -> bool
                  {
                      if (val.kind() != ValueKind::List)
                      {
                          return false;
                      }
                      const auto& elems = val.as_list();
                      std::size_t n = elems.size();
                      std::size_t np = d.elements.size();
                      if (np == 0)
                      {
                          return n == 0;
                      }

                      // Count non-pack elements
                      std::size_t fixed = 0;
                      int pack_idx = -1;
                      for (std::size_t i = 0; i < np; ++i)
                      {
                          if (d.elements[i].is_pack)
                          {
                              pack_idx = static_cast<int>(i);
                          }
                          else
                          {
                              ++fixed;
                          }
                      }

                      if (pack_idx == -1 && n != fixed)
                      {
                          return false;
                      }
                      if (pack_idx >= 0 && n < fixed)
                      {
                          return false;
                      }

                      if (pack_idx == -1)
                      {
                          for (std::size_t i = 0; i < np; ++i)
                          {
                              if (!match_pattern(*d.elements[i].pat, elems[i], out_env))
                              {
                                  return false;
                              }
                          }
                      }
                      else
                      {
                          // Elements before pack
                          for (int i = 0; i < pack_idx; ++i)
                          {
                              if (!match_pattern(*d.elements[static_cast<std::size_t>(i)].pat,
                                                 elems[static_cast<std::size_t>(i)], out_env))
                              {
                                  return false;
                              }
                          }
                          // Pack itself
                          std::size_t pack_size = n - fixed;
                          std::vector<Value> pack_elems(elems.begin() + pack_idx,
                                                        elems.begin() +
                                                            static_cast<std::ptrdiff_t>(pack_idx) +
                                                            static_cast<std::ptrdiff_t>(pack_size));
                          if (!match_pattern(*d.elements[static_cast<std::size_t>(pack_idx)].pat,
                                             Value::from_list(std::move(pack_elems)), out_env))
                          {
                              return false;
                          }
                          // Elements after pack
                          for (std::size_t i = static_cast<std::size_t>(pack_idx) + 1; i < np; ++i)
                          {
                              std::size_t src = n - (np - i);
                              if (!match_pattern(*d.elements[i].pat, elems[src], out_env))
                              {
                                  return false;
                              }
                          }
                      }
                      return true;
                  },
                  [](const auto&) -> bool { return false; }});
}

bool Evaluator::value_implements_trait(const Value& val, const std::string& trait) const
{
    std::string resolved_trait = trait;
    {
        std::scoped_lock lock(_entity_mutex);
        if (auto alias = _trait_alias_targets.find(resolved_trait);
            alias != _trait_alias_targets.end())
        {
            resolved_trait = alias->second;
        }
    }
    if (val.kind() == ValueKind::Some)
    {
        const auto& some = val.as_some();
        if (some.vtable && some.vtable->trait_name == resolved_trait)
        {
            return true;
        }
        if (some.inner)
        {
            return value_implements_trait(*some.inner, trait);
        }
    }
    const auto type_name = val.type_name();
    std::scoped_lock lock(_entity_mutex);
    auto it = _type_traits.find(type_name);
    return it != _type_traits.end() && it->second.contains(resolved_trait);
}

bool Evaluator::value_matches_type_pattern(const Value& val, const Node* type_expr) const
{
    if (!type_expr)
    {
        return false;
    }
    return variant_visit<bool>(
        type_expr->data, overloads{[&](const NamedTypeExpr& d) -> bool
                                   {
                                       bool is_declared_trait = false;
                                       std::string trait = d.name;
                                       {
                                           std::scoped_lock lock(_entity_mutex);
                                           if (auto alias = _trait_alias_targets.find(trait);
                                               alias != _trait_alias_targets.end())
                                           {
                                               trait = alias->second;
                                           }
                                           is_declared_trait = _declared_traits.contains(trait);
                                       }
                                       if (is_declared_trait)
                                       {
                                           return value_implements_trait(val, trait);
                                       }
                                       return val.type_name() == d.name;
                                   },
                                   [&](const AnyTypeExpr& d) -> bool
                                   { return value_matches_type_pattern(val, d.trait.get()); },
                                   [&](const SomeTypeExpr& d) -> bool
                                   { return value_matches_type_pattern(val, d.trait.get()); },
                                   [&](const TraitAndExpr& d) -> bool
                                   {
                                       return value_matches_type_pattern(val, d.left.get()) &&
                                              value_matches_type_pattern(val, d.right.get());
                                   },
                                   [&](const UnionTypeExpr& d) -> bool
                                   {
                                       return value_matches_type_pattern(val, d.left.get()) ||
                                              value_matches_type_pattern(val, d.right.get());
                                   },
                                   [&](const TraitNotExpr& d) -> bool
                                   { return !value_matches_type_pattern(val, d.inner.get()); },
                                   [&](const MutTypeExpr& d) -> bool
                                   { return value_matches_type_pattern(val, d.inner.get()); },
                                   [&](const OwnedTypeExpr& d) -> bool
                                   { return value_matches_type_pattern(val, d.inner.get()); },
                                   [&](const SharedTypeExpr& d) -> bool
                                   { return value_matches_type_pattern(val, d.inner.get()); },
                                   [&](const WeakTypeExpr& d) -> bool
                                   { return value_matches_type_pattern(val, d.inner.get()); },
                                   [](const auto&) -> bool { return false; }});
}

// ── Match expression
// ──────────────────────────────────────────────────────────
EvalResult Evaluator::eval_match(const MatchExpr& d, Environment& env)
{
    auto subject = eval(d.subject, env);
    if (!subject)
    {
        if (!std::holds_alternative<ThrowSignal>(subject.error()))
        {
            return subject;
        }
        subject = ok(std::get<ThrowSignal>(std::move(subject.error())).error);
    }
    bool async_result = false;
    if (subject->kind() == ValueKind::Async)
    {
        auto forced = force_async(*subject, d.subject ? d.subject->span : SourceSpan{});
        if (!forced)
        {
            return forced;
        }
        *subject = std::move(*forced);
        async_result = true;
    }
    auto finish = [&](EvalResult result) -> EvalResult
    {
        if (!result || !async_result || result->kind() == ValueKind::Async)
        {
            return result;
        }
        return ok(Value::from_async(std::move(*result)));
    };
    for (const auto& arm : d.arms)
    {
        auto scope = Environment::make_child(env.shared_from_this());
        if (match_pattern(*arm.body, *subject, *scope))
        {
            if (arm.guard)
            {
                auto g = eval_case_guard(arm.guard.get(), *scope, *this, "match");
                if (!g)
                {
                    return g;
                }
                if (!g->as_bool())
                {
                    continue;
                }
            }
            return finish(eval(arm.result, *scope));
        }
    }
    return runtime_err("no matching case arm for " + subject->to_debug(), d.subject->span);
}

// ── Closure expression
// ────────────────────────────────────────────────────────
EvalResult Evaluator::eval_closure(const ClosureExpr& d, Environment& env)
{
    ClosureVal cv;
    cv.param_names = d.params; // ClosureExpr has vector<string>
    cv.body = closure_node_ref(d.body, _program_keepalive);
    cv.env = env.shared_from_this();
    return ok(Value::from_closure(std::move(cv)));
}

// ── Case closure
// ──────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_case_closure(const CaseClosure& d, Environment& env)
{
    ClosureVal cv;
    cv.is_case_closure = true;
    cv.arms.reserve(d.arms.size());
    for (const auto& arm : d.arms)
    {
        cv.arms.push_back(closure_case_arm_from_ast(arm, _program_keepalive));
    }
    cv.env = env.shared_from_this();
    return ok(Value::from_closure(std::move(cv)));
}

// ── Try expression
// ────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_try(const TryExpr& d, Environment& env)
{
    auto res = eval(d.expr, env);
    bool async_result = false;
    auto wrap_success = [&](Value value) -> EvalResult
    { return async_result ? ok(Value::from_async(std::move(value))) : ok(std::move(value)); };
    if (res && res->kind() == ValueKind::Async)
    {
        async_result = true;
        res = force_async(*res, d.expr ? d.expr->span : SourceSpan{});
    }
    switch (d.kind)
    {
        case TryKind::Plain:
            // Propagate error as-is; unwrap success
            return res ? wrap_success(std::move(*res)) : res;
        case TryKind::Optional:
            if (!res)
            {
                if (std::holds_alternative<ThrowSignal>(res.error()))
                {
                    return wrap_success(Value::nil());
                }
                return res;
            }
            return wrap_success(std::move(*res));
        case TryKind::Force:
            if (!res)
            {
                // Crash (throw runtime error)
                std::string msg = "try! failed";
                if (std::holds_alternative<ThrowSignal>(res.error()))
                {
                    msg = "try! failed: " + std::get<ThrowSignal>(res.error()).error.to_display();
                }
                return runtime_err(msg, d.expr ? d.expr->span : SourceSpan{});
            }
            return wrap_success(std::move(*res));
    }
    return res;
}

// ── Catch expression
// ──────────────────────────────────────────────────────────
EvalResult Evaluator::eval_catch(const CatchExpr& d, Environment& env)
{
    auto res = eval(d.expr, env);
    bool async_result = false;
    auto wrap_success = [&](EvalResult result) -> EvalResult
    {
        if (!result || !async_result || result->kind() == ValueKind::Async)
        {
            return result;
        }
        return ok(Value::from_async(std::move(*result)));
    };
    if (res && res->kind() == ValueKind::Async)
    {
        async_result = true;
        res = force_async(*res, d.expr ? d.expr->span : SourceSpan{});
    }
    if (res)
    {
        return wrap_success(std::move(res));
    } // no error — pass through

    // Got an error — try each catch arm
    if (!std::holds_alternative<ThrowSignal>(res.error()))
    {
        return res; // ReturnSignal / GuardExit / RuntimeError — don't catch
    }
    Value& err = std::get<ThrowSignal>(res.error()).error;

    for (const auto& arm : d.arms)
    {
        auto scope = Environment::make_child(env.shared_from_this());
        if (!arm.type_pat)
        {
            // Catch-all
            if (!arm.binding.empty())
            {
                Value payload = (err.kind() == ValueKind::Error && err.as_error().inner)
                                    ? *err.as_error().inner
                                    : err;
                scope->define(arm.binding, std::move(payload));
            }
            return wrap_success(eval(arm.body, *scope));
        }
        if (value_matches_type_pattern(err, arm.type_pat.get()))
        {
            // Bind the inner payload of the error, not the error wrapper
            if (!arm.binding.empty())
            {
                Value payload = (err.kind() == ValueKind::Error && err.as_error().inner)
                                    ? *err.as_error().inner
                                    : err;
                scope->define(arm.binding, std::move(payload));
            }
            return wrap_success(eval(arm.body, *scope));
        }
    }
    if (async_result)
    {
        return ok(Value::from_async_throw(err));
    }
    return res; // no arm matched — re-throw
}

// ── Pipe expression
// ───────────────────────────────────────────────────────────
EvalResult Evaluator::eval_pipe(const PipeExpr& d, Environment& env)
{
    auto left = eval(d.left, env);
    if (!left)
    {
        return left;
    }
    bool async_result = false;
    if (left->kind() == ValueKind::Async)
    {
        auto forced = force_async(*left, d.left ? d.left->span : SourceSpan{});
        if (!forced)
        {
            return forced;
        }
        *left = std::move(*forced);
        async_result = true;
    }
    auto finish = [&](EvalResult result) -> EvalResult
    {
        if (!result || !async_result || result->kind() == ValueKind::Async)
        {
            return result;
        }
        return ok(Value::from_async(std::move(*result)));
    };

    // Inject left into right:
    // If right is an Ident → call it with left as argument
    // If right is a CallExpr with _ placeholder → substitute left for _
    // If right is a FieldAccess → do UFCS
    if (!d.right)
    {
        return left;
    }

    const Node& rhs = *d.right;

    // Simple case: `x |> f` → f(x)
    if (rhs.is<Ident>())
    {
        auto fn_opt = env.lookup(rhs.get<Ident>().name);
        if (!fn_opt)
        {
            return runtime_err("undefined name '" + rhs.get<Ident>().name + "'", rhs.span);
        }
        if (fn_opt->kind() == ValueKind::Closure)
        {
            return finish(call_closure(fn_opt->as_closure(), {std::move(*left)}, {}, rhs.span));
        }
        return runtime_err("pipe target '" + rhs.get<Ident>().name + "' is not a function");
    }

    // `x |> f(a, _, b)` — substitute _ with x in the call
    if (rhs.is<CallExpr>())
    {
        const auto& call = rhs.get<CallExpr>();

        // Evaluate callee and all other args, then inject left into _
        // placeholder
        auto callee_res = eval(call.callee, env);
        if (!callee_res)
        {
            return callee_res;
        }

        std::vector<Value> arg_vals;
        std::vector<std::string> arg_names;
        bool placed = false;
        for (const auto& arg : call.args)
        {
            if (!placed && arg.value && arg.value->is<WildcardPat>())
            {
                arg_vals.push_back(std::move(*left));
                arg_names.push_back(arg.name);
                placed = true;
            }
            else
            {
                auto av = eval(arg.value, env);
                if (!av)
                {
                    return av;
                }
                arg_vals.push_back(std::move(*av));
                arg_names.push_back(arg.name);
            }
        }
        if (!placed)
        {
            // No _ found — prepend
            arg_vals.insert(arg_vals.begin(), std::move(*left));
            arg_names.insert(arg_names.begin(), {});
        }

        if (callee_res->kind() == ValueKind::Closure)
        {
            return finish(call_closure(callee_res->as_closure(), std::move(arg_vals),
                                       std::move(arg_names), call.callee->span));
        }
        return runtime_err("pipe target is not callable");
    }

    // `x |> _.toString()` style — evaluate whole RHS in a scope where _ = x
    auto scope = Environment::make_child(env.shared_from_this());
    scope->define("_", std::move(*left));
    return finish(eval(rhs, *scope));
}

// ── Binary operators
// ──────────────────────────────────────────────────────────
EvalResult Evaluator::eval_binop(const BinExpr& d, Environment& env)
{
    const std::string& op = d.op;

    // Short-circuit logical ops
    if (op == "and")
    {
        auto lhs = eval(d.left, env);
        if (!lhs)
        {
            return lhs;
        }
        bool async_result = false;
        if (lhs->kind() == ValueKind::Async)
        {
            auto forced = force_async(*lhs, d.left ? d.left->span : SourceSpan{});
            if (!forced)
            {
                return forced;
            }
            *lhs = std::move(*forced);
            async_result = true;
        }
        if (!lhs->is_truthy())
        {
            return async_result ? ok(Value::from_async(std::move(*lhs))) : lhs;
        }
        auto rhs = eval(d.right, env);
        if (!rhs)
        {
            return rhs;
        }
        if (rhs->kind() == ValueKind::Async)
        {
            auto forced = force_async(*rhs, d.right ? d.right->span : SourceSpan{});
            if (!forced)
            {
                return forced;
            }
            *rhs = std::move(*forced);
            async_result = true;
        }
        return async_result ? ok(Value::from_async(std::move(*rhs))) : rhs;
    }
    if (op == "or")
    {
        auto lhs = eval(d.left, env);
        if (!lhs)
        {
            return lhs;
        }
        bool async_result = false;
        if (lhs->kind() == ValueKind::Async)
        {
            auto forced = force_async(*lhs, d.left ? d.left->span : SourceSpan{});
            if (!forced)
            {
                return forced;
            }
            *lhs = std::move(*forced);
            async_result = true;
        }
        if (lhs->is_truthy())
        {
            return async_result ? ok(Value::from_async(std::move(*lhs))) : lhs;
        }
        auto rhs = eval(d.right, env);
        if (!rhs)
        {
            return rhs;
        }
        if (rhs->kind() == ValueKind::Async)
        {
            auto forced = force_async(*rhs, d.right ? d.right->span : SourceSpan{});
            if (!forced)
            {
                return forced;
            }
            *rhs = std::move(*forced);
            async_result = true;
        }
        return async_result ? ok(Value::from_async(std::move(*rhs))) : rhs;
    }

    auto lhs = eval(d.left, env);
    if (!lhs)
    {
        return lhs;
    }
    auto rhs = eval(d.right, env);
    if (!rhs)
    {
        return rhs;
    }
    bool async_result = false;
    if (lhs->kind() == ValueKind::Async)
    {
        auto forced = force_async(*lhs, d.left ? d.left->span : SourceSpan{});
        if (!forced)
        {
            return forced;
        }
        *lhs = std::move(*forced);
        async_result = true;
    }
    if (rhs->kind() == ValueKind::Async)
    {
        auto forced = force_async(*rhs, d.right ? d.right->span : SourceSpan{});
        if (!forced)
        {
            return forced;
        }
        *rhs = std::move(*forced);
        async_result = true;
    }
    auto finish = [&](EvalResult result) -> EvalResult
    {
        if (!result || !async_result)
        {
            return result;
        }
        return ok(Value::from_async(std::move(*result)));
    };

    // Equality: = (also mutation assignment if LValue — handled in eval_assign)
    if (op == "=")
    {
        return finish(ok(Value::from_bool(*lhs == *rhs)));
    }
    if (op == "!=")
    {
        return finish(ok(Value::from_bool(*lhs != *rhs)));
    }

    // Comparisons
    if (op == "<" || op == ">" || op == "<=" || op == ">=")
    {
        auto cmp = *lhs <=> *rhs;
        if (cmp == std::partial_ordering::unordered)
        {
            return runtime_err(lhs->type_name() + " and " + rhs->type_name() +
                               " are not comparable");
        }
        bool result;
        if (op == "<")
        {
            result = cmp < 0;
        }
        else if (op == ">")
        {
            result = cmp > 0;
        }
        else if (op == "<=")
        {
            result = cmp <= 0;
        }
        else
        {
            result = cmp >= 0;
        }
        return finish(ok(Value::from_bool(result)));
    }

    // Arithmetic
    if (op == "+" || op == "-" || op == "*" || op == "/" || op == "%")
    {
        // String concatenation
        if (op == "+" && lhs->kind() == ValueKind::String && rhs->kind() == ValueKind::String)
        {
            return finish(ok(Value::from_string(lhs->as_string() + rhs->as_string())));
        }
        // Path concatenation via /
        if (op == "/" && (lhs->kind() == ValueKind::Path ||
                          (lhs->kind() == ValueKind::String && rhs->kind() == ValueKind::Path)))
        {
            std::string p = lhs->as_string();
            if (!p.empty() && p.back() != '/')
            {
                p += '/';
            }
            std::string rhs_path =
                rhs->kind() == ValueKind::Path || rhs->kind() == ValueKind::String
                    ? rhs->as_string()
                    : rhs->to_display();
            while (!rhs_path.empty() && rhs_path.front() == '/')
            {
                rhs_path.erase(rhs_path.begin());
            }
            p += rhs_path;
            return finish(ok(Value::from_path(std::move(p))));
        }
        return finish(numeric_binop(op, *lhs, *rhs, d.left ? d.left->span : SourceSpan{}));
    }

    return runtime_err("unknown operator '" + op + "'");
}

EvalResult Evaluator::numeric_binop(std::string_view op, const Value& lhs, const Value& rhs,
                                    SourceSpan span)
{
    // Promote Int to Float if needed
    bool either_float = lhs.kind() == ValueKind::Float || rhs.kind() == ValueKind::Float;
    if (either_float)
    {
        double lf =
            lhs.kind() == ValueKind::Float ? lhs.as_float() : static_cast<double>(lhs.as_int());
        double rf =
            rhs.kind() == ValueKind::Float ? rhs.as_float() : static_cast<double>(rhs.as_int());
        if (op == "+")
        {
            return ok(Value::from_float(lf + rf));
        }
        if (op == "-")
        {
            return ok(Value::from_float(lf - rf));
        }
        if (op == "*")
        {
            return ok(Value::from_float(lf * rf));
        }
        if (op == "/")
        {
            if (rf == 0.0)
            {
                return runtime_err("division by zero", span);
            }
            return ok(Value::from_float(lf / rf));
        }
        if (op == "%")
        {
            return ok(Value::from_float(std::fmod(lf, rf)));
        }
    }
    else
    {
        if (lhs.kind() != ValueKind::Int || rhs.kind() != ValueKind::Int)
        {
            return runtime_err("arithmetic requires numeric operands, got " + lhs.type_name() +
                                   " and " + rhs.type_name(),
                               span);
        }
        int64_t li = lhs.as_int();
        int64_t ri = rhs.as_int();
        auto checked_result = [&](std::optional<int64_t> result) -> EvalResult
        { return result ? ok(Value::from_int(*result)) : runtime_err("integer overflow", span); };
        if (op == "+")
        {
            return checked_result(checked_add(li, ri));
        }
        if (op == "-")
        {
            return checked_result(checked_subtract(li, ri));
        }
        if (op == "*")
        {
            return checked_result(checked_multiply(li, ri));
        }
        if (op == "/")
        {
            if (ri == 0)
            {
                return runtime_err("integer division by zero", span);
            }
            return checked_result(checked_divide(li, ri));
        }
        if (op == "%")
        {
            if (ri == 0)
            {
                return runtime_err("integer modulo by zero", span);
            }
            return checked_result(checked_modulo(li, ri));
        }
    }
    return runtime_err("unsupported arithmetic op");
}

// ── Unary operators
// ───────────────────────────────────────────────────────────
EvalResult Evaluator::eval_unop(const UnExpr& d, Environment& env)
{
    auto operand = eval(d.operand, env);
    if (!operand)
    {
        return operand;
    }
    bool async_result = false;
    if (operand->kind() == ValueKind::Async)
    {
        auto forced = force_async(*operand, d.operand ? d.operand->span : SourceSpan{});
        if (!forced)
        {
            return forced;
        }
        *operand = std::move(*forced);
        async_result = true;
    }
    auto finish = [&](EvalResult result) -> EvalResult
    {
        if (!result || !async_result)
        {
            return result;
        }
        return ok(Value::from_async(std::move(*result)));
    };
    const std::string& op = d.op;
    if (op == "-")
    {
        if (operand->kind() == ValueKind::Int)
        {
            auto value = checked_negate(operand->as_int());
            return value ? finish(ok(Value::from_int(*value)))
                         : runtime_err("integer overflow",
                                       d.operand ? d.operand->span : SourceSpan{});
        }
        if (operand->kind() == ValueKind::Float)
        {
            return finish(ok(Value::from_float(-operand->as_float())));
        }
        return runtime_err("unary '-' requires numeric operand");
    }
    if (op == "not")
    {
        return finish(ok(Value::from_bool(!operand->is_truthy())));
    }
    return runtime_err("unknown unary operator '" + op + "'");
}

// ── Assignment (mutation)
// ─────────────────────────────────────────────────────
EvalResult Evaluator::eval_assign(const AssignExpr& d, Environment& env)
{
    auto val = eval(d.value, env);
    if (!val)
    {
        return val;
    }
    if (d.target && d.target->is<Ident>())
    {
        const auto& name = d.target->get<Ident>().name;
        if (!env.assign(name, *val))
        {
            return runtime_err("undefined or immutable variable '" + name + "'");
        }
        return ok(Value::nil());
    }
    if (d.target && d.target->is<FieldAccess>())
    {
        const auto& field = d.target->get<FieldAccess>();
        if (field.field == "value" && field.object)
        {
            auto obj = eval(field.object, env);
            if (obj && obj->kind() == ValueKind::Ref && obj->as_ref().mode == RefVal::Mode::Borrow)
            {
                if (!obj->as_ref().set(std::make_shared<Value>(std::move(*val))))
                {
                    return runtime_err("cannot assign through ref value");
                }
                return ok(Value::nil());
            }
        }
        auto source_name = field_ref_source_name(d.target.get());
        auto object_source_name =
            field.object ? field_ref_source_name(field.object.get()) : std::nullopt;
        if (object_source_name)
        {
            auto obj = eval(field.object, env);
            if (!obj)
            {
                return obj;
            }
            std::optional<Value> setter;
            {
                std::scoped_lock lock(_entity_mutex);
                if (auto methods = _methods.find(obj->type_name()); methods != _methods.end())
                {
                    if (auto found = methods->second.find(property_setter_name(field.field));
                        found != methods->second.end())
                    {
                        setter = found->second;
                    }
                }
            }
            if (setter && setter->kind() == ValueKind::Closure)
            {
                std::vector<Value> args;
                args.push_back(std::move(*obj));
                args.push_back(std::move(*val));
                std::vector<std::string> names(args.size());
                std::vector<std::string> ref_sources{std::move(*object_source_name), {}};
                return call_closure(setter->as_closure(), std::move(args), std::move(names),
                                    d.target->span, &env, std::move(ref_sources));
            }
        }
        if (!source_name)
        {
            return runtime_err("invalid assignment target");
        }
        auto field_source = parse_field_ref_source(*source_name);
        if (!field_source || !write_field_ref_value(env, *field_source, std::move(*val)))
        {
            return runtime_err("cannot assign to immutable field target");
        }
        return ok(Value::nil());
    }
    return runtime_err("invalid assignment target");
}

// ── String interpolation
// ──────────────────────────────────────────────────────
EvalResult Evaluator::eval_string_lit(const StringLit& d, Environment& env)
{
    if (d.segments.empty())
    {
        return ok(Value::from_string(""));
    }
    // Check if there's any interpolation
    bool has_interp = false;
    for (const auto& seg : d.segments)
    {
        if (seg.is_interp)
        {
            has_interp = true;
            break;
        }
    }
    if (!has_interp)
    {
        // Plain string
        std::string s;
        for (const auto& seg : d.segments)
        {
            s += seg.text;
        }
        return ok(Value::from_string(std::move(s)));
    }
    // Interpolation — check for closure form vs eager form
    // If ALL interp segments have closure params, produce a closure;
    // otherwise evaluate eagerly.
    std::string result;
    for (const auto& seg : d.segments)
    {
        if (!seg.is_interp)
        {
            result += seg.text;
            continue;
        }
        if (!seg.expr)
        {
            continue;
        }
        if (!seg.closure_param.empty())
        {
            // {x -> body} form — produce a closure that builds the string
            // (simplified: just produce a closure for the whole string)
            ClosureVal cv;
            cv.param_names.push_back(seg.closure_param);
            cv.body = closure_node_ref(seg.expr, _program_keepalive);
            cv.env = env.shared_from_this();
            return ok(Value::from_closure(std::move(cv)));
        }
        auto res = eval(seg.expr, env);
        if (!res)
        {
            return res;
        }
        result += res->to_display();
    }
    return ok(Value::from_string(std::move(result)));
}

// ── Tuple literal
// ─────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_tuple_lit(const TupleLit& d, Environment& env)
{
    if (d.elements.empty())
    {
        return ok(Value::nil());
    } // unit ()
    if (d.elements.size() > _limits->collection_elements)
    {
        return runtime_err("collection element limit exceeded");
    }

    bool named = d.is_named();
    if (named)
    {
        std::map<std::string, Value> fields;
        std::set<std::string> seen_fields;
        for (const auto& e : d.elements)
        {
            if (!seen_fields.insert(e.name).second)
            {
                return runtime_err("duplicate field '" + e.name + "'",
                                   e.value ? e.value->span : SourceSpan{});
            }
            auto res = eval(e.value, env);
            if (!res)
            {
                return res;
            }
            fields.emplace(e.name, std::move(*res));
        }
        return ok(Value::from_named_tuple(std::move(fields)));
    }
    std::vector<Value> elems;
    elems.reserve(d.elements.size());
    for (const auto& e : d.elements)
    {
        auto res = eval(e.value, env);
        if (!res)
        {
            return res;
        }
        elems.push_back(std::move(*res));
    }
    // Single element positional = unwrapped (since () is grouping)
    if (elems.size() == 1)
    {
        return ok(std::move(elems[0]));
    }
    return ok(Value::from_list(std::move(elems)));
}

// ── Dict literal
// ──────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_dict_lit(const DictLit& d, Environment& env)
{
    if (d.entries.size() > _limits->collection_elements)
    {
        return runtime_err("collection element limit exceeded");
    }
    std::vector<std::pair<Value, Value>> entries;
    entries.reserve(d.entries.size());
    for (const auto& e : d.entries)
    {
        auto k = eval(e.key, env);
        if (!k)
        {
            return k;
        }
        auto v = eval(e.value, env);
        if (!v)
        {
            return v;
        }
        entries.emplace_back(std::move(*k), std::move(*v));
    }
    return ok(Value::from_dict(std::move(entries)));
}

// ── Range
// ─────────────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_range(const RangeExpr& d, Environment& env)
{
    RangeVal rv;
    rv.inclusive = d.inclusive;
    if (d.start)
    {
        auto s = eval(d.start, env);
        if (!s)
        {
            return s;
        }
        if (s->kind() != ValueKind::Int)
        {
            return runtime_err("range start must be Int");
        }
        rv.start = s->as_int();
    }
    if (d.end)
    {
        auto e = eval(d.end, env);
        if (!e)
        {
            return e;
        }
        if (e->kind() != ValueKind::Int)
        {
            return runtime_err("range end must be Int");
        }
        rv.end = e->as_int();
    }
    return ok(Value::from_range(rv));
}

// ── Pack broadcast
// ────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_pack_broadcast(const PackBroadcast& d, Environment& env)
{
    std::set<std::string> pack_names;
    collect_pack_names(d.expr.get(), env, pack_names);

    if (!pack_names.empty())
    {
        std::map<std::string, std::vector<Value>> packs;
        std::optional<std::size_t> size;
        for (const auto& name : pack_names)
        {
            auto value = env.lookup(name);
            if (!value || value->kind() != ValueKind::List)
            {
                return runtime_err("pack broadcast operand '" + name + "' is not a pack");
            }
            auto elems = value->as_list();
            if (!size)
            {
                size = elems.size();
            }
            else if (*size != elems.size())
            {
                return runtime_err("pack broadcast operands must have the same length");
            }
            packs.emplace(name, std::move(elems));
        }

        std::vector<Value> out;
        out.reserve(size.value_or(0));
        for (std::size_t i = 0; i < size.value_or(0); ++i)
        {
            auto scope = Environment::make_child(env.shared_from_this());
            for (const auto& [name, elems] : packs)
            {
                scope->define(name, elems[i]);
            }
            auto elem = eval(d.expr, *scope);
            if (!elem)
            {
                return elem;
            }
            auto launched = launch_async(*elem, d.expr ? d.expr->span : SourceSpan{});
            if (!launched)
            {
                return launched;
            }
            out.push_back(std::move(*elem));
        }
        return ok(Value::from_list(std::move(out)));
    }

    auto inner = eval(d.expr, env);
    if (!inner)
    {
        return inner;
    }

    // Struct normalization: *struct → named tuple
    if (inner->kind() == ValueKind::StructInstance)
    {
        const auto& inst = inner->as_struct_instance();
        if (inst.fields)
        {
            return ok(Value::from_named_tuple(*inst.fields));
        }
        return ok(Value::from_named_tuple({}));
    }

    return inner;
}

// ── Program entry
// ─────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_program(NodePtr program)
{
    if (!program)
    {
        return ok(Value::nil());
    }
    expand_program_macros(*program, _diag, _module_reg);
    _program_keepalive = std::shared_ptr<Node>(std::move(program));
    bool seen_module = false;
    if (auto err = validate_module_declaration_layout(_program_keepalive.get(), true, seen_module))
    {
        return std::unexpected(EvalSignal{RuntimeError{std::move(err->message), err->span}});
    }
    if (_program_keepalive->is<Block>())
    {
        const auto& blk = _program_keepalive->get<Block>();
        Value last = Value::nil();
        for (const auto& stmt : blk.stmts)
        {
            auto res = eval(stmt, *_global);
            if (!res)
            {
                if (std::holds_alternative<ReturnSignal>(res.error()))
                {
                    return ok(std::get<ReturnSignal>(res.error()).value);
                }
                return res;
            }
            last = std::move(*res);
        }
        return ok(std::move(last));
    }
    return eval(*_program_keepalive, *_global);
}

// ── Public invoke (for builtins)
// ──────────────────────────────────────────────
EvalResult Evaluator::invoke(ClosureVal& fn, std::vector<Value> args)
{
    std::vector<std::string> names(args.size(), "");
    return call_closure(fn, std::move(args), std::move(names), {});
}

} // namespace elysc
