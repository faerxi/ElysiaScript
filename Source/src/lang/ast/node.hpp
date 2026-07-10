#pragma once

#include "diag/span.hpp"
#include "lang/lexer/token.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// ─────────────────────────────────────────────────────────────────────────────
//  Forward declarations — all node struct types contain NodePtr, which
//  is unique_ptr<Node>.  Node itself is defined at the bottom of this file.
// ─────────────────────────────────────────────────────────────────────────────
namespace elysc::ast
{

struct Node;
using NodePtr = std::unique_ptr<Node>;
using NodeList = std::vector<NodePtr>;

// ── Shared sub-structures ────────────────────────────────────────────────────
/// One segment of a string literal (plain text or interpolated expression).
struct StringSegment
{
    std::string text;          ///< Plain UTF-8 text (when !is_interp).
    NodePtr expr;              ///< Interpolated expression (when is_interp).
    std::string closure_param; ///< Param name in "{x -> body}" form (may be empty).
    bool is_interp{};
};

/// One function / closure parameter.
struct Param
{
    std::string name;    ///< Empty for positional params.
    NodePtr type_annot;  ///< May be nullptr.
    NodePtr default_val; ///< May be nullptr.
    bool is_ref{};       ///< For ref params.
};

/// One struct field declaration.
struct StructField
{
    std::string name;
    NodePtr type_annot;
};

/// One named generic type parameter (e.g. `<forall T>` or `<any Comparable T>`).
struct TypeParam
{
    std::string name;
    NodePtr constraint; ///< nullptr for unconstrained forall.
    bool is_any{false}; ///< true = constrained (`any`), false = forall.
};

/// One argument at a call site.
struct Arg
{
    std::string name; ///< Empty for positional argument.
    NodePtr value;
    bool is_ref{false};
};

/// One arm of a `case` closure / `match`.
struct CaseArm
{
    NodePtr body;   ///< The pattern (WildcardPat, BindPat, TypePat, …)
    NodePtr guard;  ///< `where expr` guard — may be nullptr.
    NodePtr result; ///< Body expression.
};

/// One arm of a `catch` expression.
struct CatchArm
{
    NodePtr type_pat;    ///< Type to catch — nullptr means catch-all.
    std::string binding; ///< Optional binding name for the error value.
    NodePtr body;
};

// ── Type expression nodes ────────────────────────────────────────────────────
struct NamedTypeExpr
{
    std::string name;
    std::vector<NodePtr> args;
};
struct OptTypeExpr
{
    NodePtr inner;
}; // T?
struct ThrowTypeExpr
{
    NodePtr value_type;
    NodePtr error_type;
}; // T?E
struct AsyncTypeExpr
{
    NodePtr inner;
}; // async T
struct MutTypeExpr
{
    NodePtr inner;
}; // mut T
struct RefTypeExpr
{
    NodePtr inner;
}; // ref T
struct PackTypeExpr
{
    NodePtr inner;
}; // *T
struct OwnedTypeExpr
{
    NodePtr inner;
}; // owned T
struct SharedTypeExpr
{
    NodePtr inner;
}; // shared T
struct WeakTypeExpr
{
    NodePtr inner;
}; // weak T
struct UnionTypeExpr
{
    NodePtr left;
    NodePtr right;
}; // T | U
struct FuncTypeExpr
{
    std::vector<NodePtr> params;
    NodePtr ret;
}; // (...) -> R
struct DictTypeExpr
{
    NodePtr key;
    NodePtr val;
}; // [K V]
struct InferTypeExpr
{
}; // _
struct NamedTupleTypeExpr
{
    std::vector<StructField> fields;
}; // (.x T, .y U)
struct PositionalTypeExpr
{
    std::vector<NodePtr> elements;
}; // (T, U)
struct TraitAndExpr
{
    NodePtr left;
    NodePtr right;
}; // T & U
struct TraitNotExpr
{
    NodePtr inner;
}; // ~T
struct AnyTypeExpr
{
    NodePtr trait;
}; // any Trait (static type constraint)
struct SomeTypeExpr
{
    NodePtr trait;
}; // some Trait (dynamic type erasure)
struct GenericTypeParams
{
    std::vector<TypeParam> params;
    NodePtr where_clause;
}; // forall T, any Trait U, where expr

// ── Pattern nodes ─────────────────────────────────────────────────────────────
struct WildcardPat
{
};
struct BindPat
{
    std::string name;
};
struct ValuePat
{
    NodePtr expr;
}; // =expr
/// Type pattern: `:T`, strict `TypeName binding`, or nested `pattern : T`.
struct TypePat
{
    NodePtr pattern;
    NodePtr type_expr;
    bool strict{false};
    std::string binding;
};
struct NestedPat
{
    NodePtr base;
    NodePtr nested;
}; // P%Q: match both against same value
struct NamedTuplePat
{
    struct Field
    {
        std::string name;
        NodePtr value_pat; /* nullptr = just bind */
    };
    std::vector<Field> fields;
};
struct ListPat
{
    struct Elem
    {
        NodePtr pat;
        bool is_pack{false};
    };
    std::vector<Elem> elements;
};

// ── Expression / declaration nodes ──────────────────────────────────────────
struct IntLit
{
    int64_t value;
};
struct FloatLit
{
    double value;
};
struct BoolLit
{
    bool value;
};
struct NilLit
{
};
struct EmptyLit
{
};
struct PathLit
{
    std::string value;
};
struct EnvVar
{
    std::string name;
};
struct Ident
{
    std::string name;
    bool escaped{false}; ///< Backtick-escaped at parse site; used by quote hygiene.
};

/// String literal with interpolation segments already parsed.
struct StringLit
{
    std::vector<StringSegment> segments;
    [[nodiscard]] bool has_interp() const noexcept
    {
        for (const auto& s : segments)
        {
            if (s.is_interp)
            {
                return true;
            }
        }
        return false;
    }
};

struct BinExpr
{
    NodePtr left;
    std::string op;
    NodePtr right;
};
struct UnExpr
{
    std::string op;
    NodePtr operand;
};
struct AssignExpr
{
    NodePtr target;
    NodePtr value;
};

/// Block: sequence of stmts; last expr is the block value.
struct Block
{
    NodeList stmts;
};

struct IfExpr
{
    NodePtr cond;
    NodePtr then_;
    NodePtr else_;
};
struct GuardExpr
{
    NodePtr cond;
    NodePtr else_;
};
struct GuardLetExpr
{
    std::string name;
    NodePtr type_annot;
    NodePtr value;
    NodePtr else_;
};
struct LazyExpr
{
    NodePtr body;
};
struct ReturnExpr
{
    NodePtr value;
}; // return expr (may be nullptr)
struct ThrowExpr
{
    NodePtr type_;
    NodePtr value;
};
struct RefExpr
{
    NodePtr target;
};

struct LetModifier
{
    bool is_static{false};
    bool is_macro{false};
    bool is_intrinsic{false};
    bool is_export{false};
    bool is_internal{false};
};

/// `let` / `static let` / `intrinsic let` declaration.
struct LetDecl
{
    std::string name;
    NodePtr pattern;
    NodePtr type_annot;
    NodePtr value;
    LetModifier modifier;
    bool is_mut{false};
    bool name_escaped{false}; ///< Backtick-escaped binding name; used by quote hygiene.
};

/// `macro name = expr` declaration.
struct MacroDecl
{
    std::string name;
    NodePtr value;
    LetModifier modifier;
};

/// `use Name = TypeExpr` — non-strict alias expanded in type/expression contexts.
struct UseDecl
{
    std::string name;
    std::vector<Param> params;
    NodePtr replacement;
    LetModifier modifier;
    bool is_expression{false};
};

/// `func (params) -> ReturnType { body }` expression.
struct FuncExpr
{
    NodePtr type_params; ///< GenericTypeParams — may be nullptr.
    std::vector<Param> params;
    NodePtr return_type; ///< May be nullptr.
    NodePtr body;
    bool is_named_params{false};
};

/// `struct (fields)` expression.
struct StructExpr
{
    NodePtr type_params;
    std::vector<StructField> fields;
};

struct EnumCase
{
    std::string name;
    std::vector<StructField> fields;
};

struct EnumExpr
{
    std::vector<EnumCase> cases;
};

/// `{ params -> body }` closure expression.
struct ClosureExpr
{
    std::vector<std::string> params; ///< Empty for `$0`/`$1` style.
    NodePtr body;
};

/// `{ case P -> body; ... }` case closure.
struct CaseClosure
{
    std::vector<CaseArm> arms;
};

/// `match expr { case P -> body; ... }`.
struct MatchExpr
{
    NodePtr subject;
    std::vector<CaseArm> arms;
};

/// Function / method call: `callee(args)`.
struct CallExpr
{
    NodePtr callee;
    std::vector<Arg> args;
};

/// Field access: `obj.field`.
struct FieldAccess
{
    NodePtr object;
    std::string field;
    bool optional{false};
};

/// Pipe: `left |> right` (right may contain `_` placeholder).
struct PipeExpr
{
    NodePtr left;
    NodePtr right;
};

/// Null coalescing: `opt ?? fallback`.
struct NullCoalExpr
{
    NodePtr opt;
    NodePtr fallback;
};

/// `is` type test: `expr is T`.
struct IsExpr
{
    NodePtr expr;
    NodePtr type_expr;
};

/// `try`, `try?`, `try!`.
enum class TryKind : uint8_t
{
    Plain,
    Optional,
    Force
};
struct TryExpr
{
    NodePtr expr;
    TryKind kind{TryKind::Plain};
};

/// `expr catch { handler }` / `expr catch TypeName e { ... }`.
struct CatchExpr
{
    NodePtr expr;
    std::vector<CatchArm> arms;
};

/// `await expr`.
struct AwaitExpr
{
    NodePtr expr;
};

/// `*(expr)` — pack broadcast or struct normalise.
struct PackBroadcast
{
    NodePtr expr;
};

/// `1..10` / `1...10` / `1..`.
struct RangeExpr
{
    NodePtr start; ///< May be nullptr for open start.
    NodePtr end;   ///< May be nullptr for infinite end.
    bool inclusive{false};
};

/// Positional list / named tuple literal: `1, 2, 3` or `(.x 1, .y 2)`.
struct TupleLit
{
    struct Elem
    {
        std::string name;
        NodePtr value;
    };
    std::vector<Elem> elements;
    [[nodiscard]] bool is_named() const noexcept
    {
        return !elements.empty() && !elements.front().name.empty();
    }
};

/// Dictionary literal: `["a" 1, "b" 2]`.
struct DictLit
{
    struct Entry
    {
        NodePtr key;
        NodePtr value;
    };
    std::vector<Entry> entries;
};

/// Closure arg shorthand: `$0`, `$1`, `$`.
struct ClosureArgRef
{
    int64_t index{0};
    bool is_all{false};
};
/// `$(expr)` — dynamic closure arg.
struct ClosureArgDynamic
{
    NodePtr index_expr;
};

/// `@decorator(args) decl`.
struct Decorated
{
    /// Dotted macro path, e.g. `command` or `CLI.command`.
    std::string decorator;
    std::vector<NodePtr> args;
    NodePtr decl;
};
/// `Name[[args, content]]` scoped annotation.
struct ScopedAnnot
{
    std::string name;
    std::vector<NodePtr> args;
    NodePtr inner;
};

/// One captured token inside a parser DSL block.
struct DslToken
{
    TokenKind kind;
    std::string text;
    SourceSpan span;
};

enum class DslBlockContext : uint8_t
{
    Expression,
    Type,
    Pattern,
    Declaration,
};

[[nodiscard]] inline const char* dsl_block_context_name(DslBlockContext context) noexcept
{
    switch (context)
    {
        case DslBlockContext::Expression:
            return "expression";
        case DslBlockContext::Type:
            return "type";
        case DslBlockContext::Pattern:
            return "pattern";
        case DslBlockContext::Declaration:
            return "declaration";
    }
    return "unknown";
}

/// `#Name {: tokens :}` — captured parser DSL block before expansion.
struct DslBlock
{
    /// Dotted macro path, e.g. `query` or `Queries.query`.
    std::string plugin;
    DslBlockContext context{DslBlockContext::Expression};
    std::vector<DslToken> tokens;
};

/// `quote { ... }` — static AST construction form.
struct QuoteExpr
{
    NodePtr body;
};

/// `splice(node)` — inject an AST node while constructing a quote.
struct SpliceExpr
{
    NodePtr node;
};

/// `emit(node)` — legacy expression form for macro expansion context.
struct EmitExpr
{
    NodePtr node;
};

/// `emit`, `emit ast`, or `emit quote { ... }` inside macro execution.
struct EmitDecl
{
    NodePtr node; ///< nullptr means emit the current macro subject unchanged.
};

/// `extend TypeExpr { methods... }`.
struct ExtendDecl
{
    NodePtr type_params;
    NodePtr target_type;
    NodePtr constraint; ///< `<any Queryable C>` style — may be nullptr.
    NodeList members;   ///< LetDecl (methods/properties) inside.
};

/// `trait <forall T> Name { methods... }`.
struct TraitDecl
{
    std::string name;
    NodePtr type_params;
    NodeList members;
};

/// `associated Name = ConcreteTypeExpr` — a trait's associated type member.
struct AssociatedTypeDecl
{
    std::string name;
    NodePtr type; ///< concrete type expression bound to the name
};

/// `trait Name = TraitExpr` — a named trait combination (Docs/LANGUAGE_TYPE.md §6.4).
/// Unlike structs/functions, traits are not first-class values, so combinations
/// are named with `trait` (akin to a C++ namespace alias), not `let`.
struct TraitAliasDecl
{
    std::string name;
    NodePtr type; ///< trait predicate expression bound to the name
};

/// `module Path.Name`.
struct ModuleDecl
{
    std::string path;
};

/// `import Path` / `import Path as Alias` / `import Path.*`.
struct ImportDecl
{
    std::string path;
    std::string symbol; ///< Empty = whole module.
    std::string alias;  ///< Empty = no alias.
    bool is_wildcard{false};
};

/// `export let ...` — wraps the inner declaration.
struct ExportDecl
{
    NodePtr inner;
};

// ── The unified NodeData variant ──────────────────────────────────────────────
using NodeData = std::variant<
    // Literals
    IntLit, FloatLit, BoolLit, NilLit, EmptyLit, PathLit, EnvVar, StringLit, Ident,
    // Arithmetic / logic
    BinExpr, UnExpr, AssignExpr,
    // Control flow / blocks
    Block, IfExpr, GuardExpr, GuardLetExpr, LazyExpr, ReturnExpr, ThrowExpr, RefExpr,
    // Declarations
    LetDecl, MacroDecl, UseDecl, FuncExpr, StructExpr, EnumExpr, ExtendDecl, TraitDecl, AssociatedTypeDecl,
    TraitAliasDecl, ModuleDecl, ImportDecl, ExportDecl,
    // Closures & matching
    ClosureExpr, CaseClosure, MatchExpr,
    // Calls & access
    CallExpr, FieldAccess, PipeExpr,
    // Error handling
    TryExpr, CatchExpr, AwaitExpr,
    // Optional / null
    NullCoalExpr, IsExpr,
    // Collections
    TupleLit, DictLit, RangeExpr, PackBroadcast,
    // Closure arg shorthands
    ClosureArgRef, ClosureArgDynamic,
    // Meta
    Decorated, ScopedAnnot, DslBlock, QuoteExpr, SpliceExpr, EmitExpr, EmitDecl,
    // Type expressions (embedded in the unified tree)
    NamedTypeExpr, OptTypeExpr, ThrowTypeExpr, AsyncTypeExpr, MutTypeExpr, RefTypeExpr,
    PackTypeExpr, OwnedTypeExpr, SharedTypeExpr, WeakTypeExpr, UnionTypeExpr, FuncTypeExpr,
    DictTypeExpr, InferTypeExpr, NamedTupleTypeExpr, PositionalTypeExpr, TraitAndExpr, TraitNotExpr,
    AnyTypeExpr, SomeTypeExpr, GenericTypeParams,
    // Pattern nodes (embedded in the unified tree)
    WildcardPat, BindPat, ValuePat, TypePat, NestedPat, NamedTuplePat, ListPat>;

// ── Node ─────────────────────────────────────────────────────────────────────
struct Node
{
    SourceSpan span;
    NodeData data;

    template <typename T> [[nodiscard]] bool is() const noexcept
    {
        return std::holds_alternative<T>(data);
    }

    template <typename T> [[nodiscard]] T& get() { return std::get<T>(data); }

    template <typename T> [[nodiscard]] const T& get() const { return std::get<T>(data); }

    template <typename T> [[nodiscard]] T* get_if() noexcept { return std::get_if<T>(&data); }

    template <typename T> [[nodiscard]] const T* get_if() const noexcept
    {
        return std::get_if<T>(&data);
    }

    // Destructor defined in node.cpp to allow incomplete NodePtr in
    // variant member types above.
    Node(SourceSpan s, NodeData d) noexcept : span(std::move(s)), data(std::move(d)) {}
    ~Node();
    Node(Node&&) noexcept = default;
    Node& operator=(Node&&) noexcept = default;
};

// ── Factory helpers ──────────────────────────────────────────────────────────
template <typename T> [[nodiscard]] NodePtr make_node(SourceSpan span, T data)
{
    return std::make_unique<Node>(std::move(span), std::move(data));
}

[[nodiscard]] NodePtr clone_node(const Node* node);
[[nodiscard]] NodePtr clone_node(const NodePtr& node);

} // namespace elysc::ast
