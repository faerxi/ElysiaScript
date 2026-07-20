#pragma once

#include "diag/diagnostic.hpp"
#include "lang/ast/node.hpp"
#include "lang/types/type_info.hpp"
#include "runtime/execution_limits.hpp"

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace elysc
{

class ModuleRegistry;
class ModuleLoader;
class IntrinsicRegistry;

// ── Scoped type environment ───────────────────────────────────────────────────
class TypeEnv : public std::enable_shared_from_this<TypeEnv>
{
  public:
    enum class RefLifetimeRank
    {
        None,
        Caller,
        Local,
    };

    static std::shared_ptr<TypeEnv> make_root();
    static std::shared_ptr<TypeEnv> make_child(std::shared_ptr<TypeEnv> parent);

    void define(std::string name, TypeInfo ty, bool is_mut = false, bool is_ref = false,
                bool contains_ref = false, RefLifetimeRank ref_rank = RefLifetimeRank::None,
                bool is_type_entity = false);
    [[nodiscard]] std::optional<TypeInfo> lookup(const std::string& name) const;
    [[nodiscard]] bool is_mut_binding(const std::string& name) const;
    [[nodiscard]] bool is_ref_binding(const std::string& name) const;
    [[nodiscard]] RefLifetimeRank ref_lifetime_rank(const std::string& name) const;
    [[nodiscard]] bool binding_contains_ref(const std::string& name) const;
    [[nodiscard]] bool is_type_binding(const std::string& name) const;
    [[nodiscard]] bool contains_local(const std::string& name) const;

    [[nodiscard]] std::shared_ptr<TypeEnv> parent() const { return _parent; }

  private:
    TypeEnv() = default;
    struct Slot
    {
        TypeInfo type;
        bool is_mut{false};
        bool is_ref{false};
        bool contains_ref{false};
        RefLifetimeRank ref_rank{RefLifetimeRank::None};
        bool is_type_entity{false};
    };
    std::map<std::string, Slot, std::less<>> _bindings;
    std::shared_ptr<TypeEnv> _parent;
};

// ── Type checker ─────────────────────────────────────────────────────────────
/// Single-pass gradual type checker.  Walks the AST, infers types, and emits
/// DiagSeverity::Error for definite type mismatches.
///
/// Gradual typing rule: `Unknown` is compatible with everything, so
/// unannotated code never triggers false-positive errors.
class TypeChecker
{
  public:
    explicit TypeChecker(DiagnosticEngine& diag,
                         SharedExecutionLimits limits = default_execution_limits());

    void set_module_registry(ModuleRegistry* reg);
    void set_module_loader(ModuleLoader* loader) noexcept { _module_loader = loader; }

    /// Walk `program` and check types.  Returns true if no type errors.
    [[nodiscard]] bool check(const ast::NodePtr& program);
    [[nodiscard]] bool check_expanded(const ast::NodePtr& program);

    /// Infer the type of a single expression (used by tests).
    [[nodiscard]] TypeInfo infer_expr(const ast::NodePtr& node);

    [[nodiscard]] std::shared_ptr<TypeEnv> global_env() const { return _global; }
    [[nodiscard]] std::shared_ptr<TypeEnv> checked_env() const { return _checked_env; }

  private:
    void install_intrinsic_prelude(const IntrinsicRegistry& intrinsics);

    // ── Generic struct instantiation / type aliases (Docs/LANGUAGE_TYPE.md §9) ────
    /// A registered generic struct definition: `let Pair = struct <forall T, forall U> (...)`.
    struct GenericStructDef
    {
        struct Field
        {
            std::string name;
            ast::NodePtr type_annot;
        };

        std::vector<std::string> param_names;
        std::vector<Field> fields;
        std::weak_ptr<TypeEnv> scope;
    };

    struct CallableParamInfo
    {
        std::string name;
        bool is_ref{false};
        bool is_ref_mut{false};
        bool has_default{false};
    };

    // ── Core inference ────────────────────────────────────────────────────────
    TypeInfo infer(const ast::Node& node, TypeEnv& env);

    // ── Declaration helpers ───────────────────────────────────────────────────
    void check_let_decl(const ast::LetDecl&, TypeEnv& env);
    void check_assign(const ast::AssignExpr&, TypeEnv& env);

    struct EntityDefinitions
    {
        explicit EntityDefinitions(TypeChecker& checker) : _checker(checker) {}

        void define_type(TypeEnv& env, std::string name, TypeInfo ty, bool is_mut = false);
        void define_value(TypeEnv& env, std::string name, TypeInfo ty, bool is_mut = false,
                          bool contains_ref = false, bool is_ref = false,
                          TypeEnv::RefLifetimeRank ref_rank = TypeEnv::RefLifetimeRank::None);
        void define_trait(std::string name);
        void define_trait_alias(std::string name, TypeInfo predicate);
        void define_trait_impl(std::string type_name, std::string trait_name);
        void define_trait_method(std::string trait_name, std::string method_name,
                                 TypeInfo signature);
        void define_trait_extension_method(std::string trait_name, std::string method_name,
                                           TypeInfo signature);
        void define_method(std::string type_name, std::string method_name, TypeInfo signature);
        void define_generic_struct(std::string name, GenericStructDef def);
        void define_callable_param_info(std::string name, std::vector<CallableParamInfo> params);
        void define_callable_return_contains_ref(std::string name, bool contains_ref);
        void derive_trait_impls_from_methods(const std::string& type_name);
        [[nodiscard]] TypeInfo resolve_named_type(const std::string& name,
                                                  const TypeEnv* env) const;

      private:
        TypeChecker& _checker;
    };

    // ── Expression helpers ────────────────────────────────────────────────────
    TypeInfo infer_block(const ast::Block&, TypeEnv& env);
    TypeInfo infer_binop(const ast::BinExpr&, TypeEnv& env);
    TypeInfo infer_call(const ast::CallExpr&, TypeEnv& env);
    TypeInfo infer_if(const ast::IfExpr&, TypeEnv& env);
    TypeInfo infer_func(const ast::FuncExpr&, TypeEnv& env);
    TypeInfo signature_from_func(const ast::FuncExpr&, TypeEnv& env);
    TypeInfo infer_tuple(const ast::TupleLit&, TypeEnv& env);
    TypeInfo infer_match(const ast::MatchExpr&, TypeEnv& env);
    [[nodiscard]] bool func_return_contains_ref(const ast::FuncExpr& func, TypeEnv& env) const;
    [[nodiscard]] bool is_ref_argument_lvalue(const ast::Node* node, const TypeEnv& env,
                                              bool require_mut) const;
    [[nodiscard]] bool ref_arg_is_caller_origin(const ast::Node* node, const TypeEnv& env) const;
    [[nodiscard]] bool call_ref_args_are_caller_origin(const ast::CallExpr& call,
                                                       const TypeEnv& env) const;
    [[nodiscard]] bool ref_escape_allowed_in_return(const ast::Node* node, const TypeEnv& env,
                                                    const TypeInfo& expected) const;
    [[nodiscard]] bool ref_escape_allowed_in_return(
        const ast::Node* node, const TypeEnv& env, const TypeInfo& expected,
        const std::unordered_map<std::string, const ast::Node*>& local_aliases) const;
    void collect_pattern_aliases(const ast::Node* pat, const ast::Node* value,
                                 std::unordered_map<std::string, const ast::Node*>& out) const;
    void check_pattern(const ast::Node* pat, TypeEnv& env, const TypeInfo* matched_type = nullptr);
    void define_pattern_ref_bindings(const ast::Node* pat, const ast::Node* value, TypeEnv& env);
    void collect_pattern_ref_bindings(const ast::Node* pat, const ast::Node* value,
                                      const TypeEnv& env,
                                      std::unordered_map<std::string, bool>& out) const;
    [[nodiscard]] bool expr_captures_ref(const ast::Node* node, const TypeEnv& env,
                                         std::set<std::string> shadowed = {}) const;
    [[nodiscard]] bool expr_contains_ref_value(const ast::Node* node, const TypeEnv& env) const;
    [[nodiscard]] bool
    expr_contains_ref_value(const ast::Node* node, const TypeEnv& env,
                            const std::unordered_map<std::string, bool>& local_contains_ref) const;
    [[nodiscard]] TypeInfo return_type_for_expected_ref(const ast::Node* node, const TypeEnv& env,
                                                        const TypeInfo& inferred,
                                                        const TypeInfo& expected) const;
    [[nodiscard]] TypeInfo
    return_type_for_expected_ref(const ast::Node* node, const TypeEnv& env,
                                 const TypeInfo& inferred, const TypeInfo& expected,
                                 const std::set<std::string>& shadowed) const;

    // ── Type node conversion ──────────────────────────────────────────────────
    [[nodiscard]] TypeInfo from_type_node(const ast::Node* node,
                                          const TypeEnv* env = nullptr) const;
    [[nodiscard]] std::string type_expr_key(const ast::Node* node) const;
    [[nodiscard]] bool contains_infer_hole(const ast::Node* node) const;
    [[nodiscard]] const GenericStructDef* lookup_generic_struct(const std::string& name,
                                                                const TypeEnv& env) const;
    [[nodiscard]] TypeInfo resolve_type_annotation(const ast::Node* node, const TypeInfo& actual,
                                                   TypeEnv& env, SourceSpan span,
                                                   bool allow_fresh_holes = false);
    [[nodiscard]] TypeInfo infer_generic_arg_from_actual(const GenericStructDef& def,
                                                         const std::string& param_name,
                                                         const TypeInfo& actual,
                                                         TypeEnv& env) const;

    // ── Generic function instantiation helpers ───────────────────────────────
    [[nodiscard]] TypeInfo fresh_type_var();
    [[nodiscard]] TypeInfo
    substitute_typevars(const TypeInfo& t,
                        const std::unordered_map<std::string, TypeInfo>& binds) const;
    void bind_typevars(const TypeInfo& pattern, const TypeInfo& actual,
                       std::unordered_map<std::string, TypeInfo>& binds) const;

    // ── Trait support ────────────────────────────────────────────────────────
    [[nodiscard]] bool type_implements_trait(const TypeInfo& ty, const std::string& trait) const;
    [[nodiscard]] static std::string trait_constraint_name(const TypeInfo& t);
    /// True if `name` denotes a trait (built-in or user-declared).
    [[nodiscard]] bool is_known_trait(std::string const& name) const;
    /// True if concrete `from` satisfies a predicate type (Trait/Any/Some/&/~).
    [[nodiscard]] bool satisfies_predicate(const TypeInfo& from, const TypeInfo& pred) const;

    // ── Concrete vs predicate position validation (Docs/LANGUAGE_TYPE.md §1/§12) ───
    /// Validate a type-annotation AST sub-tree.  `storage` = true for storage
    /// positions (struct/tuple fields, dict K/V) where predicate types, bare
    /// `some`, trait combinators and `_` are forbidden.  `outermost` tracks the
    /// outermost qualifier slot (Docs/LANGUAGE_TYPE.md §4.4: `async` must be outermost).
    void check_type_positions(const ast::Node* node, bool storage, bool outermost = true,
                              bool allow_infer_hole = false);

    // ── Generic struct instantiation / type aliases (Docs/LANGUAGE_TYPE.md §9) ────
    /// Instantiate a generic struct with concrete type args, yielding a named
    /// tuple of substituted field types.  Returns nullopt on arity mismatch.
    [[nodiscard]] std::optional<TypeInfo>
    instantiate_generic_struct(const GenericStructDef& def, const std::vector<TypeInfo>& args,
                               const TypeEnv& env) const;

    // ── where-clause constraint solving (Docs/LANGUAGE_TYPE.md §8.4) ─────────────
    struct TraitAtom
    {
        std::string trait;
        bool negated{false};
    };
    /// A `where` relation between two type parameters: `T = U` / `T != U`.
    struct TypeVarRelation
    {
        std::string a;
        std::string b;
        bool must_be_equal;
    };
    /// A single leaf of a `where` boolean: either a trait test `T is Trait`
    /// (`tv`/`trait`/`negated`) or a relation `T = U` / `T != U`
    /// (`a`/`b`/`must_be_equal`).  `is_relation` selects which form is active.
    struct WhereLiteral
    {
        bool is_relation{false};
        // Trait-test form.
        std::string tv;
        std::string trait;
        bool negated{false};
        // Relation form.
        std::string a;
        std::string b;
        bool must_be_equal{false};
    };
    /// A `where` sub-expression containing `or`, normalized to disjunctive
    /// normal form: a disjunction of branches, each branch a conjunction of
    /// literals.  The constraint holds iff at least one branch fully holds.
    struct WhereDisjunction
    {
        std::vector<std::vector<WhereLiteral>> branches;
    };
    /// Tri-state result of evaluating a single `where` literal against a set of
    /// resolved type-variable bindings.
    enum class LitState
    {
        Hold,
        Fail,
        Unknown
    };
    /// Flatten a `where` boolean expression into per-parameter trait atoms,
    /// rewriting parameter names to their fresh type-variable names.  Pure
    /// `and`/`is`/`=` content lands in the flat atom/relation lists; any `or`
    /// sub-expression is normalized to DNF and stored as a disjunction.
    void collect_where_atoms(const ast::Node* expr,
                             const std::unordered_map<std::string, std::string>& param_to_tv,
                             bool negated);
    /// Convert a `where` sub-expression to DNF (a list of conjunctive branches),
    /// applying De Morgan when `negated`.
    [[nodiscard]] std::vector<std::vector<WhereLiteral>>
    where_to_dnf(const ast::Node* expr,
                 const std::unordered_map<std::string, std::string>& param_to_tv,
                 bool negated) const;
    /// Evaluate one `where` literal against resolved bindings (tri-state).
    [[nodiscard]] LitState
    eval_where_literal(const WhereLiteral& lit,
                       const std::unordered_map<std::string, TypeInfo>& binds) const;

    // ── Assignability — gradual typing rules ─────────────────────────────────
    /// True if a value of type `from` can be used where `to` is expected.
    [[nodiscard]] bool is_assignable(const TypeInfo& from, const TypeInfo& to) const;
    /// True if `ty` is contained in the union (flat union membership).
    [[nodiscard]] bool union_contains(const TypeInfo& union_ty, const TypeInfo& ty) const;

    DiagnosticEngine& _diag;
    SharedExecutionLimits _limits;
    std::size_t _recursion_depth{0};
    bool _recursion_limit_reported{false};
    std::shared_ptr<TypeEnv> _global;
    std::shared_ptr<TypeEnv> _checked_env;
    ModuleRegistry* _module_reg{nullptr};
    ModuleLoader* _module_loader{nullptr};
    TypeInfo _current_return; ///< Return type of enclosing function
    TypeInfo _pending_error;  ///< Errors propagated by plain `try`
    bool _in_function{false}; ///< True while checking a function body
    bool _in_intrinsic_annotation{false};
    bool _in_pack_broadcast{false};
    bool _pack_broadcast_used_pack{false};
    uint64_t _typevar_counter{0};
    std::set<std::string> _declared_traits;
    std::set<std::string> _user_declared_traits;
    /// Named trait combinations: `trait Name = TraitExpr` (Docs/LANGUAGE_TYPE.md §6.4).
    std::unordered_map<std::string, TypeInfo> _trait_aliases;
    std::unordered_map<std::string, std::vector<TraitAtom>> _typevar_constraints;
    /// Combined predicate constraints (`<any (A & B) T>`, `<any Alias T>`) that
    /// cannot be reduced to a single trait name — enforced at call sites via
    /// satisfies_predicate (Docs/LANGUAGE_TYPE.md §6.4 / §8.1).
    std::unordered_map<std::string, std::vector<TypeInfo>> _typevar_predicates;
    std::vector<TypeVarRelation> _typevar_relations;
    std::vector<WhereDisjunction> _typevar_disjunctions;
    std::unordered_map<std::string, std::vector<GenericStructDef>> _generic_structs;
    std::unordered_map<std::string, std::vector<std::pair<std::string, TypeInfo>>>
        _enum_case_payload_types;
    /// Trait conformance (Docs/LANGUAGE.md §10.4): required method names per trait,
    /// provided method names per type (from `extend`), and the resulting
    /// type→implemented-traits registry consulted by `type_implements_trait`.
    std::unordered_map<std::string, std::set<std::string>> _trait_methods;
    std::unordered_map<std::string, std::set<std::string>> _type_methods;
    std::unordered_map<std::string, std::set<std::string>> _type_traits;
    std::unordered_map<std::string, std::map<std::string, TypeInfo>> _trait_associated_types;
    std::unordered_map<std::string, std::map<std::string, TypeInfo>> _trait_method_types;
    std::unordered_map<std::string, std::map<std::string, TypeInfo>> _method_types;
    std::unordered_map<std::string, std::map<std::string, TypeInfo>> _trait_extension_method_types;
    std::unordered_map<std::string, std::vector<CallableParamInfo>> _func_param_info;
    std::unordered_map<std::string, bool> _func_return_contains_ref;
    EntityDefinitions _entities;
};

} // namespace elysc
