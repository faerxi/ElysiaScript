#include "checker.hpp"

namespace elysc
{

std::string TypeChecker::trait_constraint_name(const TypeInfo& t)
{
    if (t.kind() == TypeInfo::Kind::Trait)
    {
        return t.type_name();
    }
    if (t.kind() == TypeInfo::Kind::Named)
    {
        return t.type_name();
    }
    if (t.kind() == TypeInfo::Kind::Any || t.kind() == TypeInfo::Kind::Some)
    {
        return trait_constraint_name(t.inner());
    }
    if (t.kind() == TypeInfo::Kind::Union)
    {
        if (t.left().kind() == TypeInfo::Kind::Named)
        {
            return t.left().type_name();
        }
    }
    return {};
}

bool TypeChecker::is_known_trait(std::string const& name) const
{
    return _declared_traits.contains(name);
}

bool TypeChecker::satisfies_predicate(const TypeInfo& from, const TypeInfo& pred) const
{
    if (from.is_unknown() || from.is_typevar()) return true;
    if (from.is_mut() || from.kind() == TypeInfo::Kind::Owned ||
        from.kind() == TypeInfo::Kind::Shared || from.kind() == TypeInfo::Kind::Weak)
    {
        return satisfies_predicate(from.inner(), pred);
    }
    switch (pred.kind())
    {
        case TypeInfo::Kind::Trait:
            return type_implements_trait(from, pred.type_name());
        case TypeInfo::Kind::Any:
        case TypeInfo::Kind::Some:
            return satisfies_predicate(from, pred.inner());
        case TypeInfo::Kind::TraitAnd:
            return satisfies_predicate(from, pred.left()) &&
                   satisfies_predicate(from, pred.right());
        case TypeInfo::Kind::TraitOr:
            return satisfies_predicate(from, pred.left()) ||
                   satisfies_predicate(from, pred.right());
        case TypeInfo::Kind::TraitNot:
            return !satisfies_predicate(from, pred.inner());
        default:
            return from.to_string() == pred.to_string();
    }
}

bool TypeChecker::type_implements_trait(const TypeInfo& ty, const std::string& trait) const
{
    std::string name;
    switch (ty.kind())
    {
        case TypeInfo::Kind::Int:
            name = "Int";
            break;
        case TypeInfo::Kind::Float:
            name = "Float";
            break;
        case TypeInfo::Kind::String:
            name = "String";
            break;
        case TypeInfo::Kind::Bool:
            name = "Bool";
            break;
        case TypeInfo::Kind::Char:
            name = "Char";
            break;
        case TypeInfo::Kind::Path:
            name = "Path";
            break;
        case TypeInfo::Kind::Nil:
            name = "Nil";
            break;
        case TypeInfo::Kind::Named:
            name = ty.type_name();
            break;
        case TypeInfo::Kind::NamedTuple:
            name = ty.type_name();
            break;
        default:
            return false;
    }

    if (auto ut = _type_traits.find(name); ut != _type_traits.end() && ut->second.contains(trait))
    {
        return true;
    }
    return false;
}

bool TypeChecker::is_assignable(const TypeInfo& from, const TypeInfo& to) const
{
    if (from.is_unknown() || to.is_unknown()) return true;
    if (from.is_typevar() || to.is_typevar()) return true;
    if (from.is_never()) return true;
    if (to.is_predicate()) return satisfies_predicate(from, to);
    if (from == to) return true;
    if (from.is_nil() && to.is_optional()) return true;
    if (to.is_optional() && is_assignable(from, to.inner())) return true;
    if (to.is_union())
    {
        if (is_assignable(from, to.left()) || is_assignable(from, to.right())) return true;
    }
    if (from.kind() == TypeInfo::Kind::Dict && to.kind() == TypeInfo::Kind::Dict)
    {
        return is_assignable(from.left(), to.left()) && is_assignable(from.right(), to.right());
    }
    if (from.kind() == TypeInfo::Kind::Pack && to.kind() == TypeInfo::Kind::Pack)
    {
        return is_assignable(from.inner(), to.inner());
    }
    if (from.kind() == TypeInfo::Kind::Func && to.kind() == TypeInfo::Kind::Func)
    {
        const auto& from_params = from.type_list();
        const auto& to_params = to.type_list();
        if (from_params.size() != to_params.size()) return false;
        for (std::size_t i = 0; i < from_params.size(); ++i)
        {
            if (!is_assignable(from_params[i], to_params[i])) return false;
        }
        return is_assignable(from.ret_type(), to.ret_type());
    }
    if (from.is_throwable() && to.is_throwable())
    {
        return is_assignable(from.left(), to.left()) && is_assignable(from.right(), to.right());
    }
    if (to.is_throwable() && is_assignable(from, to.left())) return true;
    if (to.kind() == TypeInfo::Kind::Pack && from.kind() == TypeInfo::Kind::Positional)
    {
        for (const auto& elem : from.type_list())
        {
            if (!is_assignable(elem, to.inner())) return false;
        }
        return true;
    }
    if (to.kind() == TypeInfo::Kind::Async && is_assignable(from, to.inner())) return true;
    if ((to.kind() == TypeInfo::Kind::Owned || to.kind() == TypeInfo::Kind::Shared ||
         to.kind() == TypeInfo::Kind::Weak))
    {
        TypeInfo f = from;
        if (f.kind() == TypeInfo::Kind::Owned || f.kind() == TypeInfo::Kind::Shared ||
            f.kind() == TypeInfo::Kind::Weak)
        {
            f = f.inner();
        }
        if (is_assignable(f, to.inner())) return true;
    }
    if (to.is_mut() && is_assignable(from, to.inner())) return true;
    if (from.kind() == TypeInfo::Kind::Named && to.kind() == TypeInfo::Kind::Named)
        return from.type_name() == to.type_name();
    if (from.kind() == TypeInfo::Kind::Int && to.kind() == TypeInfo::Kind::Float) return true;
    return false;
}

bool TypeChecker::union_contains(const TypeInfo& union_ty, const TypeInfo& ty) const
{
    if (!union_ty.is_union()) return is_assignable(ty, union_ty);
    return union_contains(union_ty.left(), ty) || union_contains(union_ty.right(), ty);
}

} // namespace elysc
