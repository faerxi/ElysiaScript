#include "evaluator.hpp"

#include "builtins.hpp"
#include "diag/source_manager.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/meta/dsl_expander.hpp"
#include "lang/module/module_registry.hpp"
#include "lang/parser/parser.hpp"
#include "util/overload.hpp"

#include <algorithm>
#include <cassert>
#include <cctype>
#include <cmath>
#include <optional>
#include <set>
#include <string_view>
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

std::optional<std::size_t> field_index(std::string_view field)
{
    if (field.empty() ||
        !std::ranges::all_of(field, [](unsigned char ch) { return std::isdigit(ch); }))
    {
        return std::nullopt;
    }
    return static_cast<std::size_t>(std::stoull(std::string{field}));
}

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

void register_standard_module(ModuleRegistry& registry, Environment& global, std::string path,
                              std::initializer_list<const char*> exports)
{
    auto module_env = Environment::make_root();
    std::set<std::string> export_names;
    for (const char* name : exports)
    {
        if (auto value = global.lookup(name))
        {
            module_env->define_value_entity(name, *value);
            export_names.insert(name);
        }
    }
    registry.register_module(std::move(path), std::move(module_env), std::move(export_names));
}

void register_standard_modules(ModuleRegistry& registry, Environment& global)
{
    register_standard_module(registry, global, "Core",
                             {"print", "println", "toString", "toInt", "toFloat", "sqrt",
                              "abs", "pow", "count", "at", "first", "last", "append",
                              "length", "toUpperCase", "toLowerCase", "isInt", "isFloat",
                              "isString", "isBool", "isList", "isDict", "isFunction",
                              "isNil"});
    register_standard_module(registry, global, "OS",
                             {"pwd", "exists", "isFile", "isDir", "ls", "cat", "grep", "mkdir",
                              "cd", "run", "processResult", "ioError", "failIO", "env", "envOr"});
    register_standard_module(registry, global, "OS.Shell", {"run", "grep"});
    register_standard_module(registry, global, "Collections.Query",
                             {"filter", "map", "flatMap", "reduce", "sort", "sortBy",
                              "groupBy", "zip", "take", "drop", "collect", "count", "first",
                              "last", "forEach"});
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

std::optional<std::string> declared_module_path(const NodePtr& node)
{
    if (!node) return std::nullopt;
    if (node->is<ModuleDecl>()) return node->get<ModuleDecl>().path;
    if (node->is<Block>())
    {
        for (const auto& stmt : node->get<Block>().stmts)
        {
            if (stmt && stmt->is<ModuleDecl>()) return stmt->get<ModuleDecl>().path;
        }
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

std::optional<Value> lookup_field_ref_value(Environment& env, const FieldRefSource& source)
{
    auto object = env.lookup(source.object_name);
    if (!object || source.field_path.empty())
    {
        return std::nullopt;
    }
    Value current = std::move(*object);
    for (const auto& field_name : source.field_path)
    {
        if (auto index = field_index(field_name))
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
            Value next = values[*index].deep_clone();
            current = std::move(next);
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
        Value next = found->second.deep_clone();
        current = std::move(next);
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
    Value* current = &*object;
    for (std::size_t i = 0; i + 1 < source.field_path.size(); ++i)
    {
        if (auto index = field_index(source.field_path[i]))
        {
            if (current->kind() != ValueKind::List)
            {
                return false;
            }
            auto& values = current->as_list();
            if (*index >= values.size())
            {
                return false;
            }
            current = &values[*index];
            continue;
        }
        if (current->kind() != ValueKind::StructInstance)
        {
            return false;
        }
        auto& fields = current->as_struct_instance().fields;
        if (!fields)
        {
            return false;
        }
        auto found = fields->find(source.field_path[i]);
        if (found == fields->end())
        {
            return false;
        }
        current = &found->second;
    }
    if (auto index = field_index(source.field_path.back()))
    {
        if (current->kind() != ValueKind::List)
        {
            return false;
        }
        auto& values = current->as_list();
        if (*index >= values.size())
        {
            return false;
        }
        values[*index] = std::move(value);
        return env.assign(source.object_name, std::move(*object));
    }
    if (current->kind() != ValueKind::StructInstance)
    {
        return false;
    }
    auto& fields = current->as_struct_instance().fields;
    if (!fields)
    {
        return false;
    }
    (*fields)[source.field_path.back()] = std::move(value);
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
                                    annot.inner = inner_from(d.trait);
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
                                [&](const auto&)
                                {
                                    annot.kind = RuntimeTypeAnnotation::Kind::Other;
                                    annot.name = type_node_name(node);
                                    return annot;
                                }},
                      node->data);
}

ClosureNodeRef closure_node_ref(const ast::NodePtr& node)
{
    if (!node)
    {
        return {};
    }
    return ClosureNodeRef{std::shared_ptr<const ast::Node>{ast::clone_node(node)}};
}

ClosureParamVal closure_param_from_ast(const ast::Param& param)
{
    return ClosureParamVal{.name = param.name,
                           .type_annot = runtime_type_annotation_from_ast(param.type_annot.get()),
                           .default_val = closure_node_ref(param.default_val),
                           .is_ref = param.is_ref};
}

ClosureCaseArmVal closure_case_arm_from_ast(const ast::CaseArm& arm)
{
    return ClosureCaseArmVal{.body = closure_node_ref(arm.body),
                             .guard = closure_node_ref(arm.guard),
                             .result = closure_node_ref(arm.result)};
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
    variant_visit<void>(
        n->data,
        overloads{[&](const Ident& nd)
                  {
                      auto v = env.lookup(nd.name);
                      if (v && v->kind() == ValueKind::List)
                      {
                          out.insert(nd.name);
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
                          collect_pack_names(elem.value.get(), env, out);
                  },
                  [&](const DictLit& nd)
                  {
                      for (const auto& entry : nd.entries)
                      {
                          collect_pack_names(entry.key.get(), env, out);
                          collect_pack_names(entry.value.get(), env, out);
                      }
                  },
                  [](const auto&) {}});
}

} // namespace

// ── Constructor ───────────────────────────────────────────────────────────────
Evaluator::Evaluator(DiagnosticEngine& diag) : _diag(diag), _entities(*this)
{
    _async_executor = std::make_shared<AsyncExecutorContext>(*this);
    _global = Environment::make_root();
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

    register_builtins(*_global, *this);
}

Evaluator::~Evaluator()
{
    if (_async_executor)
    {
        _async_executor->shutdown();
        _async_executor.reset();
    }
}

void Evaluator::set_module_registry(ModuleRegistry* reg)
{
    _module_reg = reg;
    if (_module_reg)
    {
        register_standard_modules(*_module_reg, *_global);
    }
}

EvalResult Evaluator::AsyncExecutorContext::execute(AsyncTaskPayload payload,
                                                    std::shared_ptr<AsyncTaskTerminal> terminal,
                                                    SourceSpan span)
{
    Evaluator* owner = nullptr;
    {
        std::scoped_lock lock(mutex);
        owner = evaluator;
    }
    if (!owner)
    {
        if (terminal)
        {
            std::scoped_lock lock(terminal->mutex);
            terminal->value_is_runtime_error = true;
            terminal->runtime_error_message = "async executor stopped";
            terminal->runtime_error_span = span;
            terminal->completed = true;
        }
        return runtime_err("async executor stopped", span);
    }
    return owner->execute_async_task_body(std::move(payload), std::move(terminal), span);
}

void Evaluator::AsyncExecutorContext::register_task(std::shared_ptr<AsyncTaskHandle> task)
{
    std::scoped_lock lock(mutex);
    prune_expired_tasks_locked();
    tasks.push_back(task);
}

void Evaluator::AsyncExecutorContext::prune_expired_tasks_locked()
{
    std::erase_if(tasks, [](const std::weak_ptr<AsyncTaskHandle>& task) { return task.expired(); });
}

void Evaluator::AsyncExecutorContext::shutdown()
{
    std::vector<std::shared_ptr<AsyncTaskHandle>> pending;
    {
        std::scoped_lock lock(mutex);
        pending.reserve(tasks.size());
        for (const auto& task : tasks)
        {
            if (auto handle = task.lock())
            {
                pending.push_back(std::move(handle));
            }
        }
        tasks.clear();
    }
    for (const auto& task : pending)
    {
        if (task)
        {
            task->wait();
        }
    }
    pending.clear();
    {
        std::scoped_lock lock(mutex);
        evaluator = nullptr;
    }
}

std::set<std::string> Evaluator::module_exports() const
{
    std::scoped_lock lock(_module_mutex);
    return _module_exports;
}

std::set<std::string> Evaluator::module_internals() const
{
    std::scoped_lock lock(_module_mutex);
    return _module_internals;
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

EvalResult Evaluator::eval(const Node& node, Environment& env)
{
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
                cv.body = closure_node_ref(d.body);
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
                    return runtime_err("ref expression target must be a binding or field", node.span);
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
                        return captured && value ? captured->assign(name, std::move(*value)) : false;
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
                    rv.borrow_get = [weak_env, field_source]() -> std::shared_ptr<Value>
                    {
                        auto captured = weak_env.lock();
                        if (!captured) return nullptr;
                        auto value = lookup_field_ref_value(*captured, field_source);
                        return value ? std::make_shared<Value>(std::move(*value)) : nullptr;
                    };
                    rv.borrow_set = [weak_env, field_source](std::shared_ptr<Value> value) -> bool
                    {
                        auto captured = weak_env.lock();
                        return captured && value
                                   ? write_field_ref_value(*captured, field_source, std::move(*value))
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
        cv.params.push_back(closure_param_from_ast(param));
    }
    cv.body = closure_node_ref(d.body);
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

// ── Function call
// ─────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_call(const CallExpr& d, Environment& env)
{
    // Method-call syntax: receiver.method(args) — dispatch with the receiver.
    if (d.callee && d.callee->is<FieldAccess>())
    {
        const auto& fa = d.callee->get<FieldAccess>();

        // Trait-qualified syntax: Trait.method(receiver, args...).
        if (fa.object && fa.object->template is<Ident>())
        {
            std::string trait = fa.object->template get<Ident>().name;
            bool is_declared_trait = false;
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
                std::vector<Value> vals;
                std::vector<std::string> names;
                vals.reserve(d.args.size());
                names.reserve(d.args.size());
                for (const auto& arg : d.args)
                {
                    auto res = eval(arg.value, env);
                    if (!res)
                    {
                        return res;
                    }
                    vals.push_back(std::move(*res));
                    names.push_back(arg.name);
                }
                if (vals.empty())
                {
                    return runtime_err("trait-qualified call requires a receiver", d.callee->span);
                }
                Value recv = std::move(vals.front());
                std::vector<Value> rest;
                std::vector<std::string> rest_names;
                rest.reserve(vals.size() - 1);
                rest_names.reserve(names.size() - 1);
                for (std::size_t i = 1; i < vals.size(); ++i)
                {
                    rest.push_back(std::move(vals[i]));
                    rest_names.push_back(names[i]);
                }
                return dispatch_trait_method(std::move(recv), trait, fa.field, std::move(rest),
                                             std::move(rest_names), d.callee->span);
            }
        }

        auto recv_res = eval(fa.object, env);
        if (!recv_res)
        {
            return recv_res;
        }
        Value recv = std::move(*recv_res);
        bool async_result = false;
        if (recv.kind() == ValueKind::Async)
        {
            auto forced = force_async(recv, fa.object ? fa.object->span : SourceSpan{});
            if (!forced)
            {
                return forced;
            }
            recv = std::move(*forced);
            async_result = true;
        }
        if (fa.optional && recv.is_nil())
        {
            Value nil = Value::nil();
            return ok(async_result ? Value::from_async(std::move(nil)) : std::move(nil));
        }

        std::vector<Value> margs;
        std::vector<std::string> mnames;
        margs.reserve(d.args.size());
        mnames.reserve(d.args.size());
        for (const auto& arg : d.args)
        {
            auto res = eval(arg.value, env);
            if (!res)
            {
                return res;
            }
            margs.push_back(std::move(*res));
            mnames.push_back(arg.name);
        }
        auto result = dispatch_method(std::move(recv), fa.field, std::move(margs),
                                      std::move(mnames), d.callee->span, env);
        if (!result || !async_result)
        {
            return result;
        }
        return ok(Value::from_async(std::move(*result)));
    }

    std::optional<Value> alias_callee;
    if (d.callee && d.callee->is<Ident>())
    {
        std::string target;
        {
            std::scoped_lock lock(_entity_mutex);
            if (auto it = _type_alias_targets.find(d.callee->get<Ident>().name);
                it != _type_alias_targets.end())
            {
                target = it->second;
            }
        }
        if (!target.empty())
        {
            alias_callee = env.lookup(target);
            if (!alias_callee)
            {
                return runtime_err("undefined type alias target '" + target + "'", d.callee->span);
            }
        }
    }

    auto callee_res = alias_callee ? EvalResult{std::move(*alias_callee)} : eval(d.callee, env);
    if (!callee_res)
    {
        return callee_res;
    }

    // Evaluate arguments
    std::vector<Value> arg_vals;
    std::vector<std::string> arg_names;
    std::vector<std::string> ref_sources;
    arg_vals.reserve(d.args.size());
    arg_names.reserve(d.args.size());
    ref_sources.reserve(d.args.size());
    for (const auto& arg : d.args)
    {
        auto res = eval(arg.value, env);
        if (!res)
        {
            return res;
        }
        arg_vals.push_back(std::move(*res));
        arg_names.push_back(arg.name);
        if (arg.is_ref && arg.value && arg.value->is<Ident>())
        {
            ref_sources.push_back(arg.value->get<Ident>().name);
        }
        else if (arg.is_ref && arg.value && arg.value->is<FieldAccess>())
        {
            if (auto source_name = field_ref_source_name(arg.value.get()))
            {
                ref_sources.push_back(std::move(*source_name));
            }
            else
            {
                ref_sources.push_back({});
            }
        }
        else
        {
            ref_sources.push_back({});
        }
    }

    Value& callee = *callee_res;

    if (callee.kind() == ValueKind::Closure)
    {
        if (is_async_annotation(callee.as_closure().return_type))
        {
            return ok(Value::from_async_call(std::move(*callee_res), std::move(arg_vals),
                                             std::move(arg_names),
                                             d.callee ? d.callee->span : SourceSpan{},
                                             env.shared_from_this(), std::move(ref_sources)));
        }
        bool async_result = false;
        const auto& closure = callee.as_closure();
        for (std::size_t i = 0; i < arg_vals.size(); ++i)
        {
            if (arg_vals[i].kind() == ValueKind::Async &&
                !(closure.has_signature_params && i < closure.params.size() &&
                  is_async_annotation(closure.params[i].type_annot)))
            {
                auto forced = force_async(arg_vals[i], i < d.args.size() && d.args[i].value
                                                           ? d.args[i].value->span
                                                           : SourceSpan{});
                if (!forced)
                {
                    return forced;
                }
                arg_vals[i] = std::move(*forced);
                async_result = true;
            }
        }
        auto result =
            call_closure(callee.as_closure(), std::move(arg_vals), std::move(arg_names),
                         d.callee ? d.callee->span : SourceSpan{}, &env, std::move(ref_sources));
        if (!result || !async_result || result->kind() == ValueKind::Async)
        {
            return result;
        }
        return ok(Value::from_async(std::move(*result)));
    }
    if (callee.kind() == ValueKind::StructType)
    {
        return call_struct_type(callee.as_struct_type(), std::move(arg_vals), std::move(arg_names));
    }
    return runtime_err(callee.type_name() + " is not callable",
                       d.callee ? d.callee->span : SourceSpan{});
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
                return runtime_err(native_result->message(), native_result->span());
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
                rv.borrow_get = [weak_env, source]() -> std::shared_ptr<Value>
                {
                    auto captured = weak_env.lock();
                    if (!captured) return nullptr;
                    auto value = lookup_field_ref_value(*captured, source);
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
                    return captured && value ? captured->assign(source_name, std::move(*value)) : false;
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
                        auto field_value = caller_env
                                               ? lookup_field_ref_value(*caller_env, *field_source)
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
                        auto field_value = caller_env
                                               ? lookup_field_ref_value(*caller_env, *field_source)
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

EvalResult Evaluator::force_async(Value& value, SourceSpan span)
{
    if (value.kind() != ValueKind::Async)
    {
        return ok(value);
    }
    auto& async = value.as_async();
    bool wait_for_running_task = false;
    {
        std::scoped_lock lock(async.task_mutex);
        if (async.state == AsyncState::Running && async.host_task)
        {
            wait_for_running_task = true;
        }
    }
    if (wait_for_running_task)
    {
        return await_async_task(async, span);
    }
    {
        std::scoped_lock lock(async.task_mutex);
        if (async.value_is_runtime_error)
        {
            return runtime_err(async.runtime_error_message, async.runtime_error_span);
        }
        if (async.value)
        {
            if (async.value_is_throw)
            {
                return throw_err(*async.value);
            }
            return ok(*async.value);
        }
        if (!async.callable || async.callable->kind() != ValueKind::Closure)
        {
            return ok(Value::nil());
        }
    }
    return dispatch_async_task(async, span, true);
}

AsyncRunPolicy Evaluator::select_async_run_policy(const AsyncVal& async) const
{
    if (std::any_of(async.ref_sources.begin(), async.ref_sources.end(),
                    [](const std::string& source) { return !source.empty(); }))
    {
        return AsyncRunPolicy::InlineOnly;
    }
    if (async.callable && async.callable->kind() == ValueKind::Closure)
    {
        const auto& closure = async.callable->as_closure();
        if (closure.env && closure.env->has_mutable_binding())
        {
            return AsyncRunPolicy::InlineOnly;
        }
    }
    return AsyncRunPolicy::HostWorkerEligible;
}

EvalResult Evaluator::dispatch_async_task(AsyncVal& async, SourceSpan span, bool wait)
{
    async.run_policy = select_async_run_policy(async);
    switch (async.run_policy)
    {
        case AsyncRunPolicy::InlineOnly:
            return run_async_task_inline(async, span);
        case AsyncRunPolicy::HostWorkerEligible:
            return start_async_task_host_worker(async, span, wait);
    }
    return run_async_task_inline(async, span);
}

EvalResult Evaluator::run_async_task_inline(AsyncVal& async, SourceSpan span)
{
    {
        std::scoped_lock lock(async.task_mutex);
        if (async.state == AsyncState::Running)
        {
            return runtime_err("recursive async await", span);
        }
        async.state = AsyncState::Running;
    }
    return execute_async_task_body(async, span);
}

EvalResult Evaluator::start_async_task_host_worker(AsyncVal& async, SourceSpan span, bool wait)
{
    bool should_await = false;
    {
        std::scoped_lock lock(async.task_mutex);
        if (async.state == AsyncState::Running)
        {
            should_await = wait;
        }
        else if (async.state == AsyncState::Ready)
        {
            should_await = wait;
        }
        else
        {
            if (!async.callable || async.callable->kind() != ValueKind::Closure)
            {
                async.value = std::make_shared<Value>(Value::nil());
                async.state = AsyncState::Ready;
                should_await = wait;
                return should_await ? await_async_task(async, span) : ok(Value::nil());
            }
            AsyncTaskPayload payload{.callable = std::move(*async.callable),
                                     .args = std::move(async.args),
                                     .arg_names = std::move(async.arg_names),
                                     .call_site = async.call_site,
                                     .caller_env = std::move(async.caller_env),
                                     .ref_sources = std::move(async.ref_sources)};
            async.callable.reset();
            async.state = AsyncState::Running;
            auto task = std::make_shared<AsyncTaskHandle>();
            task->terminal = std::make_shared<AsyncTaskTerminal>();
            auto terminal = task->terminal;
            auto executor = _async_executor;
            task->task =
                std::async(std::launch::async,
                           [executor, payload = std::move(payload), terminal, span]() mutable
                           { (void)executor->execute(std::move(payload), terminal, span); });
            async.host_task = task;
            executor->register_task(std::move(task));
            should_await = wait;
        }
    }
    return should_await ? await_async_task(async, span) : ok(Value::nil());
}

EvalResult Evaluator::await_async_task(AsyncVal& async, SourceSpan span)
{
    std::shared_ptr<AsyncTaskHandle> task;
    {
        std::scoped_lock lock(async.task_mutex);
        if (async.host_task)
        {
            task = std::move(async.host_task);
        }
    }
    if (task)
    {
        task->wait();
        apply_async_terminal(async, task->terminal);
    }
    {
        std::scoped_lock lock(async.task_mutex);
        if (async.value_is_runtime_error)
        {
            return runtime_err(async.runtime_error_message, async.runtime_error_span);
        }
        if (async.value)
        {
            if (async.value_is_throw)
            {
                return throw_err(*async.value);
            }
            return ok(*async.value);
        }
    }
    return runtime_err("async task did not complete", span);
}

void Evaluator::apply_async_terminal(AsyncVal& async,
                                     const std::shared_ptr<AsyncTaskTerminal>& terminal)
{
    if (!terminal)
    {
        return;
    }
    std::shared_ptr<Value> value;
    bool completed = false;
    bool value_is_throw = false;
    bool value_is_runtime_error = false;
    std::string runtime_error_message;
    SourceSpan runtime_error_span;
    {
        std::scoped_lock terminal_lock(terminal->mutex);
        completed = terminal->completed;
        value = terminal->value;
        value_is_throw = terminal->value_is_throw;
        value_is_runtime_error = terminal->value_is_runtime_error;
        runtime_error_message = terminal->runtime_error_message;
        runtime_error_span = terminal->runtime_error_span;
    }
    if (!completed)
    {
        return;
    }
    std::scoped_lock async_lock(async.task_mutex);
    async.value = std::move(value);
    async.value_is_throw = value_is_throw;
    async.value_is_runtime_error = value_is_runtime_error;
    async.runtime_error_message = std::move(runtime_error_message);
    async.runtime_error_span = runtime_error_span;
    async.state = AsyncState::Ready;
}

EvalResult Evaluator::execute_async_task_body(AsyncVal& async, SourceSpan span)
{
    Value callable;
    std::vector<Value> args;
    std::vector<std::string> arg_names;
    SourceSpan call_site;
    std::shared_ptr<Environment> caller_env;
    std::vector<std::string> ref_sources;
    {
        std::scoped_lock lock(async.task_mutex);
        if (!async.callable || async.callable->kind() != ValueKind::Closure)
        {
            async.value = std::make_shared<Value>(Value::nil());
            async.state = AsyncState::Ready;
            return ok(*async.value);
        }
        callable = std::move(*async.callable);
        async.callable.reset();
        args = std::move(async.args);
        arg_names = std::move(async.arg_names);
        call_site = async.call_site;
        caller_env = std::move(async.caller_env);
        ref_sources = std::move(async.ref_sources);
    }
    auto result = call_closure(callable.as_closure(), std::move(args), std::move(arg_names),
                               call_site, caller_env.get(), std::move(ref_sources), true);
    std::scoped_lock lock(async.task_mutex);
    if (!result)
    {
        if (std::holds_alternative<ThrowSignal>(result.error()))
        {
            async.value = std::make_shared<Value>(std::get<ThrowSignal>(result.error()).error);
            async.value_is_throw = true;
            async.state = AsyncState::Ready;
            async.callable.reset();
        }
        else if (std::holds_alternative<RuntimeError>(result.error()))
        {
            const auto& err = std::get<RuntimeError>(result.error());
            async.value_is_runtime_error = true;
            async.runtime_error_message = err.message;
            async.runtime_error_span = err.span;
            async.state = AsyncState::Ready;
            async.callable.reset();
        }
        return result;
    }
    Value ready = std::move(*result);
    if (ready.kind() == ValueKind::Async)
    {
        auto forced = force_async(ready, span);
        if (!forced)
        {
            return forced;
        }
        ready = std::move(*forced);
    }
    async.value = std::make_shared<Value>(std::move(ready));
    async.state = AsyncState::Ready;
    async.callable.reset();
    return ok(*async.value);
}

EvalResult Evaluator::execute_async_task_body(AsyncTaskPayload payload,
                                              std::shared_ptr<AsyncTaskTerminal> terminal,
                                              SourceSpan span)
{
    if (!terminal)
    {
        return runtime_err("async task terminal missing", span);
    }
    auto finish_runtime_error = [&](std::string message, SourceSpan error_span) -> EvalResult
    {
        std::scoped_lock lock(terminal->mutex);
        terminal->value_is_runtime_error = true;
        terminal->runtime_error_message = std::move(message);
        terminal->runtime_error_span = error_span;
        terminal->completed = true;
        return runtime_err(terminal->runtime_error_message, terminal->runtime_error_span);
    };
    auto finish_throw = [&](Value error) -> EvalResult
    {
        std::scoped_lock lock(terminal->mutex);
        terminal->value = std::make_shared<Value>(std::move(error));
        terminal->value_is_throw = true;
        terminal->completed = true;
        return throw_err(*terminal->value);
    };
    auto finish_value = [&](Value value) -> EvalResult
    {
        std::scoped_lock lock(terminal->mutex);
        terminal->value = std::make_shared<Value>(std::move(value));
        terminal->completed = true;
        return ok(*terminal->value);
    };

    if (payload.callable.kind() != ValueKind::Closure)
    {
        return finish_value(Value::nil());
    }
    auto result = call_closure(payload.callable.as_closure(), std::move(payload.args),
                               std::move(payload.arg_names), payload.call_site,
                               payload.caller_env.get(), std::move(payload.ref_sources), true);
    if (!result)
    {
        if (std::holds_alternative<ThrowSignal>(result.error()))
        {
            return finish_throw(std::get<ThrowSignal>(result.error()).error);
        }
        if (std::holds_alternative<RuntimeError>(result.error()))
        {
            const auto& err = std::get<RuntimeError>(result.error());
            return finish_runtime_error(err.message, err.span);
        }
        return result;
    }
    Value ready = std::move(*result);
    if (ready.kind() == ValueKind::Async)
    {
        auto forced = force_async(ready, span);
        if (!forced)
        {
            if (std::holds_alternative<ThrowSignal>(forced.error()))
            {
                return finish_throw(std::get<ThrowSignal>(forced.error()).error);
            }
            if (std::holds_alternative<RuntimeError>(forced.error()))
            {
                const auto& err = std::get<RuntimeError>(forced.error());
                return finish_runtime_error(err.message, err.span);
            }
            return forced;
        }
        ready = std::move(*forced);
    }
    return finish_value(std::move(ready));
}

EvalResult Evaluator::launch_async(Value& value, SourceSpan span)
{
    if (value.kind() != ValueKind::Async)
    {
        return ok(value);
    }
    auto& async = value.as_async();
    if (async.state != AsyncState::Pending)
    {
        return ok(value);
    }
    auto result = dispatch_async_task(async, span, false);
    if (!result && std::holds_alternative<ThrowSignal>(result.error()))
    {
        return ok(value);
    }
    if (!result)
    {
        return result;
    }
    return ok(value);
}

EvalResult Evaluator::call_struct_type(StructTypeVal& st, std::vector<Value> args,
                                       std::vector<std::string> arg_names)
{
    std::map<std::string, Value> fields;
    if (!arg_names.empty() && !arg_names[0].empty())
    {
        std::set<std::string> field_names{st.field_names.begin(), st.field_names.end()};
        std::set<std::string> seen_arg_fields;
        for (std::size_t i = 0; i < arg_names.size(); ++i)
        {
            if (!field_names.contains(arg_names[i]))
            {
                return runtime_err("unknown field '" + arg_names[i] + "'", SourceSpan{});
            }
            if (!seen_arg_fields.insert(arg_names[i]).second)
            {
                return runtime_err("duplicate field '" + arg_names[i] + "'", SourceSpan{});
            }
            fields.emplace(arg_names[i], std::move(args[i]));
        }
    }
    else
    {
        for (std::size_t i = 0; i < st.field_names.size() && i < args.size(); ++i)
        {
            fields.emplace(st.field_names[i], std::move(args[i]));
        }
    }
    StructInstanceVal inst;
    inst.type_name = st.name;
    inst.fields = std::make_shared<std::map<std::string, Value>>(std::move(fields));
    return ok(Value::from_struct_instance(std::move(inst)));
}

// ── Method dispatch
// ───────────────────────────────────────────────────────────
EvalResult Evaluator::dispatch_method(Value receiver, const std::string& name,
                                      std::vector<Value> args, std::vector<std::string> arg_names,
                                      SourceSpan span, Environment& env)
{
    // 1. `some Trait` — dynamic dispatch via the boxed vtable.
    if (receiver.kind() == ValueKind::Some)
    {
        auto& sv = receiver.as_some();
        if (sv.vtable)
        {
            if (auto it = sv.vtable->methods.find(name); it != sv.vtable->methods.end())
            {
                Value method = it->second;
                std::vector<Value> full;
                full.reserve(args.size() + 1);
                full.push_back(sv.inner ? *sv.inner : Value::nil());
                for (auto& a : args)
                {
                    full.push_back(std::move(a));
                }
                std::vector<std::string> names(full.size());
                return call_closure(method.as_closure(), std::move(full), std::move(names), span);
            }
        }
        Value inner = sv.inner ? *sv.inner : Value::nil();
        return dispatch_method(std::move(inner), name, std::move(args), std::move(arg_names), span,
                               env);
    }

    // 2. Ownership reference — deref to the underlying value.
    if (receiver.kind() == ValueKind::Ref)
    {
        auto cell = receiver.as_ref().get();
        if (!cell)
        {
            return ok(Value::nil());
        } // weak ref released
        return dispatch_method(*cell, name, std::move(args), std::move(arg_names), span, env);
    }

    // 3. Method registered for the concrete type via `extend`.
    std::string tn = receiver.type_name();
    std::optional<Value> registry_method;
    {
        std::scoped_lock lock(_entity_mutex);
        if (auto tt = _type_traits.find(tn); tt != _type_traits.end())
        {
            std::vector<std::string> candidates;
            for (const auto& trait : tt->second)
            {
                const bool required = [&]
                {
                    auto rt = _trait_methods.find(trait);
                    return rt != _trait_methods.end() && rt->second.contains(name);
                }();
                const bool provided = [&]
                {
                    auto pt = _trait_methods_impls.find(trait);
                    return pt != _trait_methods_impls.end() && pt->second.contains(name);
                }();
                if (required || provided)
                {
                    candidates.push_back(trait);
                }
            }
            if (candidates.size() > 1)
            {
                return runtime_err("ambiguous method '" + name + "' on " + tn + "; qualify with " +
                                       candidates.front() + "." + name,
                                   span);
            }
        }

        if (auto it = _methods.find(tn); it != _methods.end())
        {
            if (auto mit = it->second.find(name); mit != it->second.end())
            {
                registry_method = mit->second;
            }
        }

        if (!registry_method)
        {
            if (auto tt = _type_traits.find(tn); tt != _type_traits.end())
            {
                for (const auto& trait : tt->second)
                {
                    auto kit = _trait_methods_impls.find(trait);
                    if (kit == _trait_methods_impls.end())
                    {
                        continue;
                    }
                    if (auto mit = kit->second.find(name); mit != kit->second.end())
                    {
                        registry_method = mit->second;
                        break;
                    }
                }
            }
        }
    }

    if (registry_method)
    {
        Value method = std::move(*registry_method);
        std::vector<Value> full;
        full.reserve(args.size() + 1);
        full.push_back(receiver);
        for (auto& a : args)
        {
            full.push_back(std::move(a));
        }
        std::vector<std::string> names(full.size());
        return call_closure(method.as_closure(), std::move(full), std::move(names), span);
    }

    // 4. Data field holding a closure (struct instance or named tuple).
    if (receiver.kind() == ValueKind::StructInstance)
    {
        const auto& fields = receiver.as_struct_instance().fields;
        if (fields)
        {
            if (auto fit = fields->find(name);
                fit != fields->end() && fit->second.kind() == ValueKind::Closure)
            {
                Value method = fit->second;
                return call_closure(method.as_closure(), std::move(args), std::move(arg_names),
                                    span);
            }
        }
    }
    if (receiver.kind() == ValueKind::NamedTuple)
    {
        const auto& tup = receiver.as_named_tuple();
        if (auto fit = tup.find(name); fit != tup.end() && fit->second.kind() == ValueKind::Closure)
        {
            Value method = fit->second;
            return call_closure(method.as_closure(), std::move(args), std::move(arg_names), span);
        }
    }

    // 5. UFCS fallback: free function with the receiver as the first argument.
    if (auto fn = env.lookup(name); fn && fn->kind() == ValueKind::Closure)
    {
        std::vector<Value> full;
        full.reserve(args.size() + 1);
        full.push_back(std::move(receiver));
        for (auto& a : args)
        {
            full.push_back(std::move(a));
        }
        std::vector<std::string> names(full.size());
        return call_closure(fn->as_closure(), std::move(full), std::move(names), span);
    }

    return runtime_err("no method '" + name + "' on " + tn, span);
}

EvalResult Evaluator::dispatch_trait_method(Value receiver, const std::string& trait,
                                            const std::string& name, std::vector<Value> args,
                                            std::vector<std::string> arg_names, SourceSpan span)
{
    if (receiver.kind() == ValueKind::Some)
    {
        auto& sv = receiver.as_some();
        receiver = sv.inner ? *sv.inner : Value::nil();
    }
    if (receiver.kind() == ValueKind::Ref)
    {
        auto cell = receiver.as_ref().get();
        if (!cell)
        {
            return ok(Value::nil());
        }
        receiver = *cell;
    }

    std::string tn = receiver.type_name();
    Value method;
    bool found = false;
    {
        std::scoped_lock lock(_entity_mutex);
        if (auto tt = _type_traits.find(tn);
            tt == _type_traits.end() || !tt->second.contains(trait))
        {
            return runtime_err(tn + " does not implement trait '" + trait + "'", span);
        }
        if (auto kit = _trait_methods_impls.find(trait); kit != _trait_methods_impls.end())
        {
            if (auto mit = kit->second.find(name); mit != kit->second.end())
            {
                method = mit->second;
                found = true;
            }
        }
        if (!found)
        {
            if (auto it = _methods.find(tn); it != _methods.end())
            {
                if (auto mit = it->second.find(name); mit != it->second.end())
                {
                    method = mit->second;
                    found = true;
                }
            }
        }
    }
    if (!found)
    {
        return runtime_err("trait '" + trait + "' has no method '" + name + "' for " + tn, span);
    }

    std::vector<Value> full;
    full.reserve(args.size() + 1);
    full.push_back(std::move(receiver));
    for (auto& a : args)
    {
        full.push_back(std::move(a));
    }
    std::vector<std::string> names;
    names.reserve(arg_names.size() + 1);
    names.emplace_back();
    for (auto& arg_name : arg_names)
    {
        names.push_back(std::move(arg_name));
    }
    return call_closure(method.as_closure(), std::move(full), std::move(names), span);
}

// ── Type-annotation coercion (ownership / some boxing)
// ────────────────────────
Value Evaluator::coerce_to_annotation(Value v, const ast::Node* annot)
{
    if (!annot)
    {
        return v;
    }

    if (annot->is<MutTypeExpr>())
    {
        return coerce_to_annotation(std::move(v), annot->get<MutTypeExpr>().inner.get());
    }
    if (annot->is<AsyncTypeExpr>())
    {
        if (v.kind() == ValueKind::Async)
        {
            return v;
        }
        return Value::from_async(
            coerce_to_annotation(std::move(v), annot->get<AsyncTypeExpr>().inner.get()));
    }
    if (annot->is<OptTypeExpr>())
    {
        return coerce_to_annotation(std::move(v), annot->get<OptTypeExpr>().inner.get());
    }
    if (annot->is<ThrowTypeExpr>())
    {
        return coerce_to_annotation(std::move(v), annot->get<ThrowTypeExpr>().value_type.get());
    }
    if (annot->is<PackTypeExpr>())
    {
        return coerce_to_annotation(std::move(v), annot->get<PackTypeExpr>().inner.get());
    }

    // `some Trait` — box the concrete value with a vtable snapshot.
    if (annot->is<SomeTypeExpr>())
    {
        if (v.kind() == ValueKind::Some)
        {
            return v;
        }
        SomeVal sv;
        auto vt = std::make_shared<VTable>();
        vt->trait_name = type_node_name(annot->get<SomeTypeExpr>().trait.get());
        {
            std::scoped_lock lock(_entity_mutex);
            if (auto it = _methods.find(v.type_name()); it != _methods.end())
            {
                vt->methods = it->second;
            }
            if (auto it = _trait_methods_impls.find(vt->trait_name);
                it != _trait_methods_impls.end())
            {
                for (const auto& [mname, method] : it->second)
                {
                    vt->methods[mname] = method;
                }
            }
        }
        sv.inner = std::make_shared<Value>(std::move(v));
        sv.vtable = std::move(vt);
        return Value::from_some(std::move(sv));
    }

    // Ownership references: owned / shared / weak.
    auto wrap_ref = [&](RefVal::Mode mode, const ast::Node* inner) -> Value
    {
        // Sharing an existing reference reuses its heap cell (ARC: refcount++).
        if (v.kind() == ValueKind::Ref)
        {
            auto cell = v.as_ref().get();
            RefVal rv;
            rv.mode = mode;
            if (mode == RefVal::Mode::Weak)
            {
                rv.weakref = cell;
            }
            else
            {
                rv.strong = cell;
            }
            return Value::from_ref(std::move(rv));
        }
        Value boxed = coerce_to_annotation(std::move(v), inner);
        auto cell = std::make_shared<Value>(std::move(boxed));
        RefVal rv;
        rv.mode = mode;
        if (mode == RefVal::Mode::Weak)
        {
            rv.weakref = cell;
        }
        else
        {
            rv.strong = cell;
        }
        return Value::from_ref(std::move(rv));
    };
    if (annot->is<OwnedTypeExpr>())
    {
        return wrap_ref(RefVal::Mode::Owned, annot->get<OwnedTypeExpr>().inner.get());
    }
    if (annot->is<SharedTypeExpr>())
    {
        return wrap_ref(RefVal::Mode::Shared, annot->get<SharedTypeExpr>().inner.get());
    }
    if (annot->is<WeakTypeExpr>())
    {
        return wrap_ref(RefVal::Mode::Weak, annot->get<WeakTypeExpr>().inner.get());
    }

    return v;
}

Value Evaluator::coerce_to_annotation(Value v, const RuntimeTypeAnnotation& annot)
{
    if (annot.kind == RuntimeTypeAnnotation::Kind::None)
    {
        return v;
    }
    const auto coerce_inner = [&](Value value) -> Value
    {
        return annot.inner ? coerce_to_annotation(std::move(value), *annot.inner)
                           : std::move(value);
    };

    if (annot.kind == RuntimeTypeAnnotation::Kind::Mut ||
        annot.kind == RuntimeTypeAnnotation::Kind::Opt ||
        annot.kind == RuntimeTypeAnnotation::Kind::Throw ||
        annot.kind == RuntimeTypeAnnotation::Kind::Pack)
    {
        return coerce_inner(std::move(v));
    }
    if (annot.kind == RuntimeTypeAnnotation::Kind::Async)
    {
        if (v.kind() == ValueKind::Async)
        {
            return v;
        }
        return Value::from_async(coerce_inner(std::move(v)));
    }
    if (annot.kind == RuntimeTypeAnnotation::Kind::Some)
    {
        if (v.kind() == ValueKind::Some)
        {
            return v;
        }
        SomeVal sv;
        auto vt = std::make_shared<VTable>();
        vt->trait_name = annot.name;
        {
            std::scoped_lock lock(_entity_mutex);
            if (auto it = _methods.find(v.type_name()); it != _methods.end())
            {
                vt->methods = it->second;
            }
            if (auto it = _trait_methods_impls.find(vt->trait_name);
                it != _trait_methods_impls.end())
            {
                for (const auto& [mname, method] : it->second)
                {
                    vt->methods[mname] = method;
                }
            }
        }
        sv.inner = std::make_shared<Value>(std::move(v));
        sv.vtable = std::move(vt);
        return Value::from_some(std::move(sv));
    }

    auto wrap_ref = [&](RefVal::Mode mode) -> Value
    {
        if (v.kind() == ValueKind::Ref)
        {
            auto cell = v.as_ref().get();
            RefVal rv;
            rv.mode = mode;
            if (mode == RefVal::Mode::Weak)
            {
                rv.weakref = cell;
            }
            else
            {
                rv.strong = cell;
            }
            return Value::from_ref(std::move(rv));
        }
        Value boxed = coerce_inner(std::move(v));
        auto cell = std::make_shared<Value>(std::move(boxed));
        RefVal rv;
        rv.mode = mode;
        if (mode == RefVal::Mode::Weak)
        {
            rv.weakref = cell;
        }
        else
        {
            rv.strong = cell;
        }
        return Value::from_ref(std::move(rv));
    };
    if (annot.kind == RuntimeTypeAnnotation::Kind::Owned)
    {
        return wrap_ref(RefVal::Mode::Owned);
    }
    if (annot.kind == RuntimeTypeAnnotation::Kind::Shared)
    {
        return wrap_ref(RefVal::Mode::Shared);
    }
    if (annot.kind == RuntimeTypeAnnotation::Kind::Weak)
    {
        return wrap_ref(RefVal::Mode::Weak);
    }
    return v;
}

// ── Field access
// ──────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_field(const FieldAccess& d, Environment& env)
{
    auto obj_res = eval(d.object, env);
    if (!obj_res)
    {
        return obj_res;
    }
    auto access_field = [&](Value obj) -> EvalResult
    {
        // Optional chain: x?.field — return nil if obj is nil
        if (d.optional && obj.is_nil())
        {
            return ok(Value::nil());
        }

        // Auto-deref ownership references.
        if (obj.kind() == ValueKind::Ref)
        {
            auto& rv = obj.as_ref();
            auto cell = rv.get();
            if (rv.mode == RefVal::Mode::Borrow && d.field == "value")
            {
                return ok(cell ? *cell : Value::nil());
            }
            // `weak` access via `.value` yields the underlying optional (nil if
            // released).
            if (rv.mode == RefVal::Mode::Weak && d.field == "value")
            {
                return ok(cell ? *cell : Value::nil());
            }
            if (!cell)
            {
                return ok(Value::nil());
            }
            obj = *cell;
        }
        // Auto-deref `some Trait` boxes for plain field reads.
        if (obj.kind() == ValueKind::Some)
        {
            const auto& sv = obj.as_some();
            Value inner = sv.inner ? sv.inner->deep_clone() : Value::nil();
            obj = std::move(inner);
        }
        if (obj.kind() == ValueKind::Error && obj.as_error().inner)
        {
            Value inner = obj.as_error().inner->deep_clone();
            obj = std::move(inner);
        }

        if (obj.kind() == ValueKind::StructInstance)
        {
            const auto& fields = obj.as_struct_instance().fields;
            if (fields)
            {
                if (auto it = fields->find(d.field); it != fields->end())
                {
                    return ok(it->second.deep_clone());
                }
            }
            bool has_getter = false;
            {
                std::scoped_lock lock(_entity_mutex);
                if (auto methods = _methods.find(obj.type_name()); methods != _methods.end())
                {
                    has_getter = methods->second.contains(d.field);
                }
            }
            if (has_getter)
            {
                return dispatch_method(std::move(obj), d.field, {}, {}, d.object ? d.object->span : SourceSpan{}, env);
            }
            return runtime_err("struct has no field '" + d.field + "'");
        }
        if (obj.kind() == ValueKind::List)
        {
            auto index = field_index(d.field);
            if (!index)
            {
                return runtime_err("cannot access field '" + d.field + "' on list");
            }
            const auto& values = obj.as_list();
            if (*index >= values.size())
            {
                return runtime_err("list index ." + d.field + " is out of bounds");
            }
            return ok(values[*index].deep_clone());
        }
        if (obj.kind() == ValueKind::NamedTuple)
        {
            const auto& tup = obj.as_named_tuple();
            if (auto it = tup.find(d.field); it != tup.end())
            {
                return ok(it->second.deep_clone());
            }
            return runtime_err("tuple has no field '" + d.field + "'");
        }

        // UFCS: x.f(args) → f(x, args) — look up f in enclosing env
        // For field access without call, check env for the name and apply UFCS
        auto fn_opt = env.lookup(d.field);
        if (fn_opt && fn_opt->kind() == ValueKind::Closure)
        {
            return ok(std::move(*fn_opt)); // Caller is responsible for the call
        }

        return runtime_err("cannot access field '" + d.field + "' on " + obj.type_name());
    };

    Value obj = std::move(*obj_res);
    if (obj.kind() == ValueKind::Async)
    {
        auto forced = force_async(obj, d.object ? d.object->span : SourceSpan{});
        if (!forced)
        {
            return forced;
        }
        auto result = access_field(std::move(*forced));
        if (!result)
        {
            return result;
        }
        return ok(Value::from_async(std::move(*result)));
    }
    return access_field(std::move(obj));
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
    cv.body = closure_node_ref(d.body);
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
        cv.arms.push_back(closure_case_arm_from_ast(arm));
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
        if (op == "+")
        {
            return ok(Value::from_int(li + ri));
        }
        if (op == "-")
        {
            return ok(Value::from_int(li - ri));
        }
        if (op == "*")
        {
            return ok(Value::from_int(li * ri));
        }
        if (op == "/")
        {
            if (ri == 0)
            {
                return runtime_err("integer division by zero", span);
            }
            return ok(Value::from_int(li / ri));
        }
        if (op == "%")
        {
            if (ri == 0)
            {
                return runtime_err("integer modulo by zero", span);
            }
            return ok(Value::from_int(li % ri));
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
            return finish(ok(Value::from_int(-operand->as_int())));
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
        auto object_source_name = field.object ? field_ref_source_name(field.object.get()) : std::nullopt;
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
            cv.body = closure_node_ref(seg.expr);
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

// ── Module import
// ─────────────────────────────────────────────────────────────
EvalResult Evaluator::eval_import(const ImportDecl& d, Environment& env)
{
    if (!_module_reg) return ok(Value::nil());

    std::optional<RuntimeError> load_error;

    auto load_module = [&](const std::string& module_path) -> ModuleRegistry::ModuleInfo*
    {
        if (auto* found = _module_reg->find(module_path))
        {
            if (found->loaded && found->env) return found;
        }

        // Resolve module path to file candidates
        auto candidates = _module_reg->resolve_candidates(module_path);
        for (const auto& file_path : candidates)
        {
            std::string err;
            auto sm = SourceManager::from_file(file_path, &err);
            if (!err.empty()) continue;

            DiagnosticEngine sub_diag;
            Lexer sub_lex{sm, sub_diag};
            Parser sub_parser{sub_lex, sub_diag};
            auto prog = sub_parser.parse_program();
            if (sub_diag.has_errors()) continue;
            auto declared = declared_module_path(prog);
            if (!declared)
            {
                load_error = RuntimeError{
                    "imported module file must declare module '" + module_path + "'", SourceSpan{}};
                return nullptr;
            }
            if (*declared != module_path)
            {
                load_error = RuntimeError{"module declaration '" + *declared +
                                              "' does not match import path '" + module_path + "'",
                                          SourceSpan{}};
                return nullptr;
            }

            Evaluator sub_eval{sub_diag};
            sub_eval.set_module_registry(_module_reg);
            auto result = sub_eval.eval_program(std::move(prog));
            if (!result) continue; // evaluation failed

            std::string package_error;
            auto package = ModuleRegistry::package_info_for_file(file_path, &package_error);
            if (!package_error.empty())
            {
                load_error = RuntimeError{package_error, SourceSpan{}};
                return nullptr;
            }
            _module_reg->register_module(module_path, sub_eval.global_env(),
                                         sub_eval.module_exports(), sub_eval.module_internals(),
                                         package ? package->root : std::string{},
                                         package ? package->name : std::string{},
                                         package ? package->version : std::string{});
            return _module_reg->find(module_path);
        }
        return nullptr;
    };

    std::string module_path = d.path;
    std::string import_symbol = d.symbol;
    ModuleRegistry::ModuleInfo* info = load_module(module_path);
    if (load_error) return std::unexpected(EvalSignal{*load_error});

    if (!info && import_symbol.empty() && !d.is_wildcard)
    {
        auto dot = d.path.rfind('.');
        if (dot != std::string::npos && dot > 0 && dot + 1 < d.path.size())
        {
            std::string candidate_module = d.path.substr(0, dot);
            std::string candidate_symbol = d.path.substr(dot + 1);
            if (auto* split_info = load_module(candidate_module))
            {
                module_path = std::move(candidate_module);
                import_symbol = std::move(candidate_symbol);
                info = split_info;
            }
            if (load_error) return std::unexpected(EvalSignal{*load_error});
        }
    }

    if (!info)
    {
        // Module not found — not an error (may be a future std-lib stub)
        return ok(Value::nil());
    }

    // Determine which names to bring into scope
    bool same_package_internal =
        !info->package_root.empty() && info->package_root == _module_reg->current_package_root();
    auto is_visible_import = [&](const std::string& name)
    {
        return info->exports.contains(name) ||
               (same_package_internal && info->internals.contains(name));
    };
    auto visible_names = [&]()
    {
        std::set<std::string> names = info->exports;
        if (same_package_internal)
        {
            names.insert(info->internals.begin(), info->internals.end());
        }
        return names;
    };

    if (!import_symbol.empty())
    {
        // import Foo.Bar.symbol  or  import Foo.Bar.symbol as Alias
        if (!is_visible_import(import_symbol))
        {
            return runtime_err("imported symbol '" + import_symbol +
                               "' is not exported by module '" + module_path + "'");
        }
        auto val = info->env->lookup(import_symbol);
        if (val)
        {
            std::string local = d.alias.empty() ? import_symbol : d.alias;
            if (env.has_local(local))
            {
                return runtime_err("import conflicts with existing binding '" + local + "'");
            }
            env.define_value_entity(local, *val);
        }
    }
    else if (d.is_wildcard)
    {
        // import Foo.Bar.*
        for (const auto& name : visible_names())
        {
            auto val = info->env->lookup(name);
            if (val)
            {
                if (env.has_local(name))
                {
                    return runtime_err("import conflicts with existing binding '" + name + "'");
                }
                env.define_value_entity(name, *val);
            }
        }
    }
    else
    {
        // import Foo.Bar  — bring all visible names into scope; with alias,
        // bind Alias as a tuple.
        if (!d.alias.empty())
        {
            if (env.has_local(d.alias))
            {
                return runtime_err("import conflicts with existing binding '" + d.alias + "'");
            }
            std::map<std::string, Value> fields;
            for (const auto& name : visible_names())
            {
                auto val = info->env->lookup(name);
                if (val)
                {
                    fields.emplace(name, *val);
                }
            }
            env.define_value_entity(d.alias, Value::from_named_tuple(std::move(fields)));
            return ok(Value::nil());
        }

        // import Foo.Bar  — bring all visible names into scope.
        for (const auto& name : visible_names())
        {
            auto val = info->env->lookup(name);
            if (val)
            {
                std::string local = name;
                if (env.has_local(local))
                {
                    return runtime_err("import conflicts with existing binding '" + local + "'");
                }
                env.define_value_entity(local, *val);
            }
        }
    }

    return ok(Value::nil());
}

} // namespace elysc
