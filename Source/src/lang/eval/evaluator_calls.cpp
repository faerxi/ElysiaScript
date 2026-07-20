#include "evaluator.hpp"

#include "util/checked_integer.hpp"
#include "util/overload.hpp"

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace elysc
{

using namespace ast;

namespace
{
std::string type_node_name(const ast::Node* node)
{
    if (!node)
    {
        return {};
    }
    return variant_visit<std::string>(
        node->data,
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
} // namespace

EvalResult Evaluator::eval_call(const CallExpr& d, Environment& env)
{
    if (d.callee && d.callee->is<FieldAccess>())
    {
        const auto& fa = d.callee->get<FieldAccess>();
        if (fa.object && fa.object->is<Ident>())
        {
            std::string trait_name = fa.object->get<Ident>().name;
            bool is_trait = false;
            {
                std::scoped_lock lock(_entity_mutex);
                if (auto alias = _trait_alias_targets.find(trait_name);
                    alias != _trait_alias_targets.end())
                {
                    trait_name = alias->second;
                }
                is_trait = _declared_traits.contains(trait_name);
            }
            if (is_trait)
            {
                if (d.args.empty())
                {
                    return runtime_err("trait-qualified call requires a receiver", d.callee->span);
                }
                auto recv_res = eval(d.args.front().value, env);
                if (!recv_res)
                {
                    return recv_res;
                }
                std::vector<Value> rest;
                std::vector<std::string> rest_names;
                rest.reserve(d.args.size() - 1);
                rest_names.reserve(d.args.size() - 1);
                for (auto arg = std::next(d.args.begin()); arg != d.args.end(); ++arg)
                {
                    auto res = eval(arg->value, env);
                    if (!res)
                    {
                        return res;
                    }
                    rest.push_back(std::move(*res));
                    rest_names.push_back(arg->name);
                }
                return dispatch_trait_method(std::move(*recv_res), trait_name, fa.field,
                                             std::move(rest), std::move(rest_names),
                                             d.callee->span);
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
        if (callee.as_closure().return_type.kind == RuntimeTypeAnnotation::Kind::Async)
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
                  closure.params[i].type_annot.kind == RuntimeTypeAnnotation::Kind::Async))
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

EvalResult Evaluator::dispatch_method(Value receiver, const std::string& name,
                                      std::vector<Value> args, std::vector<std::string> arg_names,
                                      SourceSpan span, Environment& env)
{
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
                for (auto& arg : args)
                {
                    full.push_back(std::move(arg));
                }
                std::vector<std::string> names(full.size());
                return call_closure(method.as_closure(), std::move(full), std::move(names), span);
            }
        }
        Value inner = sv.inner ? *sv.inner : Value::nil();
        return dispatch_method(std::move(inner), name, std::move(args), std::move(arg_names), span,
                               env);
    }

    if (receiver.kind() == ValueKind::Ref)
    {
        auto cell = receiver.as_ref().get();
        if (!cell)
        {
            return ok(Value::nil());
        }
        return dispatch_method(*cell, name, std::move(args), std::move(arg_names), span, env);
    }

    std::string tn = receiver.type_name();
    std::optional<Value> registry_method;
    {
        std::scoped_lock lock(_entity_mutex);
        if (auto type_traits = _type_traits.find(tn); type_traits != _type_traits.end())
        {
            std::vector<std::string> candidates;
            for (const auto& trait : type_traits->second)
            {
                const bool required = [&]
                {
                    auto required_trait = _trait_methods.find(trait);
                    return required_trait != _trait_methods.end() &&
                           required_trait->second.contains(name);
                }();
                const bool provided = [&]
                {
                    auto provided_trait = _trait_methods_impls.find(trait);
                    return provided_trait != _trait_methods_impls.end() &&
                           provided_trait->second.contains(name);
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
            if (auto method = it->second.find(name); method != it->second.end())
            {
                registry_method = method->second;
            }
        }

        if (!registry_method)
        {
            if (auto type_traits = _type_traits.find(tn); type_traits != _type_traits.end())
            {
                for (const auto& trait : type_traits->second)
                {
                    auto implementations = _trait_methods_impls.find(trait);
                    if (implementations == _trait_methods_impls.end())
                    {
                        continue;
                    }
                    if (auto method = implementations->second.find(name);
                        method != implementations->second.end())
                    {
                        registry_method = method->second;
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
        for (auto& arg : args)
        {
            full.push_back(std::move(arg));
        }
        std::vector<std::string> names(full.size());
        return call_closure(method.as_closure(), std::move(full), std::move(names), span);
    }

    if (receiver.kind() == ValueKind::StructInstance)
    {
        const auto& fields = receiver.as_struct_instance().fields;
        if (fields)
        {
            if (auto field = fields->find(name);
                field != fields->end() && field->second.kind() == ValueKind::Closure)
            {
                Value method = field->second;
                return call_closure(method.as_closure(), std::move(args), std::move(arg_names),
                                    span);
            }
        }
    }
    if (receiver.kind() == ValueKind::NamedTuple)
    {
        const auto& tuple = receiver.as_named_tuple();
        if (auto field = tuple.find(name);
            field != tuple.end() && field->second.kind() == ValueKind::Closure)
        {
            Value method = field->second;
            return call_closure(method.as_closure(), std::move(args), std::move(arg_names), span);
        }
    }

    if (auto fn = env.lookup(name); fn && fn->kind() == ValueKind::Closure)
    {
        std::vector<Value> full;
        full.reserve(args.size() + 1);
        full.push_back(std::move(receiver));
        for (auto& arg : args)
        {
            full.push_back(std::move(arg));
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
        auto& some = receiver.as_some();
        receiver = some.inner ? *some.inner : Value::nil();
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

    std::string type_name = receiver.type_name();
    Value method;
    bool found = false;
    {
        std::scoped_lock lock(_entity_mutex);
        if (auto traits = _type_traits.find(type_name);
            traits == _type_traits.end() || !traits->second.contains(trait))
        {
            return runtime_err(type_name + " does not implement trait '" + trait + "'", span);
        }
        if (auto implementations = _trait_methods_impls.find(trait);
            implementations != _trait_methods_impls.end())
        {
            if (auto item = implementations->second.find(name); item != implementations->second.end())
            {
                method = item->second;
                found = true;
            }
        }
        if (!found)
        {
            if (auto methods = _methods.find(type_name); methods != _methods.end())
            {
                if (auto item = methods->second.find(name); item != methods->second.end())
                {
                    method = item->second;
                    found = true;
                }
            }
        }
    }
    if (!found)
    {
        return runtime_err("trait '" + trait + "' has no method '" + name + "' for " + type_name,
                           span);
    }

    std::vector<Value> full;
    full.reserve(args.size() + 1);
    full.push_back(std::move(receiver));
    for (auto& arg : args)
    {
        full.push_back(std::move(arg));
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

    if (annot->is<SomeTypeExpr>())
    {
        if (v.kind() == ValueKind::Some)
        {
            return v;
        }
        SomeVal some;
        auto vtable = std::make_shared<VTable>();
        vtable->trait_name = type_node_name(annot->get<SomeTypeExpr>().trait.get());
        {
            std::scoped_lock lock(_entity_mutex);
            if (auto methods = _methods.find(v.type_name()); methods != _methods.end())
            {
                vtable->methods = methods->second;
            }
            if (auto implementations = _trait_methods_impls.find(vtable->trait_name);
                implementations != _trait_methods_impls.end())
            {
                for (const auto& [method_name, method] : implementations->second)
                {
                    vtable->methods[method_name] = method;
                }
            }
        }
        some.inner = std::make_shared<Value>(std::move(v));
        some.vtable = std::move(vtable);
        return Value::from_some(std::move(some));
    }

    auto wrap_ref = [&](RefVal::Mode mode, const ast::Node* inner) -> Value
    {
        if (v.kind() == ValueKind::Ref)
        {
            auto cell = v.as_ref().get();
            RefVal ref;
            ref.mode = mode;
            if (mode == RefVal::Mode::Weak)
            {
                ref.weakref = cell;
            }
            else
            {
                ref.strong = cell;
            }
            return Value::from_ref(std::move(ref));
        }
        Value boxed = coerce_to_annotation(std::move(v), inner);
        auto cell = std::make_shared<Value>(std::move(boxed));
        RefVal ref;
        ref.mode = mode;
        if (mode == RefVal::Mode::Weak)
        {
            ref.weakref = cell;
        }
        else
        {
            ref.strong = cell;
        }
        return Value::from_ref(std::move(ref));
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
        SomeVal some;
        auto vtable = std::make_shared<VTable>();
        vtable->trait_name = annot.name;
        {
            std::scoped_lock lock(_entity_mutex);
            if (auto methods = _methods.find(v.type_name()); methods != _methods.end())
            {
                vtable->methods = methods->second;
            }
            if (auto implementations = _trait_methods_impls.find(vtable->trait_name);
                implementations != _trait_methods_impls.end())
            {
                for (const auto& [method_name, method] : implementations->second)
                {
                    vtable->methods[method_name] = method;
                }
            }
        }
        some.inner = std::make_shared<Value>(std::move(v));
        some.vtable = std::move(vtable);
        return Value::from_some(std::move(some));
    }

    auto wrap_ref = [&](RefVal::Mode mode) -> Value
    {
        if (v.kind() == ValueKind::Ref)
        {
            auto cell = v.as_ref().get();
            RefVal ref;
            ref.mode = mode;
            if (mode == RefVal::Mode::Weak)
            {
                ref.weakref = cell;
            }
            else
            {
                ref.strong = cell;
            }
            return Value::from_ref(std::move(ref));
        }
        Value boxed = coerce_inner(std::move(v));
        auto cell = std::make_shared<Value>(std::move(boxed));
        RefVal ref;
        ref.mode = mode;
        if (mode == RefVal::Mode::Weak)
        {
            ref.weakref = cell;
        }
        else
        {
            ref.strong = cell;
        }
        return Value::from_ref(std::move(ref));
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

EvalResult Evaluator::eval_field(const FieldAccess& d, Environment& env)
{
    auto obj_res = eval(d.object, env);
    if (!obj_res)
    {
        return obj_res;
    }
    auto access_field = [&](Value obj) -> EvalResult
    {
        if (d.optional && obj.is_nil())
        {
            return ok(Value::nil());
        }

        if (obj.kind() == ValueKind::Ref)
        {
            auto& ref = obj.as_ref();
            auto cell = ref.get();
            if (ref.mode == RefVal::Mode::Borrow && d.field == "value")
            {
                return ok(cell ? *cell : Value::nil());
            }
            if (ref.mode == RefVal::Mode::Weak && d.field == "value")
            {
                return ok(cell ? *cell : Value::nil());
            }
            if (!cell)
            {
                return ok(Value::nil());
            }
            obj = *cell;
        }
        if (obj.kind() == ValueKind::Some)
        {
            const auto& some = obj.as_some();
            if (!some.inner)
            {
                obj = Value::nil();
            }
            else
            {
                auto inner = clone_runtime_value(*some.inner, d.object ? d.object->span : SourceSpan{});
                if (!inner)
                {
                    return inner;
                }
                obj = std::move(*inner);
            }
        }
        if (obj.kind() == ValueKind::Error && obj.as_error().inner)
        {
            auto inner = clone_runtime_value(*obj.as_error().inner, d.object ? d.object->span : SourceSpan{});
            if (!inner)
            {
                return inner;
            }
            obj = std::move(*inner);
        }

        if (obj.kind() == ValueKind::StructInstance)
        {
            const auto& fields = obj.as_struct_instance().fields;
            if (fields)
            {
                if (auto item = fields->find(d.field); item != fields->end())
                {
                    return clone_runtime_value(item->second, d.object ? d.object->span : SourceSpan{});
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
                return dispatch_method(std::move(obj), d.field, {}, {},
                                       d.object ? d.object->span : SourceSpan{}, env);
            }
            return runtime_err("struct has no field '" + d.field + "'");
        }
        if (obj.kind() == ValueKind::List)
        {
            auto index = parse_field_index(d.field);
            if (!index)
            {
                return runtime_err("cannot access field '" + d.field + "' on list");
            }
            const auto& values = obj.as_list();
            if (*index >= values.size())
            {
                return runtime_err("list index ." + d.field + " is out of bounds");
            }
            return clone_runtime_value(values[*index], d.object ? d.object->span : SourceSpan{});
        }
        if (obj.kind() == ValueKind::NamedTuple)
        {
            const auto& tuple = obj.as_named_tuple();
            if (auto item = tuple.find(d.field); item != tuple.end())
            {
                return clone_runtime_value(item->second, d.object ? d.object->span : SourceSpan{});
            }
            return runtime_err("tuple has no field '" + d.field + "'");
        }

        auto fn_opt = env.lookup(d.field);
        if (fn_opt && fn_opt->kind() == ValueKind::Closure)
        {
            return ok(std::move(*fn_opt));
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

} // namespace elysc
