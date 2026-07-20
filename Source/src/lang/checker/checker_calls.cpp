#include "checker.hpp"

#include "util/overload.hpp"

#include <algorithm>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace elysc
{

using namespace ast;

namespace
{
std::string name_of_type(const TypeInfo& t)
{
    switch (t.kind())
    {
        case TypeInfo::Kind::Int:
            return "Int";
        case TypeInfo::Kind::Float:
            return "Float";
        case TypeInfo::Kind::Bool:
            return "Bool";
        case TypeInfo::Kind::String:
            return "String";
        case TypeInfo::Kind::Char:
            return "Char";
        case TypeInfo::Kind::Path:
            return "Path";
        case TypeInfo::Kind::Nil:
            return "Nil";
        case TypeInfo::Kind::Named:
        case TypeInfo::Kind::Trait:
            return t.type_name();
        case TypeInfo::Kind::NamedTuple:
            return t.type_name();
        default:
            return {};
    }
}
} // namespace

TypeInfo TypeChecker::infer_call(const ast::CallExpr& d, TypeEnv& env)
{
    if (d.callee && d.callee->is<FieldAccess>())
    {
        const auto& fa = d.callee->get<FieldAccess>();
        TypeInfo field_callee_t = infer(*d.callee, env);

        if (field_callee_t.kind() != TypeInfo::Kind::Func && fa.object && fa.object->is<Ident>())
        {
            const auto& trait = fa.object->get<Ident>().name;
            if (is_known_trait(trait))
            {
                std::vector<TypeInfo> arg_types;
                arg_types.reserve(d.args.size());
                bool async_result = false;
                for (const auto& a : d.args)
                {
                    TypeInfo arg_t = a.value ? infer(*a.value, env) : TypeInfo::unknown();
                    if (arg_t.kind() == TypeInfo::Kind::Async)
                    {
                        arg_t = arg_t.inner();
                        async_result = true;
                    }
                    arg_types.push_back(std::move(arg_t));
                }
                if (arg_types.empty())
                {
                    _diag.error(d.callee->span, "trait-qualified call requires a receiver");
                    return TypeInfo::unknown();
                }
                if (!arg_types.front().is_unknown() &&
                    !type_implements_trait(arg_types.front(), trait))
                {
                    _diag.error(d.args.front().value ? d.args.front().value->span : d.callee->span,
                                "type " + arg_types.front().to_string() +
                                    " does not implement trait '" + trait + "'");
                }
                if (auto ext = _trait_extension_method_types.find(trait);
                    ext != _trait_extension_method_types.end())
                {
                    if (auto mt = ext->second.find(fa.field); mt != ext->second.end())
                    {
                        auto result = mt->second.ret_type();
                        return async_result ? TypeInfo::async_(std::move(result)) : result;
                    }
                }
                if (auto req = _trait_method_types.find(trait); req != _trait_method_types.end())
                {
                    if (auto mt = req->second.find(fa.field); mt != req->second.end())
                    {
                        auto result = mt->second.ret_type();
                        return async_result ? TypeInfo::async_(std::move(result)) : result;
                    }
                }
                return TypeInfo::unknown();
            }
        }

        if (field_callee_t.kind() != TypeInfo::Kind::Func)
        {
            TypeInfo recv_t = fa.object ? infer(*fa.object, env) : TypeInfo::unknown();
            bool async_arg_result = false;
            for (const auto& a : d.args)
            {
                if (a.value)
                {
                    auto arg_t = infer(*a.value, env);
                    if (arg_t.kind() == TypeInfo::Kind::Async)
                    {
                        async_arg_result = true;
                    }
                }
            }
            bool async_result = false;
            if (recv_t.kind() == TypeInfo::Kind::Async)
            {
                recv_t = recv_t.inner();
                async_result = true;
            }
            if (async_arg_result)
            {
                async_result = true;
            }
            if (recv_t.kind() == TypeInfo::Kind::Mut || recv_t.kind() == TypeInfo::Kind::Owned ||
                recv_t.kind() == TypeInfo::Kind::Shared || recv_t.kind() == TypeInfo::Kind::Weak)
            {
                recv_t = recv_t.inner();
            }
            bool optional_result = false;
            if (fa.optional)
            {
                if (recv_t.is_optional())
                {
                    recv_t = recv_t.inner();
                    optional_result = true;
                }
                else if (!recv_t.is_unknown())
                {
                    _diag.error(fa.object ? fa.object->span : d.callee->span,
                                "optional chain receiver must be optional, got " + recv_t.to_string());
                }
            }
            auto call_result = [&](const TypeInfo& ty)
            {
                TypeInfo result = optional_result ? TypeInfo::optional(ty) : ty;
                return async_result ? TypeInfo::async_(std::move(result)) : result;
            };
            if (recv_t.kind() == TypeInfo::Kind::Some)
            {
                std::string trait = name_of_type(recv_t.inner());
                if (auto ext = _trait_extension_method_types.find(trait);
                    ext != _trait_extension_method_types.end())
                {
                    if (auto mt = ext->second.find(fa.field); mt != ext->second.end())
                    {
                        return call_result(mt->second.ret_type());
                    }
                }
                if (auto req = _trait_method_types.find(trait); req != _trait_method_types.end())
                {
                    if (auto mt = req->second.find(fa.field); mt != req->second.end())
                    {
                        return call_result(mt->second.ret_type());
                    }
                }
            }
            std::string tn = name_of_type(recv_t);
            if (!tn.empty())
            {
                if (auto tt = _type_traits.find(tn); tt != _type_traits.end())
                {
                    std::vector<std::string> candidates;
                    for (const auto& trait : tt->second)
                    {
                        auto req = _trait_methods.find(trait);
                        if (req != _trait_methods.end() && req->second.contains(fa.field))
                        {
                            candidates.push_back(trait);
                        }
                    }
                    if (candidates.size() > 1)
                    {
                        _diag.error(d.callee->span, "ambiguous method '" + fa.field + "' on " + tn +
                                                        "; qualify with " + candidates.front() + "." +
                                                        fa.field);
                    }
                }
                if (auto mt = _method_types.find(tn); mt != _method_types.end())
                {
                    if (auto method = mt->second.find(fa.field); method != mt->second.end())
                    {
                        return call_result(method->second.ret_type());
                    }
                }
                if (auto tt = _type_traits.find(tn); tt != _type_traits.end())
                {
                    for (const auto& trait : tt->second)
                    {
                        auto ext = _trait_extension_method_types.find(trait);
                        if (ext == _trait_extension_method_types.end())
                        {
                            continue;
                        }
                        if (auto method = ext->second.find(fa.field); method != ext->second.end())
                        {
                            return call_result(method->second.ret_type());
                        }
                    }
                }
            }
            return TypeInfo::unknown();
        }
    }

    if (d.callee && d.callee->is<Ident>())
    {
        const auto* generic_def = lookup_generic_struct(d.callee->get<Ident>().name, env);
        if (generic_def && !generic_def->fields.empty())
        {
            bool has_named_value_args = std::any_of(d.args.begin(), d.args.end(),
                                                    [](const Arg& a) { return !a.name.empty(); });
            if (has_named_value_args || !d.args.empty())
            {
                auto generic_env = TypeEnv::make_child(env.shared_from_this());
                for (const auto& name : generic_def->param_names)
                {
                    generic_env->define(name, TypeInfo::typevar(name));
                }

                std::unordered_map<std::string, TypeInfo> binds;
                for (std::size_t field_index = 0; field_index < generic_def->fields.size(); ++field_index)
                {
                    const auto& field = generic_def->fields[field_index];
                    auto arg_it = has_named_value_args
                                      ? std::find_if(d.args.begin(), d.args.end(),
                                                     [&](const Arg& a)
                                                     { return a.name == field.name; })
                                      : (field_index < d.args.size() ? d.args.begin() + static_cast<std::ptrdiff_t>(field_index)
                                                                    : d.args.end());
                    if (arg_it == d.args.end() || !arg_it->value) continue;
                    auto pattern = from_type_node(field.type_annot.get(), generic_env.get());
                    auto actual = infer(*arg_it->value, env);
                    bind_typevars(pattern, actual, binds);
                }

                std::vector<TypeInfo> targs;
                targs.reserve(generic_def->param_names.size());
                for (const auto& name : generic_def->param_names)
                {
                    auto it = binds.find(name);
                    targs.push_back(it == binds.end() ? TypeInfo::unknown() : it->second);
                }
                if (auto inst = instantiate_generic_struct(*generic_def, targs, env))
                {
                    return *inst;
                }
            }
        }
    }

    TypeInfo callee_t = d.callee ? infer(*d.callee, env) : TypeInfo::unknown();

    std::vector<TypeInfo> arg_types;
    arg_types.reserve(d.args.size());
    for (const auto& a : d.args)
        arg_types.push_back(a.value ? infer(*a.value, env) : TypeInfo::unknown());

    if (d.callee && d.callee->is<Ident>())
    {
        const auto& callee_name = d.callee->get<Ident>().name;
        if (auto it = _func_param_info.find(callee_name); it != _func_param_info.end())
        {
            const auto& params = it->second;
            bool caller_named = std::any_of(d.args.begin(), d.args.end(),
                                            [](const Arg& arg) { return !arg.name.empty(); });
            if (caller_named)
            {
                std::unordered_set<std::string> param_names;
                for (const auto& param : params)
                {
                    if (!param.name.empty()) param_names.insert(param.name);
                }
                std::unordered_set<std::string> seen_arg_names;
                for (const auto& arg : d.args)
                {
                    if (arg.name.empty()) continue;
                    if (!param_names.contains(arg.name))
                    {
                        _diag.error(arg.value ? arg.value->span : SourceSpan{},
                                    "unknown named argument '" + arg.name + "'");
                    }
                    else if (!seen_arg_names.insert(arg.name).second)
                    {
                        _diag.error(arg.value ? arg.value->span : SourceSpan{},
                                    "duplicate named argument '" + arg.name + "'");
                    }
                }
            }
            std::vector<bool> consumed(d.args.size(), false);
            for (std::size_t i = 0; i < params.size(); ++i)
            {
                std::size_t arg_index = i;
                if (caller_named && !params[i].name.empty())
                {
                    auto found = std::find_if(d.args.begin(), d.args.end(), [&](const Arg& arg)
                                              { return arg.name == params[i].name; });
                    if (found == d.args.end())
                    {
                        continue;
                    }
                    arg_index = static_cast<std::size_t>(std::distance(d.args.begin(), found));
                }
                if (arg_index >= d.args.size())
                {
                    continue;
                }
                consumed[arg_index] = true;
                const auto& arg = d.args[arg_index];
                if (params[i].is_ref)
                {
                    if (!arg.is_ref)
                    {
                        _diag.error(arg.value ? arg.value->span : SourceSpan{},
                                    "argument " + std::to_string(i + 1) +
                                        " must be passed with 'ref' to ref parameter");
                    }
                    bool requires_mut = params[i].is_ref_mut;
                    if (!is_ref_argument_lvalue(arg.value.get(), env, requires_mut))
                    {
                        _diag.error(arg.value ? arg.value->span : SourceSpan{},
                                    requires_mut
                                        ? "ref mut argument must be a mutable binding or field"
                                        : "ref argument must be a binding or field");
                    }
                }
                else if (arg.is_ref)
                {
                    _diag.error(arg.value ? arg.value->span : SourceSpan{},
                                "argument " + std::to_string(i + 1) + " is not a ref parameter");
                }
            }
            for (std::size_t i = 0; i < d.args.size(); ++i)
            {
                if (!consumed[i] && d.args[i].is_ref)
                {
                    _diag.error(d.args[i].value ? d.args[i].value->span : SourceSpan{},
                                "argument " + std::to_string(i + 1) + " is not a ref parameter");
                }
            }
        }
    }

    if (callee_t.is_unknown()) return TypeInfo::unknown();

    if (callee_t.kind() == TypeInfo::Kind::NamedTuple)
    {
        const auto& flds = callee_t.fields();
        std::set<std::string> field_names;
        for (const auto& f : flds) field_names.insert(f.first);
        std::set<std::string> seen_arg_fields;
        for (std::size_t i = 0; i < d.args.size(); ++i)
        {
            const auto& arg = d.args[i];
            const TypeInfo* field_ty = nullptr;
            if (!arg.name.empty())
            {
                if (!field_names.contains(arg.name))
                {
                    _diag.error(arg.value ? arg.value->span : SourceSpan{},
                                "unknown field '" + arg.name + "'");
                }
                else if (!seen_arg_fields.insert(arg.name).second)
                {
                    _diag.error(arg.value ? arg.value->span : SourceSpan{},
                                "duplicate field '" + arg.name + "'");
                }
                for (const auto& f : flds)
                    if (f.first == arg.name)
                    {
                        field_ty = &f.second;
                        break;
                    }
            }
            else if (i < flds.size())
            {
                field_ty = &flds[i].second;
            }
            TypeInfo actual_ty =
                field_ty && arg.value
                    ? return_type_for_expected_ref(arg.value.get(), env, arg_types[i], *field_ty)
                    : arg_types[i];
            if (field_ty && !is_assignable(actual_ty, *field_ty))
            {
                _diag.error(arg.value ? arg.value->span : SourceSpan{},
                            "field '" + (arg.name.empty() ? std::to_string(i) : arg.name) +
                                "' type mismatch: got " + actual_ty.to_string() + ", expected " +
                                field_ty->to_string());
            }
        }
        return callee_t;
    }

    if (callee_t.kind() != TypeInfo::Kind::Func)
    {
        _diag.error(d.callee ? d.callee->span : SourceSpan{},
                    "called value has type " + callee_t.to_string() + " which is not callable");
        return TypeInfo::unknown();
    }

    const auto& param_types = callee_t.type_list();
    const std::vector<CallableParamInfo>* callable_params = nullptr;
    if (d.callee && d.callee->is<Ident>())
    {
        const auto& callee_name = d.callee->get<Ident>().name;
        if (auto it = _func_param_info.find(callee_name); it != _func_param_info.end())
        {
            callable_params = &it->second;
        }
    }

    bool has_variadic_pack_param =
        !param_types.empty() && param_types.back().kind() == TypeInfo::Kind::Pack;
    bool wrong_arity =
        !param_types.empty() && (has_variadic_pack_param ? arg_types.size() < param_types.size() - 1
                                                         : arg_types.size() != param_types.size());
    if (callable_params && callable_params->size() == param_types.size())
    {
        wrong_arity = arg_types.size() > param_types.size();
        bool caller_named = std::any_of(d.args.begin(), d.args.end(),
                                        [](const Arg& arg) { return !arg.name.empty(); });
        for (std::size_t i = 0; i < callable_params->size(); ++i)
        {
            const auto& param = (*callable_params)[i];
            bool supplied = false;
            if (caller_named && !param.name.empty())
            {
                supplied = std::any_of(d.args.begin(), d.args.end(),
                                       [&](const Arg& arg) { return arg.name == param.name; });
            }
            else
            {
                supplied = i < d.args.size();
            }
            if (!supplied && !param.has_default)
            {
                wrong_arity = true;
                break;
            }
        }
    }
    if (wrong_arity)
    {
        _diag.error(d.callee ? d.callee->span : SourceSpan{},
                    "wrong number of arguments: expected " + std::to_string(param_types.size()) +
                        ", got " + std::to_string(arg_types.size()));
    }
    else
    {
        bool caller_named = std::any_of(d.args.begin(), d.args.end(),
                                        [](const Arg& arg) { return !arg.name.empty(); });
        std::vector<std::pair<std::size_t, std::size_t>> arg_param_pairs;
        arg_param_pairs.reserve(arg_types.size());
        if (caller_named && callable_params && callable_params->size() == param_types.size())
        {
            for (std::size_t arg_index = 0; arg_index < d.args.size(); ++arg_index)
            {
                if (d.args[arg_index].name.empty()) continue;
                for (std::size_t param_index = 0; param_index < callable_params->size();
                     ++param_index)
                {
                    if ((*callable_params)[param_index].name == d.args[arg_index].name)
                    {
                        arg_param_pairs.emplace_back(arg_index, param_index);
                        break;
                    }
                }
            }
        }
        else
        {
            std::size_t pair_count = has_variadic_pack_param
                                         ? arg_types.size()
                                         : std::min(arg_types.size(), param_types.size());
            for (std::size_t i = 0; i < pair_count; ++i)
            {
                arg_param_pairs.emplace_back(i,
                                             has_variadic_pack_param && i >= param_types.size() - 1
                                                 ? param_types.size() - 1
                                                 : i);
            }
        }

        bool async_result = false;
        std::vector<TypeInfo> effective_arg_types = arg_types;
        auto expected_arg_type = [&](std::size_t arg_index, std::size_t param_index,
                                     const std::vector<TypeInfo>& params) -> TypeInfo
        {
            const auto& param = params[param_index];
            if (!has_variadic_pack_param || param_index + 1 != params.size() ||
                param.kind() != TypeInfo::Kind::Pack)
            {
                return param;
            }
            if (arg_types.size() == params.size() && arg_index == param_index &&
                arg_types[arg_index].kind() == TypeInfo::Kind::Positional)
            {
                return param;
            }
            return param.inner();
        };
        for (const auto& [arg_index, param_index] : arg_param_pairs)
        {
            if (arg_index >= effective_arg_types.size() || param_index >= param_types.size())
            {
                continue;
            }
            if (effective_arg_types[arg_index].kind() == TypeInfo::Kind::Async &&
                param_types[param_index].kind() != TypeInfo::Kind::Async)
            {
                effective_arg_types[arg_index] = effective_arg_types[arg_index].inner();
                async_result = true;
            }
            TypeInfo expected = expected_arg_type(arg_index, param_index, param_types);
            if (expected.kind() == TypeInfo::Kind::Pack &&
                effective_arg_types[arg_index].kind() == TypeInfo::Kind::Positional)
            {
                TypeInfo element = TypeInfo::unknown();
                for (const auto& elem : effective_arg_types[arg_index].type_list())
                {
                    if (element.is_unknown())
                    {
                        element = elem;
                    }
                    else if (!elem.is_unknown() && !is_assignable(elem, element))
                    {
                        element = TypeInfo::unknown();
                        break;
                    }
                }
                effective_arg_types[arg_index] = TypeInfo::pack(std::move(element));
            }
        }

        std::unordered_map<std::string, TypeInfo> binds;
        for (const auto& [arg_index, param_index] : arg_param_pairs)
        {
            bind_typevars(expected_arg_type(arg_index, param_index, param_types),
                          effective_arg_types[arg_index], binds);
        }

        for (const auto& [tv, actual] : binds)
        {
            auto c_it = _typevar_constraints.find(tv);
            if (c_it == _typevar_constraints.end())
            {
                continue;
            }
            for (const auto& atom : c_it->second)
            {
                bool holds = is_known_trait(atom.trait) ? type_implements_trait(actual, atom.trait)
                                                        : (name_of_type(actual) == atom.trait);
                if (atom.negated)
                {
                    if (holds)
                    {
                        _diag.error(d.callee ? d.callee->span : SourceSpan{},
                                    "type " + actual.to_string() + " violates constraint 'not " +
                                        atom.trait + "'");
                    }
                }
                else if (!holds)
                {
                    _diag.error(d.callee ? d.callee->span : SourceSpan{},
                                "type " + actual.to_string() + " does not satisfy constraint '" +
                                    atom.trait + "'");
                }
            }
        }

        for (const auto& [tv, actual] : binds)
        {
            auto p_it = _typevar_predicates.find(tv);
            if (p_it == _typevar_predicates.end())
            {
                continue;
            }
            for (const auto& pred : p_it->second)
            {
                if (!satisfies_predicate(actual, pred))
                {
                    _diag.error(d.callee ? d.callee->span : SourceSpan{},
                                "type " + actual.to_string() + " does not satisfy constraint '" +
                                    pred.to_string() + "'");
                }
            }
        }

        for (const auto& rel : _typevar_relations)
        {
            auto ai = binds.find(rel.a);
            auto bi = binds.find(rel.b);
            if (ai == binds.end() || bi == binds.end())
            {
                continue;
            }
            bool equal = ai->second.to_string() == bi->second.to_string();
            if (rel.must_be_equal && !equal)
            {
                _diag.error(d.callee ? d.callee->span : SourceSpan{},
                            "type parameters must be equal but got " + ai->second.to_string() +
                                " and " + bi->second.to_string());
            }
            else if (!rel.must_be_equal && equal)
            {
                _diag.error(d.callee ? d.callee->span : SourceSpan{},
                            "type parameters must differ but both are " + ai->second.to_string());
            }
        }

        for (const auto& disj : _typevar_disjunctions)
        {
            bool satisfied = false;
            bool inconclusive = false;
            for (const auto& branch : disj.branches)
            {
                bool branch_holds = true;
                bool branch_unknown = false;
                for (const auto& lit : branch)
                {
                    switch (eval_where_literal(lit, binds))
                    {
                        case LitState::Hold:
                            break;
                        case LitState::Fail:
                            branch_holds = false;
                            break;
                        case LitState::Unknown:
                            branch_unknown = true;
                            break;
                    }
                    if (!branch_holds) break;
                }
                if (branch_holds && !branch_unknown)
                {
                    satisfied = true;
                    break;
                }
                if (branch_holds && branch_unknown)
                {
                    inconclusive = true;
                }
            }
            if (!satisfied && !inconclusive && !disj.branches.empty())
            {
                _diag.error(d.callee ? d.callee->span : SourceSpan{},
                            "type arguments satisfy no branch of the 'where' "
                            "disjunction constraint");
            }
        }

        std::vector<TypeInfo> inst_params;
        inst_params.reserve(param_types.size());
        for (const auto& p : param_types)
        {
            inst_params.push_back(substitute_typevars(p, binds));
        }

        for (const auto& [arg_index, param_index] : arg_param_pairs)
        {
            if (param_index >= inst_params.size()) continue;
            auto expected = expected_arg_type(arg_index, param_index, inst_params);
            if (!is_assignable(effective_arg_types[arg_index], expected))
            {
                _diag.error(d.args[arg_index].value ? d.args[arg_index].value->span : SourceSpan{},
                            "argument " + std::to_string(arg_index + 1) + " type mismatch: got " +
                                effective_arg_types[arg_index].to_string() + ", expected " +
                                expected.to_string());
            }
        }

        TypeInfo result = substitute_typevars(callee_t.ret_type(), binds);
        if (!async_result || result.kind() == TypeInfo::Kind::Async)
        {
            return result;
        }
        return TypeInfo::async_(std::move(result));
    }

    return callee_t.ret_type();
}

} // namespace elysc
