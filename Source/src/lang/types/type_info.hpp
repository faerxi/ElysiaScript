#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace elysc
{

// Forward-declare the payload struct; fully defined in type_info.cpp (pimpl).
struct TypeInfoData;

/// Static type representation for the ElysiaScript gradual type system.
/// Uses shared_ptr<TypeInfoData> for the recursive payload — cheap to copy.
class TypeInfo
{
  public:
    enum class Kind : uint8_t
    {
        Unknown, ///< Unannotated / not yet inferred — compatible with everything
        TypeVar, ///< Generic type variable (forall T)
        Never,   ///< Bottom type
        Nil,     ///< The absence type
        Bool,
        Int,
        Float,
        Char,
        String,
        Path,       ///< Built-in primitive types
        Type,       ///< first-class type value — inner() is the represented type
        Optional,   ///< T?       — inner()
        Throwable,  ///< T?E      — left()=value, right()=error
        Async,      ///< async T  — inner()
        Mut,        ///< mut T    — inner()
        Ref,        ///< ref T    — inner()
        Pack,       ///< *T       — inner()
        Owned,      ///< owned T  — inner()
        Shared,     ///< shared T — inner()
        Weak,       ///< weak T   — inner()
        Union,      ///< T | U    — left(), right()
        Func,       ///< (P)->R   — type_list()=params, ret_type()
        NamedTuple, ///< (x T, y U) — fields()
        Positional, ///< T, U, V   — type_list()
        Dict,       ///< [K V]    — left()=key, right()=val
        Named,      ///< user-defined struct/type — type_name()
        Trait,      ///< trait predicate (bare trait name) — type_name()
        Any,        ///< any Trait — existential predicate — inner()=trait
        Some,       ///< some Trait — dynamic dispatch — inner()=trait
        TraitAnd,   ///< T & U    — left(), right() (trait conjunction)
        TraitOr,    ///< T | U    — left(), right() (trait disjunction)
        TraitNot,   ///< ~T       — inner() (trait complement)
    };

    // Constructors/destructor declared here, defined in .cpp where TypeInfoData is complete.
    TypeInfo() noexcept;
    ~TypeInfo();
    TypeInfo(const TypeInfo&);
    TypeInfo(TypeInfo&&) noexcept;
    TypeInfo& operator=(const TypeInfo&);
    TypeInfo& operator=(TypeInfo&&) noexcept;

    [[nodiscard]] Kind kind() const noexcept { return _kind; }

    [[nodiscard]] bool is_unknown() const noexcept { return _kind == Kind::Unknown; }
    [[nodiscard]] bool is_typevar() const noexcept { return _kind == Kind::TypeVar; }
    [[nodiscard]] bool is_never() const noexcept { return _kind == Kind::Never; }
    [[nodiscard]] bool is_nil() const noexcept { return _kind == Kind::Nil; }
    [[nodiscard]] bool is_optional() const noexcept { return _kind == Kind::Optional; }
    [[nodiscard]] bool is_union() const noexcept { return _kind == Kind::Union; }
    [[nodiscard]] bool is_throwable() const noexcept { return _kind == Kind::Throwable; }
    [[nodiscard]] bool is_mut() const noexcept { return _kind == Kind::Mut; }
    [[nodiscard]] bool is_ref() const noexcept { return _kind == Kind::Ref; }
    [[nodiscard]] bool is_named() const noexcept { return _kind == Kind::Named; }
    [[nodiscard]] bool is_trait() const noexcept { return _kind == Kind::Trait; }
    [[nodiscard]] bool is_any() const noexcept { return _kind == Kind::Any; }
    [[nodiscard]] bool is_some() const noexcept { return _kind == Kind::Some; }
    [[nodiscard]] bool is_trait_and() const noexcept { return _kind == Kind::TraitAnd; }
    [[nodiscard]] bool is_trait_or() const noexcept { return _kind == Kind::TraitOr; }
    [[nodiscard]] bool is_trait_not() const noexcept { return _kind == Kind::TraitNot; }
    /// True if this type is a predicate (trait) form usable only in annotation positions.
    [[nodiscard]] bool is_predicate() const noexcept
    {
        return _kind == Kind::Trait || _kind == Kind::Any || _kind == Kind::Some ||
               _kind == Kind::TraitAnd || _kind == Kind::TraitOr || _kind == Kind::TraitNot;
    }

    // ── Scalar factories ──────────────────────────────────────────────────────
    [[nodiscard]] static TypeInfo unknown() noexcept;
    [[nodiscard]] static TypeInfo typevar(std::string name);
    [[nodiscard]] static TypeInfo never_() noexcept;
    [[nodiscard]] static TypeInfo nil() noexcept;
    [[nodiscard]] static TypeInfo bool_() noexcept;
    [[nodiscard]] static TypeInfo int_() noexcept;
    [[nodiscard]] static TypeInfo float_() noexcept;
    [[nodiscard]] static TypeInfo char_() noexcept;
    [[nodiscard]] static TypeInfo string_() noexcept;
    [[nodiscard]] static TypeInfo path() noexcept;
    [[nodiscard]] static TypeInfo type_value(TypeInfo inner);

    // ── Compound factories ────────────────────────────────────────────────────
    [[nodiscard]] static TypeInfo optional(TypeInfo inner);
    [[nodiscard]] static TypeInfo throwable(TypeInfo val, TypeInfo err);
    [[nodiscard]] static TypeInfo async_(TypeInfo inner);
    [[nodiscard]] static TypeInfo mut_(TypeInfo inner);
    [[nodiscard]] static TypeInfo ref_(TypeInfo inner);
    [[nodiscard]] static TypeInfo pack(TypeInfo elem);
    [[nodiscard]] static TypeInfo owned_(TypeInfo inner);
    [[nodiscard]] static TypeInfo shared_(TypeInfo inner);
    [[nodiscard]] static TypeInfo weak_(TypeInfo inner);
    [[nodiscard]] static TypeInfo union_(TypeInfo left, TypeInfo right);
    [[nodiscard]] static TypeInfo func(std::vector<TypeInfo> params, TypeInfo ret);
    [[nodiscard]] static TypeInfo named_tuple(std::vector<std::pair<std::string, TypeInfo>> fields);
    [[nodiscard]] static TypeInfo named_tuple(std::string nominal,
                                              std::vector<std::pair<std::string, TypeInfo>> fields);
    [[nodiscard]] static TypeInfo positional(std::vector<TypeInfo> elems);
    [[nodiscard]] static TypeInfo dict(TypeInfo key, TypeInfo val);
    [[nodiscard]] static TypeInfo named(std::string name);
    [[nodiscard]] static TypeInfo trait(std::string name);
    [[nodiscard]] static TypeInfo any_(TypeInfo trait_pred);
    [[nodiscard]] static TypeInfo some_(TypeInfo trait_pred);
    [[nodiscard]] static TypeInfo trait_and(TypeInfo left, TypeInfo right);
    [[nodiscard]] static TypeInfo trait_or(TypeInfo left, TypeInfo right);
    [[nodiscard]] static TypeInfo trait_not(TypeInfo inner);

    // ── Accessors — only call when kind() is appropriate ─────────────────────
    [[nodiscard]] const TypeInfo& inner() const;    ///< Optional, Async, Mut, Pack, *
    [[nodiscard]] const TypeInfo& left() const;     ///< Union lhs, Throwable val, Dict key
    [[nodiscard]] const TypeInfo& right() const;    ///< Union rhs, Throwable err, Dict val
    [[nodiscard]] const TypeInfo& ret_type() const; ///< Func return type
    [[nodiscard]] const std::vector<TypeInfo>& type_list() const; ///< Func params / Positional
    [[nodiscard]] const std::string& type_name() const;           ///< Named type name
    [[nodiscard]] const std::vector<std::pair<std::string, TypeInfo>>& fields() const;

    [[nodiscard]] std::string to_string() const;

    bool operator==(const TypeInfo& o) const noexcept;
    bool operator!=(const TypeInfo& o) const noexcept { return !(*this == o); }

  private:
    explicit TypeInfo(Kind k) noexcept : _kind(k) {}

    Kind _kind{Kind::Unknown};
    std::shared_ptr<TypeInfoData> _data; ///< null for scalar kinds
};

} // namespace elysc
