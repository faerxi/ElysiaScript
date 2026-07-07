#include "type_info.hpp"

namespace elysc
{

// ── TypeInfoData fully defined here — TypeInfo is a complete type at this point ─
struct TypeInfoData
{
    TypeInfo inner; ///< Optional / Async / Mut / Ref / Pack / Owned / Shared / Weak
    TypeInfo left;  ///< Union LHS  / Throwable value  / Dict key
    TypeInfo right; ///< Union RHS  / Throwable error  / Dict val
    TypeInfo ret_;  ///< Func return type
    std::vector<TypeInfo> type_list;                      ///< Func params, Positional elems
    std::string name;                                     ///< Named type name
    std::vector<std::pair<std::string, TypeInfo>> fields; ///< NamedTuple fields
};

// ── Special members — defined here so TypeInfoData is fully known ─────────────
TypeInfo::TypeInfo() noexcept = default;
TypeInfo::~TypeInfo() = default;
TypeInfo::TypeInfo(const TypeInfo&) = default;
TypeInfo::TypeInfo(TypeInfo&&) noexcept = default;
TypeInfo& TypeInfo::operator=(const TypeInfo&) = default;
TypeInfo& TypeInfo::operator=(TypeInfo&&) noexcept = default;

// ── Scalar factories ──────────────────────────────────────────────────────────
TypeInfo TypeInfo::unknown() noexcept
{
    return TypeInfo{};
}
TypeInfo TypeInfo::typevar(std::string name)
{
    TypeInfo t{Kind::TypeVar};
    t._data = std::make_shared<TypeInfoData>();
    t._data->name = std::move(name);
    return t;
}
TypeInfo TypeInfo::never_() noexcept
{
    return TypeInfo{Kind::Never};
}
TypeInfo TypeInfo::nil() noexcept
{
    return TypeInfo{Kind::Nil};
}
TypeInfo TypeInfo::bool_() noexcept
{
    return TypeInfo{Kind::Bool};
}
TypeInfo TypeInfo::int_() noexcept
{
    return TypeInfo{Kind::Int};
}
TypeInfo TypeInfo::float_() noexcept
{
    return TypeInfo{Kind::Float};
}
TypeInfo TypeInfo::char_() noexcept
{
    return TypeInfo{Kind::Char};
}
TypeInfo TypeInfo::string_() noexcept
{
    return TypeInfo{Kind::String};
}
TypeInfo TypeInfo::path() noexcept
{
    return TypeInfo{Kind::Path};
}

// ── Payload allocator helper ──────────────────────────────────────────────────
static std::shared_ptr<TypeInfoData> alloc()
{
    return std::make_shared<TypeInfoData>();
}

TypeInfo TypeInfo::type_value(TypeInfo inner)
{
    TypeInfo t{Kind::Type};
    t._data = alloc();
    t._data->inner = std::move(inner);
    return t;
}

// ── Compound factories ────────────────────────────────────────────────────────
TypeInfo TypeInfo::optional(TypeInfo inner)
{
    TypeInfo t{Kind::Optional};
    t._data = alloc();
    t._data->inner = std::move(inner);
    return t;
}
TypeInfo TypeInfo::throwable(TypeInfo val, TypeInfo err)
{
    TypeInfo t{Kind::Throwable};
    t._data = alloc();
    t._data->left = std::move(val);
    t._data->right = std::move(err);
    return t;
}
TypeInfo TypeInfo::async_(TypeInfo inner)
{
    TypeInfo t{Kind::Async};
    t._data = alloc();
    t._data->inner = std::move(inner);
    return t;
}
TypeInfo TypeInfo::mut_(TypeInfo inner)
{
    TypeInfo t{Kind::Mut};
    t._data = alloc();
    t._data->inner = std::move(inner);
    return t;
}
TypeInfo TypeInfo::ref_(TypeInfo inner)
{
    TypeInfo t{Kind::Ref};
    t._data = alloc();
    t._data->inner = std::move(inner);
    return t;
}
TypeInfo TypeInfo::pack(TypeInfo elem)
{
    TypeInfo t{Kind::Pack};
    t._data = alloc();
    t._data->inner = std::move(elem);
    return t;
}
TypeInfo TypeInfo::owned_(TypeInfo inner)
{
    TypeInfo t{Kind::Owned};
    t._data = alloc();
    t._data->inner = std::move(inner);
    return t;
}
TypeInfo TypeInfo::shared_(TypeInfo inner)
{
    TypeInfo t{Kind::Shared};
    t._data = alloc();
    t._data->inner = std::move(inner);
    return t;
}
TypeInfo TypeInfo::weak_(TypeInfo inner)
{
    TypeInfo t{Kind::Weak};
    t._data = alloc();
    t._data->inner = std::move(inner);
    return t;
}
TypeInfo TypeInfo::union_(TypeInfo left, TypeInfo right)
{
    TypeInfo t{Kind::Union};
    t._data = alloc();
    t._data->left = std::move(left);
    t._data->right = std::move(right);
    return t;
}
TypeInfo TypeInfo::func(std::vector<TypeInfo> params, TypeInfo ret)
{
    TypeInfo t{Kind::Func};
    t._data = alloc();
    t._data->type_list = std::move(params);
    t._data->ret_ = std::move(ret);
    return t;
}
TypeInfo TypeInfo::named_tuple(std::vector<std::pair<std::string, TypeInfo>> fields)
{
    TypeInfo t{Kind::NamedTuple};
    t._data = alloc();
    t._data->fields = std::move(fields);
    return t;
}
TypeInfo TypeInfo::named_tuple(std::string nominal,
                               std::vector<std::pair<std::string, TypeInfo>> fields)
{
    TypeInfo t{Kind::NamedTuple};
    t._data = alloc();
    t._data->name = std::move(nominal);
    t._data->fields = std::move(fields);
    return t;
}
TypeInfo TypeInfo::positional(std::vector<TypeInfo> elems)
{
    TypeInfo t{Kind::Positional};
    t._data = alloc();
    t._data->type_list = std::move(elems);
    return t;
}
TypeInfo TypeInfo::dict(TypeInfo key, TypeInfo val)
{
    TypeInfo t{Kind::Dict};
    t._data = alloc();
    t._data->left = std::move(key);
    t._data->right = std::move(val);
    return t;
}
TypeInfo TypeInfo::named(std::string name)
{
    TypeInfo t{Kind::Named};
    t._data = alloc();
    t._data->name = std::move(name);
    return t;
}
TypeInfo TypeInfo::trait(std::string name)
{
    TypeInfo t{Kind::Trait};
    t._data = alloc();
    t._data->name = std::move(name);
    return t;
}
TypeInfo TypeInfo::any_(TypeInfo trait_pred)
{
    TypeInfo t{Kind::Any};
    t._data = alloc();
    t._data->inner = std::move(trait_pred);
    return t;
}
TypeInfo TypeInfo::some_(TypeInfo trait_pred)
{
    TypeInfo t{Kind::Some};
    t._data = alloc();
    t._data->inner = std::move(trait_pred);
    return t;
}
TypeInfo TypeInfo::trait_and(TypeInfo left, TypeInfo right)
{
    TypeInfo t{Kind::TraitAnd};
    t._data = alloc();
    t._data->left = std::move(left);
    t._data->right = std::move(right);
    return t;
}
TypeInfo TypeInfo::trait_or(TypeInfo left, TypeInfo right)
{
    TypeInfo t{Kind::TraitOr};
    t._data = alloc();
    t._data->left = std::move(left);
    t._data->right = std::move(right);
    return t;
}
TypeInfo TypeInfo::trait_not(TypeInfo inner)
{
    TypeInfo t{Kind::TraitNot};
    t._data = alloc();
    t._data->inner = std::move(inner);
    return t;
}

// ── Accessors ─────────────────────────────────────────────────────────────────
const TypeInfo& TypeInfo::inner() const
{
    return _data->inner;
}
const TypeInfo& TypeInfo::left() const
{
    return _data->left;
}
const TypeInfo& TypeInfo::right() const
{
    return _data->right;
}
const TypeInfo& TypeInfo::ret_type() const
{
    return _data->ret_;
}
const std::vector<TypeInfo>& TypeInfo::type_list() const
{
    return _data->type_list;
}
const std::string& TypeInfo::type_name() const
{
    return _data->name;
}
const std::vector<std::pair<std::string, TypeInfo>>& TypeInfo::fields() const
{
    return _data->fields;
}

// ── to_string ─────────────────────────────────────────────────────────────────
std::string TypeInfo::to_string() const
{
    using K = Kind;
    switch (_kind)
    {
        case K::Unknown:
            return "_";
        case K::TypeVar:
            return type_name();
        case K::Never:
            return "Never";
        case K::Nil:
            return "Nil";
        case K::Bool:
            return "Bool";
        case K::Int:
            return "Int";
        case K::Float:
            return "Float";
        case K::Char:
            return "Char";
        case K::String:
            return "String";
        case K::Path:
            return "Path";
        case K::Type:
            return "Type<" + inner().to_string() + ">";
        case K::Optional:
            return inner().to_string() + "?";
        case K::Throwable:
            return left().to_string() + "?" + right().to_string();
        case K::Async:
            return "async " + inner().to_string();
        case K::Mut:
            return "mut " + inner().to_string();
        case K::Ref:
            return "ref " + inner().to_string();
        case K::Pack:
            return "*" + inner().to_string();
        case K::Owned:
            return "owned " + inner().to_string();
        case K::Shared:
            return "shared " + inner().to_string();
        case K::Weak:
            return "weak " + inner().to_string();
        case K::Union:
            return left().to_string() + " | " + right().to_string();
        case K::Dict:
            return "[" + left().to_string() + " " + right().to_string() + "]";
        case K::Named:
            return type_name();
        case K::Trait:
            return type_name();
        case K::Any:
            return "any " + inner().to_string();
        case K::Some:
            return "some " + inner().to_string();
        case K::TraitAnd:
            return left().to_string() + " & " + right().to_string();
        case K::TraitOr:
            return left().to_string() + " | " + right().to_string();
        case K::TraitNot:
            return "~" + inner().to_string();
        case K::Func:
        {
            std::string s = "(";
            const auto& ps = type_list();
            for (std::size_t i = 0; i < ps.size(); ++i)
            {
                if (i) s += ", ";
                s += ps[i].to_string();
            }
            return s + ") -> " + ret_type().to_string();
        }
        case K::NamedTuple:
        {
            std::string s = "(";
            const auto& fs = fields();
            for (std::size_t i = 0; i < fs.size(); ++i)
            {
                if (i) s += ", ";
                s += fs[i].first + " " + fs[i].second.to_string();
            }
            return s + ")";
        }
        case K::Positional:
        {
            std::string s = "(";
            const auto& ps = type_list();
            for (std::size_t i = 0; i < ps.size(); ++i)
            {
                if (i) s += ", ";
                s += ps[i].to_string();
            }
            return s + ")";
        }
    }
    return "?";
}

// ── operator== ────────────────────────────────────────────────────────────────
bool TypeInfo::operator==(const TypeInfo& o) const noexcept
{
    if (_kind != o._kind) return false;
    if (!_data && !o._data) return true;
    if (!_data || !o._data) return false;
    using K = Kind;
    switch (_kind)
    {
        case K::TypeVar:
            return _data->name == o._data->name;
        case K::Optional:
        case K::Type:
        case K::Async:
        case K::Mut:
        case K::Ref:
        case K::Pack:
        case K::Owned:
        case K::Shared:
        case K::Weak:
            return _data->inner == o._data->inner;
        case K::Union:
        case K::Throwable:
        case K::Dict:
            return _data->left == o._data->left && _data->right == o._data->right;
        case K::Named:
            return _data->name == o._data->name;
        case K::Trait:
            return _data->name == o._data->name;
        case K::Any:
        case K::Some:
        case K::TraitNot:
            return _data->inner == o._data->inner;
        case K::TraitAnd:
            return _data->left == o._data->left && _data->right == o._data->right;
        case K::TraitOr:
            return _data->left == o._data->left && _data->right == o._data->right;
        case K::Func:
            return _data->type_list == o._data->type_list && _data->ret_ == o._data->ret_;
        case K::NamedTuple:
            return _data->fields == o._data->fields;
        case K::Positional:
            return _data->type_list == o._data->type_list;
        default:
            return true;
    }
}

} // namespace elysc
