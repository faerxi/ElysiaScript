#include "checker.hpp"

#include "diag/source_manager.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/meta/dsl_expander.hpp"
#include "lang/module/module_registry.hpp"
#include "lang/parser/parser.hpp"
#include "util/overload.hpp"

#include <algorithm>
#include <cctype>
#include <functional>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace elysc
{

using namespace ast;

namespace
{

std::optional<std::size_t> field_index(std::string_view field)
{
    if (field.empty() ||
        !std::ranges::all_of(field, [](unsigned char ch) { return std::isdigit(ch); }))
    {
        return std::nullopt;
    }
    return static_cast<std::size_t>(std::stoull(std::string{field}));
}

void register_standard_module_metadata(ModuleRegistry& registry, const TypeEnv& global,
                                       std::string path, std::initializer_list<const char*> exports)
{
    std::set<std::string> export_names;
    std::unordered_map<std::string, TypeInfo> export_types;
    for (const char* name : exports)
    {
        if (auto ty = global.lookup(name))
        {
            export_names.insert(name);
            export_types.emplace(name, *ty);
        }
    }
    registry.register_module_exports(std::move(path), std::move(export_names),
                                     std::move(export_types));
}

TypeInfo query_function_type(std::string_view name)
{
    auto tv = [](std::string type_name) { return TypeInfo::typevar(std::move(type_name)); };
    auto pack_of = [&](std::string type_name) { return TypeInfo::pack(tv(std::move(type_name))); };
    auto fn = [](std::vector<TypeInfo> params, TypeInfo ret)
    { return TypeInfo::func(std::move(params), std::move(ret)); };

    if (name == "filter") return fn({pack_of("T"), fn({tv("T")}, TypeInfo::bool_())}, pack_of("T"));
    if (name == "map") return fn({pack_of("T"), fn({tv("T")}, tv("U"))}, pack_of("U"));
    if (name == "flatMap") return fn({pack_of("T"), fn({tv("T")}, TypeInfo::unknown())}, TypeInfo::unknown());
    if (name == "reduce") return fn({pack_of("T"), tv("U"), fn({tv("U"), tv("T")}, tv("U"))}, tv("U"));
    if (name == "sort") return fn({TypeInfo::unknown(), TypeInfo::unknown()}, TypeInfo::unknown());
    if (name == "sortBy") return fn({pack_of("T"), fn({tv("T")}, tv("K"))}, pack_of("T"));
    if (name == "groupBy") return fn({pack_of("T"), fn({tv("T")}, tv("K"))}, TypeInfo::unknown());
    if (name == "zip") return fn({pack_of("T"), pack_of("U")}, TypeInfo::unknown());
    if (name == "take") return fn({pack_of("T"), TypeInfo::int_()}, pack_of("T"));
    if (name == "drop") return fn({pack_of("T"), TypeInfo::int_()}, pack_of("T"));
    if (name == "collect") return fn({pack_of("T")}, pack_of("T"));
    if (name == "count") return fn({TypeInfo::unknown()}, TypeInfo::int_());
    if (name == "first") return fn({pack_of("T")}, TypeInfo::optional(tv("T")));
    if (name == "last") return fn({pack_of("T")}, TypeInfo::optional(tv("T")));
    if (name == "forEach") return fn({pack_of("T"), fn({tv("T")}, TypeInfo::unknown())}, TypeInfo::nil());
    return TypeInfo::unknown();
}

void register_query_module_metadata(ModuleRegistry& registry)
{
    std::set<std::string> exports{"filter", "map", "flatMap", "reduce", "sort", "sortBy",
                                  "groupBy", "zip", "take", "drop", "collect", "count",
                                  "first", "last", "forEach"};
    std::unordered_map<std::string, TypeInfo> export_types;
    for (const auto& name : exports)
    {
        export_types.emplace(name, query_function_type(name));
    }
    registry.register_module_exports("Collections.Query", std::move(exports),
                                     std::move(export_types));
}

void register_standard_module_metadata(ModuleRegistry& registry, const TypeEnv& global)
{
    register_standard_module_metadata(registry, global, "Core",
                                      {"print", "println", "toString", "toInt", "toFloat",
                                       "sqrt", "abs", "pow", "count", "at", "first", "last",
                                       "append", "length", "toUpperCase", "toLowerCase", "isInt",
                                       "isFloat", "isString", "isBool", "isList", "isDict",
                                       "isFunction", "isNil"});
    register_standard_module_metadata(registry, global, "OS",
                                      {"pwd", "exists", "isFile", "isDir", "ls", "cat", "grep",
                                       "mkdir", "cd", "run", "processResult", "ioError", "failIO",
                                       "env", "envOr"});
    register_standard_module_metadata(registry, global, "OS.Shell", {"run", "grep"});
    register_query_module_metadata(registry);
}

} // namespace

static void validate_module_declaration_layout(const NodePtr& node, DiagnosticEngine& diag,
                                               bool top_level, bool& seen_module)
{
    if (!node) return;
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
                    diag.error(stmt->span, "module declaration may appear only once per file");
                }
                else if (!top_level || i != 0)
                {
                    diag.error(stmt->span, "module declaration must appear at the top of the file");
                }
                else
                {
                    seen_module = true;
                }
                continue;
            }
            validate_module_declaration_layout(stmt, diag, false, seen_module);
        }
        return;
    }

    if (node->is<ModuleDecl>())
    {
        if (seen_module)
        {
            diag.error(node->span, "module declaration may appear only once per file");
        }
        else if (!top_level)
        {
            diag.error(node->span, "module declaration must appear at the top of the file");
        }
        else
        {
            seen_module = true;
        }
    }
}

static void collect_exported_names(const NodePtr& node, std::set<std::string>& exports)
{
    if (!node) return;
    if (node->is<Block>())
    {
        for (const auto& stmt : node->get<Block>().stmts)
        {
            collect_exported_names(stmt, exports);
        }
        return;
    }
    if (node->is<LetDecl>())
    {
        const auto& let = node->get<LetDecl>();
        if (let.modifier.is_export && !let.name.empty())
        {
            exports.insert(let.name);
        }
        return;
    }
    if (node->is<ExportDecl>())
    {
        collect_exported_names(node->get<ExportDecl>().inner, exports);
    }
}

static void collect_internal_names(const NodePtr& node, std::set<std::string>& internals)
{
    if (!node) return;
    if (node->is<Block>())
    {
        for (const auto& stmt : node->get<Block>().stmts)
        {
            collect_internal_names(stmt, internals);
        }
        return;
    }
    if (node->is<LetDecl>())
    {
        const auto& let = node->get<LetDecl>();
        if (let.modifier.is_internal && !let.name.empty())
        {
            internals.insert(let.name);
        }
    }
}

static std::optional<std::string> declared_module_path(const NodePtr& node)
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

// Canonical name of a type for `is`-style identity / trait tests.
static std::string name_of_type(const TypeInfo& t)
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
            return t.type_name(); // nominal struct tag
        default:
            return {};
    }
}

static bool type_contains_ref(const TypeInfo& t)
{
    switch (t.kind())
    {
        case TypeInfo::Kind::Ref:
            return true;
        case TypeInfo::Kind::Optional:
        case TypeInfo::Kind::Async:
        case TypeInfo::Kind::Mut:
        case TypeInfo::Kind::Pack:
        case TypeInfo::Kind::Owned:
        case TypeInfo::Kind::Shared:
        case TypeInfo::Kind::Weak:
        case TypeInfo::Kind::Any:
        case TypeInfo::Kind::Some:
        case TypeInfo::Kind::TraitNot:
            return type_contains_ref(t.inner());
        case TypeInfo::Kind::Throwable:
        case TypeInfo::Kind::Union:
        case TypeInfo::Kind::Dict:
        case TypeInfo::Kind::TraitAnd:
        case TypeInfo::Kind::TraitOr:
            return type_contains_ref(t.left()) || type_contains_ref(t.right());
        case TypeInfo::Kind::Func:
        {
            if (type_contains_ref(t.ret_type()))
            {
                return true;
            }
            return std::any_of(t.type_list().begin(), t.type_list().end(), type_contains_ref);
        }
        case TypeInfo::Kind::Positional:
            return std::any_of(t.type_list().begin(), t.type_list().end(), type_contains_ref);
        case TypeInfo::Kind::NamedTuple:
            return std::any_of(t.fields().begin(), t.fields().end(),
                               [](const auto& field) { return type_contains_ref(field.second); });
        default:
            return false;
    }
}

static std::string type_node_name(const ast::Node* n)
{
    if (!n)
    {
        return {};
    }
    return variant_visit<std::string>(
        n->data, overloads{[](const auto& nd) -> std::string
                           {
                               using T = std::decay_t<decltype(nd)>;
                               if constexpr (std::is_same_v<T, NamedTypeExpr>)
                               {
                                   return nd.name;
                               }
                               else if constexpr (std::is_same_v<T, Ident>)
                               {
                                   return nd.name;
                               }
                               else if constexpr (std::is_same_v<T, MutTypeExpr> ||
                                                  std::is_same_v<T, RefTypeExpr> ||
                                                  std::is_same_v<T, OwnedTypeExpr> ||
                                                  std::is_same_v<T, SharedTypeExpr> ||
                                                  std::is_same_v<T, WeakTypeExpr>)
                               {
                                   return type_node_name(nd.inner.get());
                               }
                               else if constexpr (std::is_same_v<T, SomeTypeExpr> ||
                                                  std::is_same_v<T, AnyTypeExpr>)
                               {
                                   return type_node_name(nd.trait.get());
                               }
                               else
                               {
                                   return {};
                               }
                           }});
}

static bool ref_annotation_allows_write(const ast::Node* node)
{
    return node && node->is<RefTypeExpr>() && node->get<RefTypeExpr>().inner &&
           node->get<RefTypeExpr>().inner->is<MutTypeExpr>();
}

static std::string property_setter_name(const std::string& property)
{
    return "__set_" + property;
}

static TypeInfo read_type(TypeInfo ty)
{
    return ty.is_mut() ? ty.inner() : ty;
}

static void collect_pattern_binding_names(const ast::Node* pat, std::set<std::string>& out)
{
    if (!pat)
    {
        return;
    }
    variant_visit<void>(
        pat->data, overloads{[&](const BindPat& d) { out.insert(d.name); },
                             [&](const TypePat& d)
                             {
                                 if (!d.binding.empty())
                                 {
                                     out.insert(d.binding);
                                 }
                                 collect_pattern_binding_names(d.pattern.get(), out);
                             },
                             [&](const NestedPat& d)
                             {
                                 collect_pattern_binding_names(d.base.get(), out);
                                 collect_pattern_binding_names(d.nested.get(), out);
                             },
                             [&](const NamedTuplePat& d)
                             {
                                 for (const auto& field : d.fields)
                                 {
                                     if (field.value_pat)
                                     {
                                         collect_pattern_binding_names(field.value_pat.get(), out);
                                     }
                                     else
                                     {
                                         out.insert(field.name);
                                     }
                                 }
                             },
                             [&](const ListPat& d)
                             {
                                 for (const auto& elem : d.elements)
                                 {
                                     collect_pattern_binding_names(elem.pat.get(), out);
                                 }
                             },
                             [](const auto&) {}});
}

static void diagnose_duplicate_pattern_binding_names(const ast::Node* pat, DiagnosticEngine& diag,
                                                     std::set<std::string>& seen)
{
    if (!pat)
    {
        return;
    }

    auto note_binding = [&](const std::string& name, SourceSpan span)
    {
        if (name.empty()) return;
        if (!seen.insert(name).second)
        {
            diag.error(span, "duplicate binding '" + name + "'");
        }
    };

    variant_visit<void>(
        pat->data,
        overloads{[&](const BindPat& d) { note_binding(d.name, pat->span); },
                  [&](const TypePat& d)
                  {
                      note_binding(d.binding, pat->span);
                      diagnose_duplicate_pattern_binding_names(d.pattern.get(), diag, seen);
                  },
                  [&](const NestedPat& d)
                  {
                      diagnose_duplicate_pattern_binding_names(d.base.get(), diag, seen);
                      diagnose_duplicate_pattern_binding_names(d.nested.get(), diag, seen);
                  },
                  [&](const NamedTuplePat& d)
                  {
                      for (const auto& field : d.fields)
                      {
                          if (field.value_pat)
                          {
                              diagnose_duplicate_pattern_binding_names(field.value_pat.get(), diag,
                                                                       seen);
                          }
                          else
                          {
                              note_binding(field.name, pat->span);
                          }
                      }
                  },
                  [&](const ListPat& d)
                  {
                      for (const auto& elem : d.elements)
                      {
                          diagnose_duplicate_pattern_binding_names(elem.pat.get(), diag, seen);
                      }
                  },
                  [](const auto&) {}});
}

static void diagnose_duplicate_struct_field_names(const std::vector<StructField>& fields,
                                                  DiagnosticEngine& diag)
{
    std::set<std::string> seen;
    for (const auto& field : fields)
    {
        if (!seen.insert(field.name).second)
        {
            diag.error(field.type_annot ? field.type_annot->span : SourceSpan{},
                       "duplicate field '" + field.name + "'");
        }
    }
}

static void diagnose_duplicate_tuple_field_names(const TupleLit& tuple, DiagnosticEngine& diag)
{
    if (!tuple.is_named()) return;
    std::set<std::string> seen;
    for (const auto& field : tuple.elements)
    {
        if (!seen.insert(field.name).second)
        {
            diag.error(field.value ? field.value->span : SourceSpan{},
                       "duplicate field '" + field.name + "'");
        }
    }
}

static TypeInfo combine_error_types(const TypeInfo& a, const TypeInfo& b)
{
    if (a.is_unknown()) return b;
    if (b.is_unknown()) return a;
    if (a == b) return a;
    return TypeInfo::union_(a, b);
}

static TypeInfo async_inner_or_self(const TypeInfo& type)
{
    return type.kind() == TypeInfo::Kind::Async ? type.inner() : type;
}

static TypeInfo combine_async_inner_result_types(const TypeInfo& a, const TypeInfo& b)
{
    if (a.is_unknown()) return async_inner_or_self(b);
    if (b.is_unknown()) return async_inner_or_self(a);
    TypeInfo left = async_inner_or_self(a);
    TypeInfo right = async_inner_or_self(b);
    if (left == right) return left;
    return TypeInfo::union_(std::move(left), std::move(right));
}

static TypeInfo wrap_async_result(TypeInfo type)
{
    if (type.is_unknown() || type.kind() == TypeInfo::Kind::Async) return type;
    return TypeInfo::async_(std::move(type));
}

static void collect_union_members(const TypeInfo& type, std::vector<TypeInfo>& out)
{
    if (type.is_union())
    {
        collect_union_members(type.left(), out);
        collect_union_members(type.right(), out);
        return;
    }
    out.push_back(type);
}

static bool pattern_covers_anything(const ast::Node* pattern)
{
    if (!pattern) return false;
    return pattern->is<WildcardPat>() || pattern->is<BindPat>();
}

static const ast::Node* guarded_type_test_coverage(const ast::Node* pattern, const ast::Node* guard)
{
    if (!pattern || !guard || !pattern->is<BindPat>() || !guard->is<IsExpr>()) return nullptr;
    const auto& binding = pattern->get<BindPat>();
    const auto& test = guard->get<IsExpr>();
    if (!test.expr || !test.expr->is<Ident>()) return nullptr;
    return test.expr->get<Ident>().name == binding.name ? test.type_expr.get() : nullptr;
}

static std::vector<TypeInfo> match_exhaustiveness_variants(const TypeInfo& type)
{
    std::vector<TypeInfo> variants;
    if (type.is_union())
    {
        collect_union_members(type, variants);
    }
    else if (type.is_optional())
    {
        variants.push_back(type.inner());
        variants.push_back(TypeInfo::nil());
    }
    else if (type.is_throwable())
    {
        variants.push_back(type.left());
        collect_union_members(type.right(), variants);
    }
    return variants;
}

static bool node_always_exits(const ast::Node* node)
{
    if (!node) return false;
    if (node->is<ReturnExpr>() || node->is<ThrowExpr>()) return true;
    if (node->is<Block>())
    {
        const auto& block = node->get<Block>();
        return !block.stmts.empty() && node_always_exits(block.stmts.back().get());
    }
    if (node->is<IfExpr>())
    {
        const auto& expr = node->get<IfExpr>();
        return node_always_exits(expr.then_.get()) && node_always_exits(expr.else_.get());
    }
    if (node->is<MatchExpr>())
    {
        const auto& expr = node->get<MatchExpr>();
        return !expr.arms.empty() &&
               std::all_of(expr.arms.begin(), expr.arms.end(),
                           [](const CaseArm& arm) { return node_always_exits(arm.result.get()); });
    }
    return false;
}

static void diagnose_guard_type(const ast::Node* guard, const TypeInfo& type,
                                DiagnosticEngine& diag)
{
    TypeInfo guard_t = type.kind() == TypeInfo::Kind::Async ? type.inner() : type;
    if (!guard || guard_t.is_unknown() || guard_t == TypeInfo::bool_()) return;
    diag.error(guard->span, "case guard must be Bool, got " + guard_t.to_string());
}

// ── TypeEnv ───────────────────────────────────────────────────────────────────
std::shared_ptr<TypeEnv> TypeEnv::make_root()
{
    return std::shared_ptr<TypeEnv>(new TypeEnv());
}
std::shared_ptr<TypeEnv> TypeEnv::make_child(std::shared_ptr<TypeEnv> parent)
{
    auto e = std::shared_ptr<TypeEnv>(new TypeEnv());
    e->_parent = std::move(parent);
    return e;
}
void TypeEnv::define(std::string name, TypeInfo ty, bool is_mut, bool is_ref, bool contains_ref,
                     RefLifetimeRank ref_rank, bool is_type_entity)
{
    _bindings.insert_or_assign(std::move(name),
                               Slot{std::move(ty), is_mut, is_ref, contains_ref, ref_rank,
                                    is_type_entity});
}
std::optional<TypeInfo> TypeEnv::lookup(const std::string& name) const
{
    if (auto it = _bindings.find(name); it != _bindings.end()) return it->second.type;
    if (_parent) return _parent->lookup(name);
    return std::nullopt;
}
bool TypeEnv::is_mut_binding(const std::string& name) const
{
    if (auto it = _bindings.find(name); it != _bindings.end()) return it->second.is_mut;
    if (_parent) return _parent->is_mut_binding(name);
    return false;
}

bool TypeEnv::is_ref_binding(const std::string& name) const
{
    if (auto it = _bindings.find(name); it != _bindings.end()) return it->second.is_ref;
    if (_parent) return _parent->is_ref_binding(name);
    return false;
}

TypeEnv::RefLifetimeRank TypeEnv::ref_lifetime_rank(const std::string& name) const
{
    if (auto it = _bindings.find(name); it != _bindings.end()) return it->second.ref_rank;
    if (_parent) return _parent->ref_lifetime_rank(name);
    return RefLifetimeRank::None;
}

bool TypeEnv::binding_contains_ref(const std::string& name) const
{
    if (auto it = _bindings.find(name); it != _bindings.end()) return it->second.contains_ref;
    if (_parent) return _parent->binding_contains_ref(name);
    return false;
}

bool TypeEnv::is_type_binding(const std::string& name) const
{
    if (auto it = _bindings.find(name); it != _bindings.end()) return it->second.is_type_entity;
    if (_parent) return _parent->is_type_binding(name);
    return false;
}

bool TypeEnv::contains_local(const std::string& name) const
{
    return _bindings.contains(name);
}

bool TypeChecker::expr_captures_ref(const ast::Node* node, const TypeEnv& env,
                                    std::set<std::string> shadowed) const
{
    if (!node)
    {
        return false;
    }
    return variant_visit<bool>(
        node->data,
        overloads{[&](const Ident& d) -> bool
                  { return !shadowed.contains(d.name) && env.is_ref_binding(d.name); },
                  [&](const ClosureExpr& d) -> bool
                  {
                      auto nested_shadowed = shadowed;
                      for (const auto& param : d.params)
                      {
                          nested_shadowed.insert(param);
                      }
                      return expr_captures_ref(d.body.get(), env, std::move(nested_shadowed));
                  },
                  [&](const FuncExpr& d) -> bool
                  {
                      auto nested_shadowed = shadowed;
                      for (const auto& param : d.params)
                      {
                          if (!param.name.empty())
                          {
                              nested_shadowed.insert(param.name);
                          }
                      }
                      return expr_captures_ref(d.body.get(), env, std::move(nested_shadowed));
                  },
                  [&](const LetDecl& d) -> bool
                  {
                      if (expr_captures_ref(d.value.get(), env, shadowed))
                      {
                          return true;
                      }
                      if (!d.name.empty())
                      {
                          shadowed.insert(d.name);
                      }
                      return expr_captures_ref(d.pattern.get(), env, std::move(shadowed));
                  },
                  [&](const Block& d) -> bool
                  {
                      if (d.stmts.empty())
                      {
                          return false;
                      }
                      return expr_captures_ref(d.stmts.back().get(), env, shadowed);
                  },
                  [&](const BinExpr& d) -> bool
                  {
                      return expr_captures_ref(d.left.get(), env, shadowed) ||
                             expr_captures_ref(d.right.get(), env, shadowed);
                  },
                  [&](const UnExpr& d) -> bool
                  { return expr_captures_ref(d.operand.get(), env, shadowed); },
                  [&](const AssignExpr& d) -> bool
                  {
                      return expr_captures_ref(d.target.get(), env, shadowed) ||
                             expr_captures_ref(d.value.get(), env, shadowed);
                  },
                  [&](const IfExpr& d) -> bool
                  {
                      return expr_captures_ref(d.cond.get(), env, shadowed) ||
                             expr_captures_ref(d.then_.get(), env, shadowed) ||
                             expr_captures_ref(d.else_.get(), env, shadowed);
                  },
                  [&](const CallExpr& d) -> bool
                  {
                      if (expr_captures_ref(d.callee.get(), env, shadowed))
                      {
                          return true;
                      }
                      for (const auto& arg : d.args)
                      {
                          if (expr_captures_ref(arg.value.get(), env, shadowed))
                          {
                              return true;
                          }
                      }
                      return false;
                  },
                  [&](const TupleLit& d) -> bool
                  {
                      for (const auto& elem : d.elements)
                      {
                          if (expr_captures_ref(elem.value.get(), env, shadowed))
                          {
                              return true;
                          }
                      }
                      return false;
                  },
                  [&](const DictLit& d) -> bool
                  {
                      for (const auto& entry : d.entries)
                      {
                          if (expr_captures_ref(entry.key.get(), env, shadowed) ||
                              expr_captures_ref(entry.value.get(), env, shadowed))
                          {
                              return true;
                          }
                      }
                      return false;
                  },
                  [&](const ReturnExpr& d) -> bool
                  { return expr_captures_ref(d.value.get(), env, shadowed); },
                  [](const auto&) -> bool { return false; }});
}

bool TypeChecker::expr_contains_ref_value(const ast::Node* node, const TypeEnv& env) const
{
    return expr_contains_ref_value(node, env, {});
}

bool TypeChecker::expr_contains_ref_value(
    const ast::Node* node, const TypeEnv& env,
    const std::unordered_map<std::string, bool>& local_contains_ref) const
{
    if (!node)
    {
        return false;
    }
    auto contains = [&](const ast::NodePtr& child) -> bool
    { return expr_contains_ref_value(child.get(), env, local_contains_ref); };

    return variant_visit<bool>(
        node->data,
        overloads{
            [&](const Ident& d) -> bool
            {
                if (auto it = local_contains_ref.find(d.name); it != local_contains_ref.end())
                {
                    return it->second;
                }
                return env.binding_contains_ref(d.name);
            },
            [](const RefExpr&) -> bool { return true; },
            [&](const ClosureExpr&) -> bool { return expr_captures_ref(node, env); },
            [&](const FuncExpr&) -> bool { return expr_captures_ref(node, env); },
            [&](const Block& d) -> bool
            {
                if (d.stmts.empty())
                {
                    return false;
                }
                auto block_local_contains_ref = local_contains_ref;
                for (std::size_t i = 0; i + 1 < d.stmts.size(); ++i)
                {
                    const auto& stmt = d.stmts[i];
                    if (stmt && stmt->is<LetDecl>())
                    {
                        const auto& let = stmt->get<LetDecl>();
                        if (let.pattern)
                        {
                            collect_pattern_ref_bindings(let.pattern.get(), let.value.get(), env,
                                                         block_local_contains_ref);
                        }
                        else
                        {
                            block_local_contains_ref[let.name] = expr_contains_ref_value(
                                let.value.get(), env, block_local_contains_ref);
                        }
                    }
                }
                return expr_contains_ref_value(d.stmts.back().get(), env, block_local_contains_ref);
            },
            [&](const TupleLit& d) -> bool
            {
                return std::any_of(d.elements.begin(), d.elements.end(),
                                   [&](const TupleLit::Elem& elem)
                                   { return contains(elem.value); });
            },
            [&](const DictLit& d) -> bool
            {
                return std::any_of(d.entries.begin(), d.entries.end(),
                                   [&](const DictLit::Entry& entry)
                                   { return contains(entry.key) || contains(entry.value); });
            },
            [&](const IfExpr& d) -> bool { return contains(d.then_) || contains(d.else_); },
            [&](const MatchExpr& d) -> bool
            {
                return std::any_of(d.arms.begin(), d.arms.end(),
                                   [&](const CaseArm& arm) { return contains(arm.result); });
            },
            [&](const CallExpr& d) -> bool
            {
                if (!d.callee || !d.callee->is<Ident>())
                {
                    return false;
                }
                const auto& callee_name = d.callee->get<Ident>().name;
                if (auto callee_t = env.lookup(callee_name);
                    callee_t && callee_t->kind() == TypeInfo::Kind::NamedTuple)
                {
                    return type_contains_ref(*callee_t);
                }
                auto found = _func_return_contains_ref.find(callee_name);
                return found != _func_return_contains_ref.end() && found->second;
            },
            [&](const NullCoalExpr& d) -> bool { return contains(d.opt) || contains(d.fallback); },
            [&](const TryExpr& d) -> bool { return contains(d.expr); },
            [&](const CatchExpr& d) -> bool
            {
                return contains(d.expr) ||
                       std::any_of(d.arms.begin(), d.arms.end(),
                                   [&](const CatchArm& arm) { return contains(arm.body); });
            },
            [&](const AwaitExpr& d) -> bool { return contains(d.expr); },
            [&](const LazyExpr& d) -> bool { return contains(d.body); },
            [&](const PipeExpr& d) -> bool { return contains(d.left) || contains(d.right); },
            [&](const ReturnExpr& d) -> bool { return contains(d.value); },
            [](const auto&) -> bool { return false; }});
}

TypeInfo TypeChecker::return_type_for_expected_ref(const ast::Node* node, const TypeEnv& env,
                                                   const TypeInfo& inferred,
                                                   const TypeInfo& expected) const
{
    return return_type_for_expected_ref(node, env, inferred, expected, {});
}

TypeInfo TypeChecker::return_type_for_expected_ref(const ast::Node* node, const TypeEnv& env,
                                                   const TypeInfo& inferred,
                                                   const TypeInfo& expected,
                                                   const std::set<std::string>& shadowed) const
{
    if (!node)
    {
        return inferred;
    }
    if (node->is<Block>())
    {
        const auto& block = node->get<Block>();
        if (block.stmts.empty()) return inferred;
        auto block_shadowed = shadowed;
        for (std::size_t i = 0; i + 1 < block.stmts.size(); ++i)
        {
            const auto& stmt = block.stmts[i];
            if (!stmt || !stmt->is<LetDecl>())
            {
                continue;
            }
            const auto& let = stmt->get<LetDecl>();
            if (!let.name.empty())
            {
                block_shadowed.insert(let.name);
            }
            collect_pattern_binding_names(let.pattern.get(), block_shadowed);
        }
        return return_type_for_expected_ref(block.stmts.back().get(), env, inferred, expected,
                                            block_shadowed);
    }
    if (node->is<ReturnExpr>())
    {
        return return_type_for_expected_ref(node->get<ReturnExpr>().value.get(), env, inferred,
                                            expected, shadowed);
    }
    if (node->is<IfExpr>())
    {
        const auto& if_expr = node->get<IfExpr>();
        TypeInfo then_t =
            return_type_for_expected_ref(if_expr.then_.get(), env, inferred, expected, shadowed);
        TypeInfo else_t =
            return_type_for_expected_ref(if_expr.else_.get(), env, inferred, expected, shadowed);
        return is_assignable(then_t, expected) && is_assignable(else_t, expected) ? expected
                                                                                  : inferred;
    }
    if (node->is<MatchExpr>())
    {
        const auto& match_expr = node->get<MatchExpr>();
        if (match_expr.arms.empty())
        {
            return inferred;
        }
        for (const auto& arm : match_expr.arms)
        {
            auto arm_shadowed = shadowed;
            collect_pattern_binding_names(arm.body.get(), arm_shadowed);
            TypeInfo arm_t = return_type_for_expected_ref(arm.result.get(), env, inferred, expected,
                                                          arm_shadowed);
            if (!is_assignable(arm_t, expected))
            {
                return inferred;
            }
        }
        return expected;
    }
    if (node->is<TupleLit>())
    {
        const auto& tuple = node->get<TupleLit>();
        if (!tuple.is_named() && expected.kind() == TypeInfo::Kind::Positional &&
            tuple.elements.size() == expected.type_list().size())
        {
            for (std::size_t i = 0; i < tuple.elements.size(); ++i)
            {
                TypeInfo elem_inferred =
                    inferred.kind() == TypeInfo::Kind::Positional && i < inferred.type_list().size()
                        ? inferred.type_list()[i]
                        : TypeInfo::unknown();
                TypeInfo elem_t =
                    return_type_for_expected_ref(tuple.elements[i].value.get(), env, elem_inferred,
                                                 expected.type_list()[i], shadowed);
                if (!is_assignable(elem_t, expected.type_list()[i]))
                {
                    return inferred;
                }
            }
            return expected;
        }
        if (!tuple.is_named() && expected.kind() == TypeInfo::Kind::Pack)
        {
            for (std::size_t i = 0; i < tuple.elements.size(); ++i)
            {
                TypeInfo elem_inferred =
                    inferred.kind() == TypeInfo::Kind::Positional && i < inferred.type_list().size()
                        ? inferred.type_list()[i]
                        : TypeInfo::unknown();
                TypeInfo elem_t = return_type_for_expected_ref(
                    tuple.elements[i].value.get(), env, elem_inferred, expected.inner(), shadowed);
                if (!is_assignable(elem_t, expected.inner()))
                {
                    return inferred;
                }
            }
            return expected;
        }
        if (tuple.is_named() && expected.kind() == TypeInfo::Kind::NamedTuple)
        {
            for (const auto& [field_name, field_expected] : expected.fields())
            {
                auto found = std::find_if(tuple.elements.begin(), tuple.elements.end(),
                                          [&](const TupleLit::Elem& elem)
                                          { return elem.name == field_name; });
                if (found == tuple.elements.end())
                {
                    return inferred;
                }
                TypeInfo field_inferred = TypeInfo::unknown();
                if (inferred.kind() == TypeInfo::Kind::NamedTuple)
                {
                    auto inferred_field =
                        std::find_if(inferred.fields().begin(), inferred.fields().end(),
                                     [&](const std::pair<std::string, TypeInfo>& field)
                                     { return field.first == field_name; });
                    if (inferred_field != inferred.fields().end())
                    {
                        field_inferred = inferred_field->second;
                    }
                }
                TypeInfo field_t = return_type_for_expected_ref(
                    found->value.get(), env, field_inferred, field_expected, shadowed);
                if (!is_assignable(field_t, field_expected))
                {
                    return inferred;
                }
            }
            return expected;
        }
        return inferred;
    }
    if (node->is<DictLit>() && expected.kind() == TypeInfo::Kind::Dict)
    {
        const auto& dict = node->get<DictLit>();
        TypeInfo inferred_key =
            inferred.kind() == TypeInfo::Kind::Dict ? inferred.left() : TypeInfo::unknown();
        if (!is_assignable(inferred_key, expected.left()))
        {
            return inferred;
        }
        for (const auto& entry : dict.entries)
        {
            TypeInfo value_inferred =
                inferred.kind() == TypeInfo::Kind::Dict ? inferred.right() : TypeInfo::unknown();
            TypeInfo value_t = return_type_for_expected_ref(entry.value.get(), env, value_inferred,
                                                            expected.right(), shadowed);
            if (!is_assignable(value_t, expected.right()))
            {
                return inferred;
            }
        }
        return expected;
    }
    if (!node->is<Ident>())
    {
        return inferred;
    }

    if (!expected.is_ref())
    {
        return inferred;
    }

    const auto& name = node->get<Ident>().name;
    if (shadowed.contains(name))
    {
        return inferred;
    }
    if (!env.is_ref_binding(name) ||
        env.ref_lifetime_rank(name) != TypeEnv::RefLifetimeRank::Caller)
    {
        return inferred;
    }
    TypeInfo value_type = env.lookup(name).value_or(TypeInfo::unknown());
    TypeInfo ref_type = value_type.is_ref() ? value_type : TypeInfo::ref_(std::move(value_type));
    if (!is_assignable(ref_type, expected))
    {
        ref_type = ref_type.is_ref() ? TypeInfo::ref_(read_type(ref_type.inner())) : ref_type;
    }
    return is_assignable(ref_type, expected) ? ref_type : inferred;
}

// ── TypeChecker ───────────────────────────────────────────────────────────────
TypeChecker::TypeChecker(DiagnosticEngine& diag)
    : _diag(diag), _global(TypeEnv::make_root()), _entities(*this)
{
    for (const auto& trait : {"Equatable", "Comparable", "Hashable", "Printable", "Numeric"})
    {
        _entities.define_trait(trait);
    }

    auto builtin_type =
        [&](std::string name, TypeInfo ty, std::initializer_list<const char*> traits)
    {
        _entities.define_type(*_global, name, std::move(ty));
        for (const auto& trait : traits)
        {
            _entities.define_trait_impl(name, trait);
        }
    };

    builtin_type("Int", TypeInfo::int_(),
                 {"Equatable", "Comparable", "Hashable", "Printable", "Numeric"});
    builtin_type("Float", TypeInfo::float_(),
                 {"Equatable", "Comparable", "Hashable", "Printable", "Numeric"});
    builtin_type("String", TypeInfo::string_(),
                 {"Equatable", "Comparable", "Hashable", "Printable"});
    builtin_type("Bool", TypeInfo::bool_(), {"Equatable", "Hashable", "Printable"});
    builtin_type("Char", TypeInfo::char_(), {"Equatable", "Comparable", "Hashable", "Printable"});
    builtin_type("Path", TypeInfo::path(), {"Equatable", "Hashable", "Printable"});
    builtin_type("Nil", TypeInfo::nil(), {"Equatable", "Printable"});

    auto io_error_type = [] { return TypeInfo::named("IOError"); };
    auto process_result_type = []
    {
        return TypeInfo::named_tuple("ProcessResult", {{"stdout", TypeInfo::string_()},
                                                       {"stderr", TypeInfo::string_()},
                                                       {"code", TypeInfo::int_()}});
    };

    builtin_type("IOError", TypeInfo::named("IOError"), {"Printable"});
    builtin_type("ProcessResult", process_result_type(), {"Printable"});

    auto builtin_value = [&](std::string name, TypeInfo ty)
    { _entities.define_value(*_global, std::move(name), std::move(ty)); };
    auto builtin_function = [&](std::string name, std::vector<TypeInfo> params, TypeInfo ret)
    { builtin_value(std::move(name), TypeInfo::func(std::move(params), std::move(ret))); };
    auto unknown = [] { return TypeInfo::unknown(); };
    auto optional = [](TypeInfo inner) { return TypeInfo::optional(std::move(inner)); };

    builtin_value("print", unknown());
    builtin_value("println", unknown());
    builtin_function("toString", {unknown()}, TypeInfo::string_());
    builtin_function("toInt", {unknown()}, optional(TypeInfo::int_()));
    builtin_function("toFloat", {unknown()}, optional(TypeInfo::float_()));

    builtin_function("sqrt", {unknown()}, TypeInfo::float_());
    builtin_function("abs", {unknown()}, unknown());
    builtin_function("pow", {unknown(), unknown()}, TypeInfo::float_());

    builtin_function("count", {unknown()}, TypeInfo::int_());
    builtin_value("at", unknown());
    builtin_value("append", unknown());
    builtin_value("filter", unknown());
    builtin_value("map", unknown());
    builtin_value("reduce", unknown());
    builtin_value("collect", unknown());
    builtin_function("flatMap", {unknown(), unknown()}, unknown());
    builtin_function("sort", {unknown(), unknown()}, unknown());
    builtin_function("groupBy", {unknown(), unknown()}, unknown());
    builtin_function("zip", {unknown(), unknown()}, unknown());
    builtin_function("take", {unknown(), TypeInfo::int_()}, unknown());
    builtin_function("drop", {unknown(), TypeInfo::int_()}, unknown());
    builtin_value("first", unknown());
    builtin_value("last", unknown());
    builtin_function("forEach", {unknown(), unknown()}, TypeInfo::nil());

    builtin_function("length", {TypeInfo::string_()}, TypeInfo::int_());
    builtin_function("toUpperCase", {TypeInfo::string_()}, TypeInfo::string_());
    builtin_function("toLowerCase", {TypeInfo::string_()}, TypeInfo::string_());
    builtin_function("env", {TypeInfo::string_()}, optional(TypeInfo::string_()));
    builtin_function("envOr", {TypeInfo::string_(), TypeInfo::string_()}, TypeInfo::string_());
    builtin_function("processResult", {TypeInfo::string_(), TypeInfo::string_(), TypeInfo::int_()},
                     process_result_type());
    builtin_function("ioError", {TypeInfo::string_(), TypeInfo::int_(), TypeInfo::path()},
                     io_error_type());
    builtin_function("failIO", {TypeInfo::string_()},
                     TypeInfo::throwable(TypeInfo::string_(), io_error_type()));
    builtin_function("run", {TypeInfo::string_()},
                     TypeInfo::throwable(process_result_type(), io_error_type()));
    builtin_function("pwd", {}, TypeInfo::throwable(TypeInfo::path(), io_error_type()));
    builtin_function("exists", {TypeInfo::path()}, TypeInfo::bool_());
    builtin_function("isFile", {TypeInfo::path()}, TypeInfo::bool_());
    builtin_function("isDir", {TypeInfo::path()}, TypeInfo::bool_());
    builtin_function("ls", {TypeInfo::path()},
                     TypeInfo::throwable(TypeInfo::pack(TypeInfo::path()), io_error_type()));
    builtin_function("cat", {TypeInfo::pack(TypeInfo::path())},
                     TypeInfo::throwable(TypeInfo::string_(), io_error_type()));
    builtin_function("grep", {TypeInfo::string_(), TypeInfo::path()},
                     TypeInfo::throwable(TypeInfo::pack(TypeInfo::string_()), io_error_type()));
    builtin_function("mkdir", {TypeInfo::path(), TypeInfo::bool_()},
                     TypeInfo::throwable(TypeInfo::path(), io_error_type()));
    builtin_function("cd", {TypeInfo::path()},
                     TypeInfo::throwable(TypeInfo::path(), io_error_type()));

    for (const auto& pred : {"isNil", "isInt", "isFloat", "isString", "isBool", "isList"})
    {
        builtin_function(pred, {unknown()}, TypeInfo::bool_());
    }
}

void TypeChecker::set_module_registry(ModuleRegistry* reg)
{
    _module_reg = reg;
    if (_module_reg)
    {
        register_standard_module_metadata(*_module_reg, *_global);
    }
}

void TypeChecker::EntityDefinitions::define_type(TypeEnv& env, std::string name, TypeInfo ty,
                                                 bool is_mut)
{
    env.define(std::move(name), std::move(ty), is_mut, false, false, TypeEnv::RefLifetimeRank::None,
               true);
}

void TypeChecker::EntityDefinitions::define_value(TypeEnv& env, std::string name, TypeInfo ty,
                                                  bool is_mut, bool contains_ref, bool is_ref,
                                                  TypeEnv::RefLifetimeRank ref_rank)
{
    env.define(std::move(name), std::move(ty), is_mut, is_ref, contains_ref, ref_rank);
}

void TypeChecker::EntityDefinitions::define_trait(std::string name)
{
    _checker._declared_traits.insert(std::move(name));
}

void TypeChecker::EntityDefinitions::define_trait_alias(std::string name, TypeInfo predicate)
{
    _checker._trait_aliases[std::move(name)] = std::move(predicate);
}

void TypeChecker::EntityDefinitions::define_trait_impl(std::string type_name,
                                                       std::string trait_name)
{
    _checker._type_traits[std::move(type_name)].insert(std::move(trait_name));
}

void TypeChecker::EntityDefinitions::define_trait_method(std::string trait_name,
                                                         std::string method_name,
                                                         TypeInfo signature)
{
    auto& methods = _checker._trait_methods[trait_name];
    if (methods.contains(method_name))
    {
        _checker._diag.error(SourceSpan{}, "duplicate method '" + method_name + "'");
    }
    methods.insert(method_name);
    _checker._trait_method_types[std::move(trait_name)][std::move(method_name)] =
        std::move(signature);
}

void TypeChecker::EntityDefinitions::define_trait_extension_method(std::string trait_name,
                                                                   std::string method_name,
                                                                   TypeInfo signature)
{
    auto& methods = _checker._trait_extension_method_types[trait_name];
    if (methods.contains(method_name))
    {
        _checker._diag.error(SourceSpan{}, "duplicate method '" + method_name + "'");
    }
    _checker._trait_extension_method_types[std::move(trait_name)][std::move(method_name)] =
        std::move(signature);
}

void TypeChecker::EntityDefinitions::define_method(std::string type_name, std::string method_name,
                                                   TypeInfo signature)
{
    auto& methods = _checker._type_methods[type_name];
    if (methods.contains(method_name))
    {
        _checker._diag.error(SourceSpan{}, "duplicate method '" + method_name + "'");
    }
    methods.insert(method_name);
    _checker._method_types[std::move(type_name)][std::move(method_name)] = std::move(signature);
}

void TypeChecker::EntityDefinitions::define_generic_struct(std::string name, GenericStructDef def)
{
    _checker._generic_structs[std::move(name)].push_back(std::move(def));
}

void TypeChecker::EntityDefinitions::define_callable_param_info(
    std::string name, std::vector<CallableParamInfo> params)
{
    _checker._func_param_info[std::move(name)] = std::move(params);
}

void TypeChecker::EntityDefinitions::define_callable_return_contains_ref(std::string name,
                                                                         bool contains_ref)
{
    _checker._func_return_contains_ref[std::move(name)] = contains_ref;
}

void TypeChecker::EntityDefinitions::derive_trait_impls_from_methods(const std::string& type_name)
{
    const auto& provided = _checker._type_methods[type_name];
    for (const auto& [trait, reqs] : _checker._trait_methods)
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
            auto expected_trait = _checker._trait_method_types.find(trait);
            auto actual_type = _checker._method_types.find(type_name);
            if (expected_trait == _checker._trait_method_types.end() ||
                actual_type == _checker._method_types.end())
            {
                continue;
            }
            auto expected_method = expected_trait->second.find(req);
            auto actual_method = actual_type->second.find(req);
            if (expected_method == expected_trait->second.end() ||
                actual_method == actual_type->second.end())
            {
                all = false;
                break;
            }

            const auto& expected_sig = expected_method->second;
            const auto& actual_sig = actual_method->second;
            if (expected_sig.kind() != TypeInfo::Kind::Func ||
                actual_sig.kind() != TypeInfo::Kind::Func ||
                expected_sig.type_list().size() != actual_sig.type_list().size())
            {
                all = false;
                break;
            }
            std::unordered_map<std::string, TypeInfo> binds;
            for (std::size_t i = 0; i < expected_sig.type_list().size(); ++i)
            {
                _checker.bind_typevars(expected_sig.type_list()[i], actual_sig.type_list()[i],
                                       binds);
            }

            const auto associated = _checker._trait_associated_types.find(trait);
            const auto* associated_types = associated == _checker._trait_associated_types.end()
                                               ? nullptr
                                               : &associated->second;
            std::function<TypeInfo(const TypeInfo&)> resolve_associated = [&](const TypeInfo& t)
            {
                using K = TypeInfo::Kind;
                if (associated_types && t.kind() == K::Named)
                {
                    if (auto it = associated_types->find(t.type_name());
                        it != associated_types->end())
                    {
                        return resolve_associated(it->second);
                    }
                }
                switch (t.kind())
                {
                    case K::Optional:
                        return TypeInfo::optional(resolve_associated(t.inner()));
                    case K::Throwable:
                        return TypeInfo::throwable(resolve_associated(t.left()),
                                                   resolve_associated(t.right()));
                    case K::Async:
                        return TypeInfo::async_(resolve_associated(t.inner()));
                    case K::Mut:
                        return TypeInfo::mut_(resolve_associated(t.inner()));
                    case K::Ref:
                        return TypeInfo::ref_(resolve_associated(t.inner()));
                    case K::Pack:
                        return TypeInfo::pack(resolve_associated(t.inner()));
                    case K::Owned:
                        return TypeInfo::owned_(resolve_associated(t.inner()));
                    case K::Shared:
                        return TypeInfo::shared_(resolve_associated(t.inner()));
                    case K::Weak:
                        return TypeInfo::weak_(resolve_associated(t.inner()));
                    case K::Union:
                        return TypeInfo::union_(resolve_associated(t.left()),
                                                resolve_associated(t.right()));
                    case K::Func:
                    {
                        std::vector<TypeInfo> params;
                        params.reserve(t.type_list().size());
                        for (const auto& param : t.type_list())
                        {
                            params.push_back(resolve_associated(param));
                        }
                        return TypeInfo::func(std::move(params), resolve_associated(t.ret_type()));
                    }
                    case K::NamedTuple:
                    {
                        std::vector<std::pair<std::string, TypeInfo>> fields;
                        for (const auto& [name, field] : t.fields())
                        {
                            fields.emplace_back(name, resolve_associated(field));
                        }
                        return t.type_name().empty()
                                   ? TypeInfo::named_tuple(std::move(fields))
                                   : TypeInfo::named_tuple(t.type_name(), std::move(fields));
                    }
                    case K::Positional:
                    {
                        std::vector<TypeInfo> elems;
                        elems.reserve(t.type_list().size());
                        for (const auto& elem : t.type_list())
                        {
                            elems.push_back(resolve_associated(elem));
                        }
                        return TypeInfo::positional(std::move(elems));
                    }
                    case K::Dict:
                        return TypeInfo::dict(resolve_associated(t.left()),
                                              resolve_associated(t.right()));
                    default:
                        return t;
                }
            };

            auto expected_return =
                _checker.substitute_typevars(resolve_associated(expected_sig.ret_type()), binds);
            if (!_checker.is_assignable(actual_sig.ret_type(), expected_return))
            {
                all = false;
                break;
            }
        }
        if (all)
        {
            define_trait_impl(type_name, trait);
        }
    }
}

TypeInfo TypeChecker::EntityDefinitions::resolve_named_type(const std::string& name,
                                                            const TypeEnv* env) const
{
    if (name == "_") return TypeInfo::unknown();

    if (auto a = _checker._trait_aliases.find(name); a != _checker._trait_aliases.end())
    {
        return a->second;
    }

    if (_checker.is_known_trait(name)) return TypeInfo::trait(name);

    if (env)
    {
        if (auto found = env->lookup(name))
        {
            if (found->kind() == TypeInfo::Kind::Type)
            {
                return found->inner();
            }
            return *found;
        }
    }

    return TypeInfo::named(name);
}

bool TypeChecker::check(const ast::NodePtr& program)
{
    if (!program) return true;
    expand_program_macros(*program, _diag, _module_reg);
    bool seen_module = false;
    validate_module_declaration_layout(program, _diag, true, seen_module);
    if (program->is<Block>())
    {
        _checked_env = TypeEnv::make_child(_global);
        for (const auto& stmt : program->get<Block>().stmts)
        {
            infer(*stmt, *_checked_env);
        }
    }
    else
    {
        _checked_env = _global;
        infer(*program, *_checked_env);
    }
    return !_diag.has_errors();
}

TypeInfo TypeChecker::infer_expr(const ast::NodePtr& node)
{
    if (!node) return TypeInfo::unknown();
    return infer(*node, *_global);
}

// ── from_type_node ────────────────────────────────────────────────────────────
TypeInfo TypeChecker::from_type_node(const ast::Node* node, const TypeEnv* env) const
{
    if (!node) return TypeInfo::unknown();
    return variant_visit<TypeInfo>(
        node->data,
        overloads{
            [&](const auto& d) -> TypeInfo
            {
                using T = std::decay_t<decltype(d)>;
                if constexpr (std::is_same_v<T, NamedTypeExpr>)
                {
                    if (!d.args.empty() && env)
                    {
                        if (const auto* def = lookup_generic_struct(d.name, *env))
                        {
                            if (d.args.size() != def->param_names.size())
                            {
                                _diag.error(node->span,
                                            "generic struct '" + d.name + "' expects " +
                                                std::to_string(def->param_names.size()) +
                                                " type arguments, got " +
                                                std::to_string(d.args.size()));
                                return TypeInfo::unknown();
                            }
                            std::vector<TypeInfo> args;
                            args.reserve(d.args.size());
                            for (const auto& arg : d.args)
                            {
                                args.push_back(from_type_node(arg.get(), env));
                            }
                            if (auto inst = instantiate_generic_struct(*def, args, *env))
                            {
                                return *inst;
                            }
                        }
                    }
                    return _entities.resolve_named_type(d.name, env);
                }
                if constexpr (std::is_same_v<T, Ident>)
                {
                    return _entities.resolve_named_type(d.name, env);
                }
                if constexpr (std::is_same_v<T, OptTypeExpr>)
                    return TypeInfo::optional(from_type_node(d.inner.get(), env));
                if constexpr (std::is_same_v<T, ThrowTypeExpr>)
                    return TypeInfo::throwable(from_type_node(d.value_type.get(), env),
                                               from_type_node(d.error_type.get(), env));
                if constexpr (std::is_same_v<T, AsyncTypeExpr>)
                    return TypeInfo::async_(from_type_node(d.inner.get(), env));
                if constexpr (std::is_same_v<T, MutTypeExpr>)
                    return TypeInfo::mut_(from_type_node(d.inner.get(), env));
                if constexpr (std::is_same_v<T, RefTypeExpr>)
                    return TypeInfo::ref_(from_type_node(d.inner.get(), env));
                if constexpr (std::is_same_v<T, PackTypeExpr>)
                    return TypeInfo::pack(from_type_node(d.inner.get(), env));
                if constexpr (std::is_same_v<T, OwnedTypeExpr>)
                    return TypeInfo::owned_(from_type_node(d.inner.get(), env));
                if constexpr (std::is_same_v<T, SharedTypeExpr>)
                    return TypeInfo::shared_(from_type_node(d.inner.get(), env));
                if constexpr (std::is_same_v<T, WeakTypeExpr>)
                    return TypeInfo::weak_(from_type_node(d.inner.get(), env));
                if constexpr (std::is_same_v<T, UnionTypeExpr>)
                {
                    // `A | B` is a value-level union when both sides are concrete, but a
                    // trait disjunction (predicate) when both sides are traits
                    // (Docs/LANGUAGE_TYPE.md §6.2).
                    auto l = from_type_node(d.left.get(), env);
                    auto r = from_type_node(d.right.get(), env);
                    if (l.is_predicate() && r.is_predicate())
                        return TypeInfo::trait_or(std::move(l), std::move(r));
                    return TypeInfo::union_(std::move(l), std::move(r));
                }
                if constexpr (std::is_same_v<T, FuncTypeExpr>)
                {
                    std::vector<TypeInfo> params;
                    params.reserve(d.params.size());
                    for (const auto& p : d.params) params.push_back(from_type_node(p.get(), env));
                    return TypeInfo::func(std::move(params), from_type_node(d.ret.get(), env));
                }
                if constexpr (std::is_same_v<T, PositionalTypeExpr>)
                {
                    std::vector<TypeInfo> elems;
                    elems.reserve(d.elements.size());
                    for (const auto& elem : d.elements)
                        elems.push_back(from_type_node(elem.get(), env));
                    return TypeInfo::positional(std::move(elems));
                }
                if constexpr (std::is_same_v<T, DictTypeExpr>)
                    return TypeInfo::dict(from_type_node(d.key.get(), env),
                                          from_type_node(d.val.get(), env));
                if constexpr (std::is_same_v<T, NamedTupleTypeExpr>)
                {
                    diagnose_duplicate_struct_field_names(d.fields, _diag);
                    std::vector<std::pair<std::string, TypeInfo>> fields;
                    fields.reserve(d.fields.size());
                    for (const auto& f : d.fields)
                    {
                        fields.emplace_back(f.name, from_type_node(f.type_annot.get(), env));
                    }
                    return TypeInfo::named_tuple(std::move(fields));
                }
                if constexpr (std::is_same_v<T, InferTypeExpr>) return TypeInfo::unknown();
                if constexpr (std::is_same_v<T, AnyTypeExpr>)
                    return TypeInfo::any_(from_type_node(d.trait.get(), env));
                if constexpr (std::is_same_v<T, SomeTypeExpr>)
                    return TypeInfo::some_(from_type_node(d.trait.get(), env));
                if constexpr (std::is_same_v<T, TraitAndExpr>)
                    return TypeInfo::trait_and(from_type_node(d.left.get(), env),
                                               from_type_node(d.right.get(), env));
                if constexpr (std::is_same_v<T, TraitNotExpr>)
                    return TypeInfo::trait_not(from_type_node(d.inner.get(), env));
                if constexpr (std::is_same_v<T, DslBlock>)
                {
                    _diag.error(node->span,
                                "unexpanded " + std::string{dsl_block_context_name(d.context)} +
                                    " DSL block '#" + d.plugin + "' cannot be used as a type");
                    return TypeInfo::unknown();
                }
                return TypeInfo::unknown();
            }});
}

bool TypeChecker::contains_infer_hole(const ast::Node* node) const
{
    if (!node) return false;
    return variant_visit<bool>(
        node->data, overloads{[&](const auto& d) -> bool
                              {
                                  using T = std::decay_t<decltype(d)>;
                                  if constexpr (std::is_same_v<T, InferTypeExpr>)
                                  {
                                      return true;
                                  }
                                  else if constexpr (std::is_same_v<T, NamedTypeExpr>)
                                  {
                                      for (const auto& arg : d.args)
                                      {
                                          if (contains_infer_hole(arg.get())) return true;
                                      }
                                      return false;
                                  }
                                  else if constexpr (std::is_same_v<T, OptTypeExpr> ||
                                                     std::is_same_v<T, AsyncTypeExpr> ||
                                                     std::is_same_v<T, MutTypeExpr> ||
                                                     std::is_same_v<T, RefTypeExpr> ||
                                                     std::is_same_v<T, PackTypeExpr> ||
                                                     std::is_same_v<T, OwnedTypeExpr> ||
                                                     std::is_same_v<T, SharedTypeExpr> ||
                                                     std::is_same_v<T, WeakTypeExpr> ||
                                                     std::is_same_v<T, TraitNotExpr>)
                                  {
                                      return contains_infer_hole(d.inner.get());
                                  }
                                  else if constexpr (std::is_same_v<T, AnyTypeExpr> ||
                                                     std::is_same_v<T, SomeTypeExpr>)
                                  {
                                      return contains_infer_hole(d.trait.get());
                                  }
                                  else if constexpr (std::is_same_v<T, ThrowTypeExpr>)
                                  {
                                      return contains_infer_hole(d.value_type.get()) ||
                                             contains_infer_hole(d.error_type.get());
                                  }
                                  else if constexpr (std::is_same_v<T, UnionTypeExpr> ||
                                                     std::is_same_v<T, TraitAndExpr>)
                                  {
                                      return contains_infer_hole(d.left.get()) ||
                                             contains_infer_hole(d.right.get());
                                  }
                                  else if constexpr (std::is_same_v<T, FuncTypeExpr>)
                                  {
                                      for (const auto& p : d.params)
                                      {
                                          if (contains_infer_hole(p.get())) return true;
                                      }
                                      return contains_infer_hole(d.ret.get());
                                  }
                                  else if constexpr (std::is_same_v<T, PositionalTypeExpr>)
                                  {
                                      for (const auto& elem : d.elements)
                                      {
                                          if (contains_infer_hole(elem.get())) return true;
                                      }
                                      return false;
                                  }
                                  else if constexpr (std::is_same_v<T, DictTypeExpr>)
                                  {
                                      return contains_infer_hole(d.key.get()) ||
                                             contains_infer_hole(d.val.get());
                                  }
                                  return false;
                              }});
}

const TypeChecker::GenericStructDef* TypeChecker::lookup_generic_struct(const std::string& name,
                                                                        const TypeEnv& env) const
{
    auto it = _generic_structs.find(name);
    if (it == _generic_structs.end()) return nullptr;

    for (const TypeEnv* scope = &env; scope; scope = scope->parent().get())
    {
        for (auto rit = it->second.rbegin(); rit != it->second.rend(); ++rit)
        {
            auto owner = rit->scope.lock();
            if (owner.get() == scope) return &*rit;
        }
    }
    return nullptr;
}

TypeInfo TypeChecker::infer_generic_arg_from_actual(const GenericStructDef& def,
                                                    const std::string& param_name,
                                                    const TypeInfo& actual, TypeEnv& env) const
{
    if (actual.kind() != TypeInfo::Kind::NamedTuple || !def.fields)
    {
        return TypeInfo::unknown();
    }

    auto generic_env = TypeEnv::make_child(env.shared_from_this());
    for (const auto& name : def.param_names)
    {
        generic_env->define(name, TypeInfo::typevar(name));
    }

    std::unordered_map<std::string, TypeInfo> binds;
    const auto& actual_fields = actual.fields();
    for (const auto& field : *def.fields)
    {
        auto actual_it = std::find_if(actual_fields.begin(), actual_fields.end(),
                                      [&](const auto& item) { return item.first == field.name; });
        if (actual_it == actual_fields.end()) continue;
        auto pattern = from_type_node(field.type_annot.get(), generic_env.get());
        bind_typevars(pattern, actual_it->second, binds);
    }

    auto it = binds.find(param_name);
    return it == binds.end() ? TypeInfo::unknown() : it->second;
}

TypeInfo TypeChecker::resolve_type_annotation(const ast::Node* node, const TypeInfo& actual,
                                              TypeEnv& env, SourceSpan span, bool allow_fresh_holes)
{
    if (!node) return TypeInfo::unknown();
    return variant_visit<TypeInfo>(
        node->data,
        overloads{
            [&]<typename T0>(const T0& d) -> TypeInfo
            {
                using T = std::decay_t<T0>;
                if constexpr (std::is_same_v<T, InferTypeExpr>)
                {
                    if (!actual.is_unknown()) return actual;
                    if (allow_fresh_holes) return fresh_type_var();
                    _diag.error(span,
                                "cannot infer type for '_' without a value or contextual type");
                    return TypeInfo::unknown();
                }
                if constexpr (std::is_same_v<T, NamedTypeExpr>)
                {
                    if (d.args.empty()) return from_type_node(node, &env);
                    const auto* def_ptr = lookup_generic_struct(d.name, env);
                    if (!def_ptr) return from_type_node(node, &env);
                    const auto& def = *def_ptr;
                    if (d.args.size() != def.param_names.size())
                    {
                        _diag.error(span, "generic struct '" + d.name + "' expects " +
                                              std::to_string(def.param_names.size()) +
                                              " type arguments, got " +
                                              std::to_string(d.args.size()));
                        return TypeInfo::unknown();
                    }
                    std::vector<TypeInfo> args;
                    args.reserve(d.args.size());
                    for (std::size_t i = 0; i < d.args.size(); ++i)
                    {
                        TypeInfo arg_actual = TypeInfo::unknown();
                        if (contains_infer_hole(d.args[i].get()))
                        {
                            arg_actual =
                                infer_generic_arg_from_actual(def, def.param_names[i], actual, env);
                        }
                        args.push_back(resolve_type_annotation(d.args[i].get(), arg_actual, env,
                                                               d.args[i] ? d.args[i]->span : span,
                                                               allow_fresh_holes));
                    }
                    if (auto inst = instantiate_generic_struct(def, args, env)) return *inst;
                    return TypeInfo::unknown();
                }
                if constexpr (std::is_same_v<T, OptTypeExpr>)
                {
                    TypeInfo inner_actual =
                        actual.is_optional() ? actual.inner() : TypeInfo::unknown();
                    return TypeInfo::optional(resolve_type_annotation(
                        d.inner.get(), inner_actual, env, span, allow_fresh_holes));
                }
                if constexpr (std::is_same_v<T, ThrowTypeExpr>)
                {
                    TypeInfo value_actual =
                        actual.is_throwable() ? actual.left() : TypeInfo::unknown();
                    TypeInfo error_actual =
                        actual.is_throwable() ? actual.right() : TypeInfo::unknown();
                    return TypeInfo::throwable(
                        resolve_type_annotation(d.value_type.get(), value_actual, env, span,
                                                allow_fresh_holes),
                        resolve_type_annotation(d.error_type.get(), error_actual, env, span,
                                                allow_fresh_holes));
                }
                if constexpr (std::is_same_v<T, AsyncTypeExpr>)
                {
                    TypeInfo inner_actual = actual.kind() == TypeInfo::Kind::Async
                                                ? actual.inner()
                                                : TypeInfo::unknown();
                    return TypeInfo::async_(resolve_type_annotation(d.inner.get(), inner_actual,
                                                                    env, span, allow_fresh_holes));
                }
                if constexpr (std::is_same_v<T, MutTypeExpr>)
                {
                    TypeInfo inner_actual = actual.is_mut() ? actual.inner() : actual;
                    return TypeInfo::mut_(resolve_type_annotation(d.inner.get(), inner_actual, env,
                                                                  span, allow_fresh_holes));
                }
                if constexpr (std::is_same_v<T, RefTypeExpr>)
                {
                    TypeInfo inner_actual = actual.is_ref() ? actual.inner() : actual;
                    return TypeInfo::ref_(resolve_type_annotation(d.inner.get(), inner_actual, env,
                                                                  span, allow_fresh_holes));
                }
                if constexpr (std::is_same_v<T, PackTypeExpr>)
                {
                    TypeInfo inner_actual = TypeInfo::unknown();
                    if (actual.kind() == TypeInfo::Kind::Pack)
                    {
                        inner_actual = actual.inner();
                    }
                    else if (actual.kind() == TypeInfo::Kind::Positional &&
                             !actual.type_list().empty())
                    {
                        inner_actual = actual.type_list().front();
                    }
                    return TypeInfo::pack(resolve_type_annotation(d.inner.get(), inner_actual, env,
                                                                  span, allow_fresh_holes));
                }
                if constexpr (std::is_same_v<T, OwnedTypeExpr>)
                {
                    TypeInfo inner_actual =
                        actual.kind() == TypeInfo::Kind::Owned ? actual.inner() : actual;
                    return TypeInfo::owned_(resolve_type_annotation(d.inner.get(), inner_actual,
                                                                    env, span, allow_fresh_holes));
                }
                if constexpr (std::is_same_v<T, SharedTypeExpr>)
                {
                    TypeInfo inner_actual =
                        actual.kind() == TypeInfo::Kind::Shared ? actual.inner() : actual;
                    return TypeInfo::shared_(resolve_type_annotation(d.inner.get(), inner_actual,
                                                                     env, span, allow_fresh_holes));
                }
                if constexpr (std::is_same_v<T, WeakTypeExpr>)
                {
                    TypeInfo inner_actual =
                        actual.kind() == TypeInfo::Kind::Weak ? actual.inner() : actual;
                    return TypeInfo::weak_(resolve_type_annotation(d.inner.get(), inner_actual, env,
                                                                   span, allow_fresh_holes));
                }
                if constexpr (std::is_same_v<T, UnionTypeExpr>)
                {
                    TypeInfo left_actual = actual.is_union() ? actual.left() : TypeInfo::unknown();
                    TypeInfo right_actual =
                        actual.is_union() ? actual.right() : TypeInfo::unknown();
                    return TypeInfo::union_(resolve_type_annotation(d.left.get(), left_actual, env,
                                                                    span, allow_fresh_holes),
                                            resolve_type_annotation(d.right.get(), right_actual,
                                                                    env, span, allow_fresh_holes));
                }
                if constexpr (std::is_same_v<T, FuncTypeExpr>)
                {
                    std::vector<TypeInfo> params;
                    const auto& actual_params = actual.kind() == TypeInfo::Kind::Func
                                                    ? actual.type_list()
                                                    : std::vector<TypeInfo>{};
                    params.reserve(d.params.size());
                    for (std::size_t i = 0; i < d.params.size(); ++i)
                    {
                        TypeInfo param_actual =
                            i < actual_params.size() ? actual_params[i] : TypeInfo::unknown();
                        params.push_back(resolve_type_annotation(
                            d.params[i].get(), param_actual, env,
                            d.params[i] ? d.params[i]->span : span, allow_fresh_holes));
                    }
                    TypeInfo ret_actual = actual.kind() == TypeInfo::Kind::Func
                                              ? actual.ret_type()
                                              : TypeInfo::unknown();
                    return TypeInfo::func(std::move(params),
                                          resolve_type_annotation(d.ret.get(), ret_actual, env,
                                                                  span, allow_fresh_holes));
                }
                if constexpr (std::is_same_v<T, PositionalTypeExpr>)
                {
                    std::vector<TypeInfo> elems;
                    const auto& actual_elems = actual.kind() == TypeInfo::Kind::Positional
                                                   ? actual.type_list()
                                                   : std::vector<TypeInfo>{};
                    elems.reserve(d.elements.size());
                    for (std::size_t i = 0; i < d.elements.size(); ++i)
                    {
                        TypeInfo elem_actual =
                            i < actual_elems.size() ? actual_elems[i] : TypeInfo::unknown();
                        elems.push_back(resolve_type_annotation(
                            d.elements[i].get(), elem_actual, env,
                            d.elements[i] ? d.elements[i]->span : span, allow_fresh_holes));
                    }
                    return TypeInfo::positional(std::move(elems));
                }
                if constexpr (std::is_same_v<T, DictTypeExpr>)
                {
                    TypeInfo key_actual =
                        actual.kind() == TypeInfo::Kind::Dict ? actual.left() : TypeInfo::unknown();
                    TypeInfo val_actual = actual.kind() == TypeInfo::Kind::Dict
                                              ? actual.right()
                                              : TypeInfo::unknown();
                    return TypeInfo::dict(resolve_type_annotation(d.key.get(), key_actual, env,
                                                                  span, allow_fresh_holes),
                                          resolve_type_annotation(d.val.get(), val_actual, env,
                                                                  span, allow_fresh_holes));
                }
                return from_type_node(node, &env);
            }});
}

std::string TypeChecker::type_expr_key(const ast::Node* node) const
{
    return from_type_node(node, nullptr).to_string();
}

TypeInfo TypeChecker::fresh_type_var()
{
    return TypeInfo::typevar("T" + std::to_string(_typevar_counter++));
}

TypeInfo TypeChecker::signature_from_func(const ast::FuncExpr& d, TypeEnv& env)
{
    auto generic_env = TypeEnv::make_child(env.shared_from_this());
    if (d.type_params && d.type_params->is<GenericTypeParams>())
    {
        const auto& g = d.type_params->get<GenericTypeParams>();
        for (const auto& tp : g.params)
        {
            generic_env->define(tp.name, fresh_type_var());
        }
    }

    std::vector<TypeInfo> params;
    params.reserve(d.params.size());
    for (const auto& p : d.params)
    {
        TypeInfo param_type = from_type_node(p.type_annot.get(), generic_env.get());
        if (p.is_ref && param_type.is_ref())
        {
            param_type = param_type.inner();
        }
        params.push_back(std::move(param_type));
    }
    return TypeInfo::func(std::move(params),
                          from_type_node(d.return_type.get(), generic_env.get()));
}

TypeInfo
TypeChecker::substitute_typevars(const TypeInfo& t,
                                 const std::unordered_map<std::string, TypeInfo>& binds) const
{
    using K = TypeInfo::Kind;
    if (t.is_typevar())
    {
        auto it = binds.find(t.type_name());
        return it == binds.end() ? t : it->second;
    }
    switch (t.kind())
    {
        case K::Optional:
            return TypeInfo::optional(substitute_typevars(t.inner(), binds));
        case K::Throwable:
            return TypeInfo::throwable(substitute_typevars(t.left(), binds),
                                       substitute_typevars(t.right(), binds));
        case K::Async:
            return TypeInfo::async_(substitute_typevars(t.inner(), binds));
        case K::Mut:
            return TypeInfo::mut_(substitute_typevars(t.inner(), binds));
        case K::Ref:
            return TypeInfo::ref_(substitute_typevars(t.inner(), binds));
        case K::Pack:
            return TypeInfo::pack(substitute_typevars(t.inner(), binds));
        case K::Owned:
            return TypeInfo::owned_(substitute_typevars(t.inner(), binds));
        case K::Shared:
            return TypeInfo::shared_(substitute_typevars(t.inner(), binds));
        case K::Weak:
            return TypeInfo::weak_(substitute_typevars(t.inner(), binds));
        case K::Union:
            return TypeInfo::union_(substitute_typevars(t.left(), binds),
                                    substitute_typevars(t.right(), binds));
        case K::Dict:
            return TypeInfo::dict(substitute_typevars(t.left(), binds),
                                  substitute_typevars(t.right(), binds));
        case K::Func:
        {
            std::vector<TypeInfo> ps;
            ps.reserve(t.type_list().size());
            for (const auto& p : t.type_list()) ps.push_back(substitute_typevars(p, binds));
            return TypeInfo::func(std::move(ps), substitute_typevars(t.ret_type(), binds));
        }
        default:
            return t;
    }
}

void TypeChecker::bind_typevars(const TypeInfo& pattern, const TypeInfo& actual,
                                std::unordered_map<std::string, TypeInfo>& binds) const
{
    if (pattern.is_typevar())
    {
        auto it = binds.find(pattern.type_name());
        if (it == binds.end())
        {
            binds.insert_or_assign(pattern.type_name(), actual);
        }
        return;
    }

    if (pattern.kind() != actual.kind())
    {
        if (pattern.kind() == TypeInfo::Kind::Pack && actual.kind() == TypeInfo::Kind::Positional)
        {
            for (const auto& elem : actual.type_list())
            {
                bind_typevars(pattern.inner(), elem, binds);
            }
        }
        return;
    }

    switch (pattern.kind())
    {
        case TypeInfo::Kind::Optional:
        case TypeInfo::Kind::Async:
        case TypeInfo::Kind::Mut:
        case TypeInfo::Kind::Ref:
        case TypeInfo::Kind::Pack:
        case TypeInfo::Kind::Owned:
        case TypeInfo::Kind::Shared:
        case TypeInfo::Kind::Weak:
            bind_typevars(pattern.inner(), actual.inner(), binds);
            return;
        case TypeInfo::Kind::Union:
        case TypeInfo::Kind::Throwable:
        case TypeInfo::Kind::Dict:
            bind_typevars(pattern.left(), actual.left(), binds);
            bind_typevars(pattern.right(), actual.right(), binds);
            return;
        case TypeInfo::Kind::Func:
        {
            const auto& ps1 = pattern.type_list();
            const auto& ps2 = actual.type_list();
            for (std::size_t i = 0; i < ps1.size() && i < ps2.size(); ++i)
            {
                bind_typevars(ps1[i], ps2[i], binds);
            }
            bind_typevars(pattern.ret_type(), actual.ret_type(), binds);
            return;
        }
        default:
            return;
    }
}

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
        // Minimal support: pick lhs name for now.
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

// ── satisfies_predicate — does concrete `from` satisfy a trait predicate? ──────
bool TypeChecker::satisfies_predicate(const TypeInfo& from, const TypeInfo& pred) const
{
    // Gradual typing: Unknown / TypeVar satisfy any predicate.
    if (from.is_unknown() || from.is_typevar()) return true;
    // Strip storage / mutability wrappers off the value type.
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
            // A concrete type used in predicate position — e.g. the operand of
            // `~` in `Numeric & ~Float` — is a type-identity test.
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

// ── is_assignable — gradual typing ────────────────────────────────────────────
bool TypeChecker::is_assignable(const TypeInfo& from, const TypeInfo& to) const
{
    // Unknown is compatible with everything (gradual typing)
    if (from.is_unknown() || to.is_unknown()) return true;
    if (from.is_typevar() || to.is_typevar()) return true;
    // Never is assignable to anything
    if (from.is_never()) return true;
    // Predicate target: value must satisfy the trait predicate.
    if (to.is_predicate()) return satisfies_predicate(from, to);
    // Exact match
    if (from == to) return true;
    // Nil is assignable to T?
    if (from.is_nil() && to.is_optional()) return true;
    // T is assignable to T?
    if (to.is_optional() && is_assignable(from, to.inner())) return true;
    // T is assignable to T|U  or  U|T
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
    // Throwable value: T?E — assignable if value side matches
    if (to.is_throwable() && is_assignable(from, to.left())) return true;
    // Positional tuple/list literals are assignable to homogeneous pack annotations
    // when every element matches the inferred pack element type.
    if (to.kind() == TypeInfo::Kind::Pack && from.kind() == TypeInfo::Kind::Positional)
    {
        for (const auto& elem : from.type_list())
        {
            if (!is_assignable(elem, to.inner())) return false;
        }
        return true;
    }
    // async T — `async` propagates implicitly (Docs/LANGUAGE_TYPE.md §4.4):
    // a plain value of type T is assignable to `async T`.
    if (to.kind() == TypeInfo::Kind::Async && is_assignable(from, to.inner())) return true;
    // Ownership qualifiers wrap implicitly (Docs/LANGUAGE_TYPE.md §4.5): a value of
    // type T may initialize an `owned`/`shared`/`weak` binding of T.  An
    // existing reference of any ownership mode may also re-bind to another.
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
    // Strip Mut wrapper on target
    if (to.is_mut() && is_assignable(from, to.inner())) return true;
    // Named type vs primitive aliases
    if (from.kind() == TypeInfo::Kind::Named && to.kind() == TypeInfo::Kind::Named)
        return from.type_name() == to.type_name();
    // Int/Float numeric widening
    if (from.kind() == TypeInfo::Kind::Int && to.kind() == TypeInfo::Kind::Float) return true;
    return false;
}

bool TypeChecker::union_contains(const TypeInfo& union_ty, const TypeInfo& ty) const
{
    if (!union_ty.is_union()) return is_assignable(ty, union_ty);
    return union_contains(union_ty.left(), ty) || union_contains(union_ty.right(), ty);
}

// ── check_type_positions — concrete vs predicate enforcement (LANGUAGE_TYPE §1/§12) ─
void TypeChecker::check_type_positions(const ast::Node* node, bool storage, bool outermost,
                                       bool allow_infer_hole)
{
    if (!node) return;
    variant_visit<void>(
        node->data,
        overloads{
            [&](const auto& d)
            {
                using T = std::decay_t<decltype(d)>;

                if constexpr (std::is_same_v<T, NamedTypeExpr>)
                {
                    if (storage && (is_known_trait(d.name) || _trait_aliases.contains(d.name)))
                    {
                        _diag.error(
                            node->span,
                            "trait type '" + d.name +
                                "' is not allowed in a storage position "
                                "(struct/tuple field, dict key/value) — use a concrete type");
                    }
                }
                else if constexpr (std::is_same_v<T, AnyTypeExpr>)
                {
                    if (storage)
                    {
                        _diag.error(node->span, "'any Trait' is a predicate type and not allowed "
                                                "in a storage position");
                    }
                    check_type_positions(d.trait.get(), false, false, allow_infer_hole);
                }
                else if constexpr (std::is_same_v<T, SomeTypeExpr>)
                {
                    if (storage)
                    {
                        _diag.error(node->span,
                                    "bare 'some Trait' is not allowed in a storage position — "
                                    "wrap it in owned/shared/weak");
                    }
                    check_type_positions(d.trait.get(), false, false, allow_infer_hole);
                }
                else if constexpr (std::is_same_v<T, TraitAndExpr>)
                {
                    if (storage)
                    {
                        _diag.error(node->span, "trait combinator '&' is a predicate type and not "
                                                "allowed in a storage position");
                    }
                    check_type_positions(d.left.get(), false, false, allow_infer_hole);
                    check_type_positions(d.right.get(), false, false, allow_infer_hole);
                }
                else if constexpr (std::is_same_v<T, TraitNotExpr>)
                {
                    if (storage)
                    {
                        _diag.error(node->span, "trait complement '~' is a predicate type and not "
                                                "allowed in a storage position");
                    }
                    check_type_positions(d.inner.get(), false, false, allow_infer_hole);
                }
                else if constexpr (std::is_same_v<T, InferTypeExpr>)
                {
                    if (storage && !allow_infer_hole)
                    {
                        _diag.error(node->span,
                                    "type inference hole '_' is not allowed in a storage position");
                    }
                }
                else if constexpr (std::is_same_v<T, AsyncTypeExpr>)
                {
                    // Docs/LANGUAGE_TYPE.md §4.4: `async` must be the outermost qualifier.
                    if (!outermost)
                    {
                        _diag.error(node->span,
                                    "'async' must be the outermost qualifier of a type");
                    }
                    check_type_positions(d.inner.get(), storage, false, allow_infer_hole);
                }
                else if constexpr (std::is_same_v<T, OwnedTypeExpr> ||
                                   std::is_same_v<T, SharedTypeExpr> ||
                                   std::is_same_v<T, WeakTypeExpr>)
                {
                    // owned/shared/weak may legally wrap a `some Trait` even in storage.
                    if (storage && d.inner && d.inner->template is<SomeTypeExpr>())
                    {
                        const auto& dn = d.inner->template get<SomeTypeExpr>();
                        check_type_positions(dn.trait.get(), false, false, allow_infer_hole);
                    }
                    else
                    {
                        check_type_positions(d.inner.get(), storage, false, allow_infer_hole);
                    }
                }
                else if constexpr (std::is_same_v<T, OptTypeExpr> ||
                                   std::is_same_v<T, MutTypeExpr> || std::is_same_v<T, RefTypeExpr>)
                {
                    check_type_positions(d.inner.get(), storage, false, allow_infer_hole);
                }
                else if constexpr (std::is_same_v<T, PackTypeExpr>)
                {
                    check_type_positions(d.inner.get(), storage, true, allow_infer_hole);
                }
                else if constexpr (std::is_same_v<T, UnionTypeExpr>)
                {
                    check_type_positions(d.left.get(), storage, false, allow_infer_hole);
                    check_type_positions(d.right.get(), storage, false, allow_infer_hole);
                }
                else if constexpr (std::is_same_v<T, ThrowTypeExpr>)
                {
                    check_type_positions(d.value_type.get(), storage, false, allow_infer_hole);
                    check_type_positions(d.error_type.get(), storage, false, allow_infer_hole);
                }
                else if constexpr (std::is_same_v<T, DictTypeExpr>)
                {
                    // Dict key/value reject predicate types as storage, but `_` is
                    // legal in annotation context and resolved from the RHS.
                    check_type_positions(d.key.get(), true, true, !storage);
                    check_type_positions(d.val.get(), true, true, !storage);
                }
                else if constexpr (std::is_same_v<T, FuncTypeExpr>)
                {
                    // Function parameter/return are annotation positions & fresh contexts.
                    for (const auto& p : d.params)
                        check_type_positions(p.get(), false, true, allow_infer_hole);
                    check_type_positions(d.ret.get(), false, true, allow_infer_hole);
                }
                else if constexpr (std::is_same_v<T, PositionalTypeExpr>)
                {
                    for (const auto& elem : d.elements)
                    {
                        check_type_positions(elem.get(), storage, true, allow_infer_hole);
                    }
                }
                else if constexpr (std::is_same_v<T, NamedTupleTypeExpr>)
                {
                    for (const auto& f : d.fields)
                    {
                        check_type_positions(f.type_annot.get(), storage, true, allow_infer_hole);
                    }
                }
            }});
}

// ── instantiate_generic_struct — explicit instantiation (LANGUAGE_TYPE §9) ────
std::optional<TypeInfo> TypeChecker::instantiate_generic_struct(const GenericStructDef& def,
                                                                const std::vector<TypeInfo>& args,
                                                                const TypeEnv& env) const
{
    if (args.size() != def.param_names.size()) return std::nullopt;
    // Bind each generic parameter name to its concrete type argument, then
    // resolve the field types against that environment.
    auto inst_env = TypeEnv::make_child(std::const_pointer_cast<TypeEnv>(env.shared_from_this()));
    for (std::size_t i = 0; i < def.param_names.size(); ++i)
    {
        inst_env->define(def.param_names[i], args[i]);
    }
    std::vector<std::pair<std::string, TypeInfo>> fields;
    if (def.fields)
    {
        fields.reserve(def.fields->size());
        for (const auto& f : *def.fields)
        {
            fields.emplace_back(f.name, from_type_node(f.type_annot.get(), inst_env.get()));
        }
    }
    return TypeInfo::named_tuple(std::move(fields));
}

// ── collect_where_atoms — flatten a where boolean into per-tv trait atoms ─────
void TypeChecker::collect_where_atoms(
    const ast::Node* expr, const std::unordered_map<std::string, std::string>& param_to_tv,
    bool negated)
{
    if (!expr) return;
    variant_visit<void>(
        expr->data,
        overloads{
            [&](BinExpr const& bin_expr)
            {
                if (bin_expr.op == "and")
                {
                    collect_where_atoms(bin_expr.left.get(), param_to_tv, negated);
                    collect_where_atoms(bin_expr.right.get(), param_to_tv, negated);
                }
                else if (bin_expr.op == "!=" || bin_expr.op == "==" || bin_expr.op == "=")
                {
                    if (bin_expr.left && bin_expr.left->is<Ident>() && bin_expr.right &&
                        bin_expr.right->is<Ident>())
                    {
                        auto const& left_name = bin_expr.left->get<Ident>().name;
                        auto const& right_name = bin_expr.right->get<Ident>().name;
                        if (param_to_tv.contains(left_name) && param_to_tv.contains(right_name))
                        {
                            auto const condition =
                                negated ? bin_expr.op == "!=" : bin_expr.op != "!=";
                            _typevar_relations.emplace_back(param_to_tv.at(left_name),
                                                            param_to_tv.at(right_name), condition);
                        }
                    }
                }
                else if (bin_expr.op == "or")
                {
                    auto branches = where_to_dnf(expr, param_to_tv, negated);
                    if (!branches.empty())
                    {
                        _typevar_disjunctions.emplace_back(std::move(branches));
                    }
                }
            },
            [&](UnExpr const& un_expr)
            {
                if (un_expr.op == "not")
                {
                    collect_where_atoms(un_expr.operand.get(), param_to_tv, !negated);
                }
            },
            [&](IsExpr const& is_expr)
            {
                auto const& left_name = is_expr.expr->get<Ident>().name;
                if (param_to_tv.contains(left_name))
                {
                    auto const& trait = from_type_node(is_expr.type_expr.get(), nullptr);
                    auto const& right_name = name_of_type(trait);
                    if (!right_name.empty())
                    {
                        _typevar_constraints[param_to_tv.at(left_name)].emplace_back(right_name,
                                                                                     negated);
                    }
                }
            },
            [](auto&) {}});
}

// ── where_to_dnf — normalize a where sub-expression to disjunctive normal form ─
std::vector<std::vector<TypeChecker::WhereLiteral>>
TypeChecker::where_to_dnf(const ast::Node* expr,
                          const std::unordered_map<std::string, std::string>& param_to_tv,
                          bool negated) const
{
    if (!expr) return {};
    using ReturnType = std::vector<std::vector<TypeChecker::WhereLiteral>>;
    return variant_visit<ReturnType>(
        expr->data,
        overloads{[&](BinExpr const& bin_expr) -> ReturnType
                  {
                      if (bin_expr.op == "and" || bin_expr.op == "or")
                      {
                          auto lhs = where_to_dnf(bin_expr.left.get(), param_to_tv, negated);
                          auto rhs = where_to_dnf(bin_expr.right.get(), param_to_tv, negated);
                          // De Morgan: `not` swaps the roles of `and` and `or`.
                          auto const condition = bin_expr.op == "and" ? !negated : negated;
                          if (condition)
                          {
                              // Cross-product
                              if (lhs.empty()) return rhs;
                              if (rhs.empty()) return lhs;

                              ReturnType out;
                              for (auto const& l : lhs)
                              {
                                  for (auto const& r : rhs)
                                  {
                                      std::vector<WhereLiteral> branch = l;
                                      branch.insert(branch.end(), r.begin(), r.end());
                                      out.emplace_back(std::move(branch));
                                  }
                              }
                              return out;
                          }
                          lhs.insert(lhs.end(), rhs.begin(), rhs.end());
                          return lhs;
                      }
                      if (bin_expr.op == "!=" || bin_expr.op == "==" || bin_expr.op == "=")
                      {
                          if (bin_expr.left && bin_expr.left->is<Ident>() && bin_expr.right &&
                              bin_expr.right->is<Ident>())
                          {
                              auto a = param_to_tv.at(bin_expr.left->get<Ident>().name);
                              auto b = param_to_tv.at(bin_expr.right->get<Ident>().name);
                              auto const condition =
                                  negated ? bin_expr.op == "!=" : bin_expr.op != "!=";

                              WhereLiteral lit;
                              lit.is_relation = true;
                              lit.a = a;
                              lit.b = b;
                              lit.must_be_equal = condition;
                              return {{lit}};
                          }
                      }
                      return {};
                  },
                  [&](UnExpr const& un_expr) -> ReturnType
                  {
                      if (un_expr.op == "not")
                      {
                          return where_to_dnf(un_expr.operand.get(), param_to_tv, !negated);
                      }
                      return {};
                  },
                  [&](IsExpr const& is_expr) -> ReturnType
                  {
                      if (is_expr.expr && is_expr.expr->is<Ident>())
                      {
                          auto const& left_name = is_expr.expr->get<Ident>().name;
                          auto const& right_name =
                              name_of_type(from_type_node(is_expr.type_expr.get(), nullptr));
                          if (!right_name.empty())
                          {
                              WhereLiteral lit;
                              lit.tv = param_to_tv.at(left_name);
                              lit.trait = right_name;
                              lit.negated = negated;
                              return {{lit}};
                          }
                      }
                      return {};
                  },
                  [](auto const&) -> ReturnType { return ReturnType{}; }});
}

// ── eval_where_literal — tri-state evaluation against resolved bindings ───────
TypeChecker::LitState
TypeChecker::eval_where_literal(const WhereLiteral& lit,
                                const std::unordered_map<std::string, TypeInfo>& binds) const
{
    if (lit.is_relation)
    {
        auto ai = binds.find(lit.a);
        auto bi = binds.find(lit.b);
        if (ai == binds.end() || bi == binds.end()) return LitState::Unknown;
        bool equal = ai->second.to_string() == bi->second.to_string();
        bool holds = lit.must_be_equal ? equal : !equal;
        return holds ? LitState::Hold : LitState::Fail;
    }
    auto it = binds.find(lit.tv);
    if (it == binds.end()) return LitState::Unknown;
    const auto& actual = it->second;
    bool holds = is_known_trait(lit.trait) ? type_implements_trait(actual, lit.trait)
                                           : (name_of_type(actual) == lit.trait);
    if (lit.negated) holds = !holds;
    return holds ? LitState::Hold : LitState::Fail;
}

// ── Main inference dispatch ───────────────────────────────────────────────────
TypeInfo TypeChecker::infer(const ast::Node& node, TypeEnv& env)
{
    return variant_visit<TypeInfo>(
        node.data,
        overloads{
            [](const IntLit&) { return TypeInfo::int_(); },
            [](const FloatLit&) { return TypeInfo::float_(); },
            [](const BoolLit&) { return TypeInfo::bool_(); },
            [](const NilLit&) { return TypeInfo::nil(); },
            [](const EmptyLit&) { return TypeInfo::positional({}); },
            [](const StringLit&) { return TypeInfo::string_(); },
            [](const PathLit&) { return TypeInfo::path(); },
            [](const EnvVar&) { return TypeInfo::optional(TypeInfo::string_()); },
            [&](const Ident& d) -> TypeInfo
            {
                if (auto t = env.lookup(d.name))
                {
                    if (_in_pack_broadcast && t->kind() == TypeInfo::Kind::Pack)
                    {
                        _pack_broadcast_used_pack = true;
                        return t->inner();
                    }
                    if (_in_pack_broadcast && t->kind() == TypeInfo::Kind::Positional)
                    {
                        _pack_broadcast_used_pack = true;
                        const auto& elems = t->type_list();
                        if (elems.empty())
                        {
                            return TypeInfo::unknown();
                        }
                        for (const auto& elem : elems)
                        {
                            if (elem != elems.front())
                            {
                                return TypeInfo::unknown();
                            }
                        }
                        return elems.front();
                    }
                    if (env.is_type_binding(d.name))
                    {
                        return TypeInfo::type_value(read_type(*t));
                    }
                    return read_type(*t);
                }
                return TypeInfo::unknown();
            },
            [&](const LetDecl& d)
            {
                check_let_decl(d, env);
                return TypeInfo::nil();
            },
            [&](const ExportDecl& d)
            {
                if (d.inner)
                {
                    return infer(*d.inner, env);
                }
                return TypeInfo::nil();
            },
            [](const ModuleDecl&) { return TypeInfo::nil(); },
            [&](const ImportDecl& d)
            {
                if (!d.alias.empty())
                {
                    if (env.contains_local(d.alias) || _user_declared_traits.contains(d.alias) ||
                        _trait_aliases.contains(d.alias))
                    {
                        _diag.error(SourceSpan{},
                                    "import conflicts with existing binding '" + d.alias + "'");
                    }
                    _entities.define_value(env, d.alias, TypeInfo::unknown());
                }

                if (_module_reg)
                {
                    auto load_module_metadata =
                        [&](const std::string& requested_path) -> ModuleRegistry::ModuleInfo*
                    {
                        if (auto* found = _module_reg->find(requested_path))
                        {
                            if (found->loading || found->loaded || !found->exports.empty())
                            {
                                return found;
                            }
                        }

                        auto* placeholder = _module_reg->reserve_module(requested_path);
                        for (const auto& file_path :
                             _module_reg->resolve_candidates(requested_path))
                        {
                            std::string err;
                            auto sm = SourceManager::from_file(file_path, &err);
                            if (!err.empty()) continue;

                            Lexer sub_lex{sm, _diag};
                            Parser sub_parser{sub_lex, _diag};
                            auto prog = sub_parser.parse_program();
                            if (_diag.has_errors())
                            {
                                placeholder->loading = false;
                                return placeholder;
                            }
                            auto declared = declared_module_path(prog);
                            if (!declared)
                            {
                                _diag.error(SourceSpan{},
                                            "imported module file must declare module '" +
                                                requested_path + "'");
                                placeholder->loading = false;
                                return placeholder;
                            }
                            if (*declared != requested_path)
                            {
                                _diag.error(SourceSpan{}, "module declaration '" + *declared +
                                                              "' does not match import path '" +
                                                              requested_path + "'");
                                placeholder->loading = false;
                                return placeholder;
                            }

                            TypeChecker sub_checker{_diag};
                            sub_checker.set_module_registry(_module_reg);
                            (void)sub_checker.check(prog);

                            std::set<std::string> exports;
                            std::set<std::string> internals;
                            collect_exported_names(prog, exports);
                            collect_internal_names(prog, internals);
                            std::unordered_map<std::string, TypeInfo> export_types;
                            for (const auto& name : exports)
                            {
                                if (auto ty = sub_checker.checked_env()->lookup(name))
                                {
                                    export_types.emplace(name, *ty);
                                }
                            }
                            std::unordered_map<std::string, TypeInfo> internal_types;
                            for (const auto& name : internals)
                            {
                                if (auto ty = sub_checker.checked_env()->lookup(name))
                                {
                                    internal_types.emplace(name, *ty);
                                }
                            }
                            std::string package_error;
                            auto package =
                                ModuleRegistry::package_info_for_file(file_path, &package_error);
                            if (!package_error.empty())
                            {
                                _diag.error(SourceSpan{}, package_error);
                                placeholder->loading = false;
                                return placeholder;
                            }
                            _module_reg->register_module_exports(
                                requested_path, std::move(exports), std::move(export_types),
                                std::move(internals), std::move(internal_types),
                                package ? package->root : std::string{},
                                package ? package->name : std::string{},
                                package ? package->version : std::string{});
                            return _module_reg->find(requested_path);
                        }

                        placeholder->loading = false;
                        return nullptr;
                    };

                    std::string module_path = d.path;
                    std::string import_symbol = d.symbol;
                    auto* info = load_module_metadata(module_path);
                    if (!info && import_symbol.empty() && !d.is_wildcard)
                    {
                        auto dot = d.path.rfind('.');
                        if (dot != std::string::npos && dot > 0 && dot + 1 < d.path.size())
                        {
                            std::string candidate_module = d.path.substr(0, dot);
                            std::string candidate_symbol = d.path.substr(dot + 1);
                            if (auto* split_info = load_module_metadata(candidate_module))
                            {
                                module_path = std::move(candidate_module);
                                import_symbol = std::move(candidate_symbol);
                                info = split_info;
                            }
                        }
                    }

                    if (!info)
                    {
                        return TypeInfo::nil();
                    }

                    auto define_import_name = [&](const std::string& name, TypeInfo type)
                    {
                        bool self_alias_placeholder = !d.alias.empty() && name == d.alias;
                        if ((env.contains_local(name) && !self_alias_placeholder) ||
                            _user_declared_traits.contains(name) || _trait_aliases.contains(name))
                        {
                            _diag.error(SourceSpan{},
                                        "import conflicts with existing binding '" + name + "'");
                        }
                        _entities.define_value(env, name, std::move(type));
                    };

                    auto imported_type = [&](const std::string& exported_name) -> TypeInfo
                    {
                        auto it = info->export_types.find(exported_name);
                        if (it != info->export_types.end()) return it->second;
                        auto internal_it = info->internal_types.find(exported_name);
                        return internal_it == info->internal_types.end() ? TypeInfo::unknown()
                                                                         : internal_it->second;
                    };
                    bool same_package_internal =
                        !info->package_root.empty() &&
                        info->package_root == _module_reg->current_package_root();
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

                    if (info && !import_symbol.empty())
                    {
                        if (is_visible_import(import_symbol))
                        {
                            define_import_name(d.alias.empty() ? import_symbol : d.alias,
                                               imported_type(import_symbol));
                        }
                        else
                        {
                            _diag.error(SourceSpan{}, "imported symbol '" + import_symbol +
                                                          "' is not exported by module '" +
                                                          module_path + "'");
                        }
                    }
                    else if (info && d.is_wildcard)
                    {
                        for (const auto& name : visible_names())
                        {
                            define_import_name(name, imported_type(name));
                        }
                    }
                    else if (info && d.alias.empty())
                    {
                        for (const auto& name : visible_names())
                        {
                            define_import_name(name, imported_type(name));
                        }
                    }
                    else if (info)
                    {
                        std::vector<std::pair<std::string, TypeInfo>> fields;
                        for (const auto& name : visible_names())
                        {
                            fields.emplace_back(name, imported_type(name));
                        }
                        define_import_name(d.alias, TypeInfo::named_tuple(std::move(fields)));
                    }
                }
                return TypeInfo::nil();
            },
            [&](const TraitDecl& d)
            {
                if (env.contains_local(d.name) || _user_declared_traits.contains(d.name) ||
                    _trait_aliases.contains(d.name))
                {
                    _diag.error(d.type_params ? d.type_params->span : SourceSpan{},
                                "duplicate binding '" + d.name + "'");
                }
                _entities.define_trait(d.name);
                _user_declared_traits.insert(d.name);
                auto trait_env = TypeEnv::make_child(env.shared_from_this());
                if (d.type_params && d.type_params->template is<GenericTypeParams>())
                {
                    const auto& g = d.type_params->template get<GenericTypeParams>();
                    for (const auto& tp : g.params)
                    {
                        _entities.define_type(*trait_env, tp.name, fresh_type_var());
                    }
                }
                for (const auto& m : d.members)
                {
                    if (m && m->template is<AssociatedTypeDecl>())
                    {
                        const auto& at = m->template get<AssociatedTypeDecl>();
                        auto resolved = from_type_node(at.type.get(), trait_env.get());
                        _trait_associated_types[d.name][at.name] = resolved;
                        _entities.define_type(*trait_env, at.name, std::move(resolved));
                    }
                }
                // Collect required method names for conformance (Docs/LANGUAGE.md §10.4).
                std::set<std::string> trait_members;
                std::set<std::string> trait_methods;
                for (const auto& m : d.members)
                {
                    if (m && m->template is<LetDecl>())
                    {
                        const auto& ld = m->template get<LetDecl>();
                        if (ld.value && ld.value->template is<FuncExpr>())
                        {
                            if (!trait_methods.insert(ld.name).second)
                            {
                                _diag.error(ld.value->span, "duplicate method '" + ld.name + "'");
                            }
                            else if (!trait_members.insert(ld.name).second)
                            {
                                _diag.error(ld.value->span,
                                            "duplicate trait member '" + ld.name + "'");
                            }
                            _entities.define_trait_method(
                                d.name, ld.name,
                                signature_from_func(ld.value->template get<FuncExpr>(),
                                                    *trait_env));
                        }
                    }
                    else if (m && m->template is<AssociatedTypeDecl>())
                    {
                        const auto& at = m->template get<AssociatedTypeDecl>();
                        if (!trait_members.insert(at.name).second)
                        {
                            _diag.error(at.type ? at.type->span : SourceSpan{},
                                        "duplicate trait member '" + at.name + "'");
                        }
                    }
                }
                // Associated types must be concrete (Docs/LANGUAGE_TYPE.md §8.5).
                for (const auto& m : d.members)
                {
                    if (m && m->template is<AssociatedTypeDecl>())
                    {
                        const auto& at = m->template get<AssociatedTypeDecl>();
                        check_type_positions(at.type.get(), /*storage=*/true);
                    }
                }
                return TypeInfo::nil();
            },
            [&](const TraitAliasDecl& d)
            {
                // `trait Name = TraitExpr` — bind a name to a trait predicate
                // (Docs/LANGUAGE_TYPE.md §6.4).  The right-hand side must be a predicate.
                if (env.contains_local(d.name) || _user_declared_traits.contains(d.name) ||
                    _trait_aliases.contains(d.name))
                {
                    _diag.error(d.type ? d.type->span : SourceSpan{},
                                "duplicate binding '" + d.name + "'");
                }
                auto resolved = from_type_node(d.type.get(), &env);
                if (!resolved.is_predicate())
                {
                    _diag.error(d.type ? d.type->span : SourceSpan{},
                                "trait alias '" + d.name + "' must name a trait expression, got " +
                                    resolved.to_string());
                }
                else
                {
                    _entities.define_trait_alias(d.name, std::move(resolved));
                }
                return TypeInfo::nil();
            },
            [&](const UseDecl& d)
            {
                if (env.contains_local(d.name) || _user_declared_traits.contains(d.name) ||
                    _trait_aliases.contains(d.name))
                {
                    _diag.error(d.replacement ? d.replacement->span : SourceSpan{},
                                "duplicate binding '" + d.name + "'");
                }
                check_type_positions(d.replacement.get(), /*storage=*/true);
                auto resolved = from_type_node(d.replacement.get(), &env);
                _entities.define_type(env, d.name, std::move(resolved));
                return TypeInfo::nil();
            },
            [&](const AssociatedTypeDecl& d)
            {
                check_type_positions(d.type.get(), /*storage=*/true);
                return TypeInfo::nil();
            },
            [&](const ExtendDecl& d)
            {
                // Extend blocks may be generic (`extend <any Queryable C> C { ... }`).
                // Bind declared type parameters in a local scope so member
                // signatures can resolve them, then infer each member there.
                auto local = TypeEnv::make_child(env.shared_from_this());
                if (d.type_params && d.type_params->template is<GenericTypeParams>())
                {
                    const auto& g = d.type_params->template get<GenericTypeParams>();
                    for (const auto& tp : g.params)
                    {
                        auto tv = fresh_type_var();
                        _entities.define_type(*local, tp.name, tv);
                        if (tp.is_any && tp.constraint)
                        {
                            TypeInfo cty = from_type_node(tp.constraint.get(), &env);
                            auto cname = trait_constraint_name(cty);
                            if (!cname.empty())
                            {
                                _typevar_constraints[tv.type_name()].push_back({cname, false});
                            }
                            else if (cty.is_predicate())
                            {
                                _typevar_predicates[tv.type_name()].push_back(std::move(cty));
                            }
                        }
                    }
                }

                for (const auto& m : d.members)
                {
                    if (m)
                    {
                        infer(*m, *local);
                    }
                }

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
                            constrained_trait =
                                name_of_type(from_type_node(tp.constraint.get(), &env));
                        }
                    }
                }

                // Register trait conformance for concrete extensions: collect the
                // method names provided for the target type, then mark every trait
                // whose required methods are all satisfied (Docs/LANGUAGE.md §10.4).
                std::string tn = name_of_type(from_type_node(d.target_type.get(), local.get()));
                const bool is_trait_scoped =
                    !constrained_trait.empty() && !constrained_param.empty() &&
                    constrained_param == type_node_name(d.target_type.get());
                if (is_trait_scoped)
                {
                    for (const auto& m : d.members)
                    {
                        if (m && m->template is<LetDecl>())
                        {
                            const auto& ld = m->template get<LetDecl>();
                            if (ld.value && ld.value->template is<FuncExpr>())
                            {
                                _entities.define_trait_extension_method(
                                    constrained_trait, ld.name,
                                    signature_from_func(ld.value->template get<FuncExpr>(),
                                                        *local));
                            }
                        }
                    }
                    return TypeInfo::nil();
                }
                if (!tn.empty())
                {
                    for (const auto& m : d.members)
                    {
                        if (m && m->template is<LetDecl>())
                        {
                            const auto& ld = m->template get<LetDecl>();
                            if (ld.value && ld.value->template is<FuncExpr>())
                            {
                                _entities.define_method(
                                    tn, ld.name,
                                    signature_from_func(ld.value->template get<FuncExpr>(),
                                                        *local));
                            }
                        }
                    }
                    _entities.derive_trait_impls_from_methods(tn);
                }
                return TypeInfo::nil();
            },
            [&](const Decorated& d)
            {
                _diag.error(node.span,
                            "unexpanded decorator '@" + d.decorator + "' cannot be type checked");
                return TypeInfo::unknown();
            },
            [&](const MacroDecl& d)
            {
                _diag.error(node.span, "macro declaration '" + d.name +
                                           "' requires macro collection before type checking");
                return TypeInfo::unknown();
            },
            [&](const ScopedAnnot& d)
            {
                if (d.inner) return infer(*d.inner, env);
                return TypeInfo::nil();
            },
            [&](const DslBlock& d)
            {
                _diag.error(node.span, "unexpanded " +
                                           std::string{dsl_block_context_name(d.context)} +
                                           " DSL block '#" + d.plugin + "' cannot be type checked");
                return TypeInfo::unknown();
            },
            [&](const QuoteExpr&)
            {
                _diag.error(node.span, "quote expression requires static macro expansion context");
                return TypeInfo::unknown();
            },
            [&](const SpliceExpr&)
            {
                _diag.error(node.span, "splice expression requires surrounding quote context");
                return TypeInfo::unknown();
            },
            [&](const EmitExpr&)
            {
                _diag.error(node.span, "emit expression requires static macro expansion context");
                return TypeInfo::unknown();
            },
            [&](const EmitDecl&)
            {
                _diag.error(node.span, "emit declaration requires static macro expansion context");
                return TypeInfo::unknown();
            },
            [&](const Block& d) { return infer_block(d, env); },
            [&](const BinExpr& d) { return infer_binop(d, env); },
            [&](const UnExpr& d)
            {
                auto op_t = infer(*d.operand, env);
                bool async_result = false;
                if (op_t.kind() == TypeInfo::Kind::Async)
                {
                    op_t = op_t.inner();
                    async_result = true;
                }
                auto wrap_async = [&](TypeInfo ty)
                { return async_result ? TypeInfo::async_(std::move(ty)) : ty; };
                if (d.op == "not" || d.op == "Not") return wrap_async(TypeInfo::bool_());
                if (d.op == "-") return wrap_async(op_t);
                return TypeInfo::unknown();
            },
            [&](const AssignExpr& d)
            {
                check_assign(d, env);
                return TypeInfo::nil();
            },
            [&](const IfExpr& d) { return infer_if(d, env); },
            [&](const FuncExpr& d) { return infer_func(d, env); },
            [&](const StructExpr& d)
            {
                diagnose_duplicate_struct_field_names(d.fields, _diag);
                // Struct fields are storage positions — predicate types forbidden.
                for (const auto& f : d.fields)
                {
                    check_type_positions(f.type_annot.get(), /*storage=*/true);
                }
                // A struct value behaves as a structural type object: a named tuple
                // of its field types (generic params resolve to Named placeholders).
                std::vector<std::pair<std::string, TypeInfo>> fields;
                fields.reserve(d.fields.size());
                for (const auto& f : d.fields)
                {
                    fields.emplace_back(f.name, from_type_node(f.type_annot.get(), &env));
                }
                return TypeInfo::named_tuple(std::move(fields));
            },
            [&](const EnumExpr& d)
            {
                std::set<std::string> seen_cases;
                for (const auto& enum_case : d.cases)
                {
                    if (!seen_cases.insert(enum_case.name).second)
                    {
                        _diag.error(node.span, "duplicate enum case '" + enum_case.name + "'");
                    }
                    diagnose_duplicate_struct_field_names(enum_case.fields, _diag);
                    for (const auto& field : enum_case.fields)
                    {
                        check_type_positions(field.type_annot.get(), /*storage=*/true);
                    }
                }
                return TypeInfo::unknown();
            },
            [&](const CallExpr& d) { return infer_call(d, env); },
            [&](const FieldAccess& d)
            {
                TypeInfo obj_t = infer(*d.object, env);
                bool async_result = false;
                if (obj_t.kind() == TypeInfo::Kind::Async)
                {
                    obj_t = obj_t.inner();
                    async_result = true;
                }
                if (obj_t.kind() == TypeInfo::Kind::Mut || obj_t.kind() == TypeInfo::Kind::Owned ||
                    obj_t.kind() == TypeInfo::Kind::Shared || obj_t.kind() == TypeInfo::Kind::Weak)
                {
                    obj_t = obj_t.inner();
                }
                if (obj_t.kind() == TypeInfo::Kind::Ref && d.field == "value")
                {
                    TypeInfo result = obj_t.inner();
                    return async_result ? TypeInfo::async_(std::move(result)) : result;
                }
                bool optional_result = false;
                if (d.optional)
                {
                    if (obj_t.is_optional())
                    {
                        obj_t = obj_t.inner();
                        optional_result = true;
                    }
                    else if (!obj_t.is_unknown())
                    {
                        _diag.error(d.object ? d.object->span : SourceSpan{},
                                    "optional chain receiver must be optional, got " +
                                        obj_t.to_string());
                    }
                }
                else if (obj_t.is_optional())
                {
                    _diag.error(d.object ? d.object->span : SourceSpan{},
                                "field access on optional value requires '?.'");
                    obj_t = obj_t.inner();
                }
                if (auto index = field_index(d.field))
                {
                    if (obj_t.kind() == TypeInfo::Kind::Pack)
                    {
                        TypeInfo result =
                            optional_result ? TypeInfo::optional(obj_t.inner()) : obj_t.inner();
                        return async_result ? TypeInfo::async_(std::move(result)) : result;
                    }
                    if (obj_t.kind() == TypeInfo::Kind::Positional)
                    {
                        const auto& elements = obj_t.type_list();
                        if (*index < elements.size())
                        {
                            TypeInfo result = optional_result ? TypeInfo::optional(elements[*index])
                                                              : elements[*index];
                            return async_result ? TypeInfo::async_(std::move(result)) : result;
                        }
                        _diag.error(d.object ? d.object->span : SourceSpan{},
                                    "tuple index ." + d.field + " is out of bounds");
                        return TypeInfo::unknown();
                    }
                }
                if (obj_t.kind() == TypeInfo::Kind::NamedTuple)
                {
                    for (const auto& [name, ty] : obj_t.fields())
                    {
                        if (name == d.field)
                        {
                            TypeInfo result = optional_result ? TypeInfo::optional(ty) : ty;
                            return async_result ? TypeInfo::async_(std::move(result)) : result;
                        }
                    }
                }
                if (std::string tn = name_of_type(obj_t); !tn.empty())
                {
                    if (auto mt = _method_types.find(tn); mt != _method_types.end())
                    {
                        if (auto method = mt->second.find(d.field); method != mt->second.end())
                        {
                            TypeInfo result = optional_result ? TypeInfo::optional(method->second.ret_type())
                                                              : method->second.ret_type();
                            return async_result ? TypeInfo::async_(std::move(result)) : result;
                        }
                    }
                    if (auto tt = _type_traits.find(tn); tt != _type_traits.end())
                    {
                        for (const auto& trait : tt->second)
                        {
                            auto ext = _trait_extension_method_types.find(trait);
                            if (ext == _trait_extension_method_types.end()) continue;
                            if (auto method = ext->second.find(d.field); method != ext->second.end())
                            {
                                TypeInfo result = optional_result ? TypeInfo::optional(method->second.ret_type())
                                                                  : method->second.ret_type();
                                return async_result ? TypeInfo::async_(std::move(result)) : result;
                            }
                        }
                    }
                }
                if (obj_t.kind() == TypeInfo::Kind::Named && obj_t.type_name() == "IOError")
                {
                    TypeInfo result = TypeInfo::unknown();
                    if (d.field == "message") result = TypeInfo::string_();
                    else if (d.field == "code") result = TypeInfo::int_();
                    else if (d.field == "path") result = TypeInfo::optional(TypeInfo::path());
                    if (!result.is_unknown())
                    {
                        if (optional_result) result = TypeInfo::optional(std::move(result));
                        return async_result ? TypeInfo::async_(std::move(result)) : result;
                    }
                }
                return TypeInfo::unknown();
            },
            [&](const TupleLit& d) { return infer_tuple(d, env); },
            [&](const DictLit& d)
            {
                TypeInfo key_t = TypeInfo::unknown();
                TypeInfo val_t = TypeInfo::unknown();
                for (const auto& e : d.entries)
                {
                    auto kt = infer(*e.key, env);
                    auto vt = infer(*e.value, env);
                    if (key_t.is_unknown()) key_t = kt;
                    else if (!kt.is_unknown() && !is_assignable(kt, key_t))
                        key_t = TypeInfo::unknown();
                    if (val_t.is_unknown()) val_t = vt;
                    else if (!vt.is_unknown() && !is_assignable(vt, val_t))
                        val_t = TypeInfo::unknown();
                }
                return d.entries.empty() ? TypeInfo::unknown()
                                         : TypeInfo::dict(std::move(key_t), std::move(val_t));
            },
            [&](const MatchExpr& d) { return infer_match(d, env); },
            [&](const CaseClosure& d)
            {
                for (const auto& arm : d.arms)
                {
                    auto child = TypeEnv::make_child(env.shared_from_this());
                    std::set<std::string> pattern_bindings;
                    diagnose_duplicate_pattern_binding_names(arm.body.get(), _diag,
                                                             pattern_bindings);
                    check_pattern(arm.body.get(), *child);
                    if (arm.guard)
                        diagnose_guard_type(arm.guard.get(), infer(*arm.guard, *child), _diag);
                    if (arm.result) infer(*arm.result, *child);
                }
                return TypeInfo::func({TypeInfo::unknown()}, TypeInfo::unknown());
            },
            [&](const ClosureExpr& d)
            {
                auto child = TypeEnv::make_child(env.shared_from_this());
                std::vector<TypeInfo> ptypes;
                ptypes.reserve(d.params.size());
                for (const auto& p : d.params)
                {
                    auto tv = fresh_type_var();
                    child->define(p, tv);
                    ptypes.push_back(tv);
                }
                TypeInfo body_t = d.body ? infer(*d.body, *child) : TypeInfo::nil();
                return TypeInfo::func(std::move(ptypes), body_t);
            },
            [&](const PipeExpr& d)
            {
                TypeInfo left_t = infer(*d.left, env);
                auto call_result = [&](const TypeInfo& callee_t,
                                       std::vector<TypeInfo> arg_types,
                                       std::string_view callee_name = {}) -> TypeInfo
                {
                    if (callee_t.kind() != TypeInfo::Kind::Func)
                    {
                        return TypeInfo::unknown();
                    }
                    bool async_result = false;
                    for (auto& arg_t : arg_types)
                    {
                        if (arg_t.kind() == TypeInfo::Kind::Async)
                        {
                            arg_t = arg_t.inner();
                            async_result = true;
                        }
                    }
                    const auto& param_types = callee_t.type_list();
                    bool uses_default_sort_comparator = callee_name == "sort" &&
                                                        arg_types.size() == 1 &&
                                                        param_types.size() == 2;
                    if (!param_types.empty() && arg_types.size() != param_types.size() &&
                        !uses_default_sort_comparator)
                    {
                        _diag.error(d.right ? d.right->span : SourceSpan{},
                                    "wrong number of pipe arguments: expected " +
                                        std::to_string(param_types.size()) + ", got " +
                                        std::to_string(arg_types.size()));
                        return TypeInfo::unknown();
                    }
                    std::unordered_map<std::string, TypeInfo> binds;
                    for (std::size_t i = 0; i < arg_types.size() && i < param_types.size(); ++i)
                    {
                        bind_typevars(param_types[i], arg_types[i], binds);
                    }
                    for (std::size_t i = 0; i < arg_types.size() && i < param_types.size(); ++i)
                    {
                        TypeInfo expected = substitute_typevars(param_types[i], binds);
                        if (!is_assignable(arg_types[i], expected))
                        {
                            _diag.error(d.right ? d.right->span : SourceSpan{},
                                        "pipe argument " + std::to_string(i + 1) +
                                            " type mismatch: got " + arg_types[i].to_string() +
                                            ", expected " + expected.to_string());
                        }
                    }
                    TypeInfo result = substitute_typevars(callee_t.ret_type(), binds);
                    if (!async_result || result.kind() == TypeInfo::Kind::Async)
                    {
                        return result;
                    }
                    return TypeInfo::async_(std::move(result));
                };

                if (d.right && d.right->template is<Ident>())
                {
                    const auto& ident = d.right->template get<Ident>();
                    TypeInfo callee_t = infer(*d.right, env);
                    return call_result(callee_t, {left_t}, ident.name);
                }
                if (d.right && d.right->template is<CallExpr>())
                {
                    const auto& call = d.right->template get<CallExpr>();
                    TypeInfo callee_t =
                        call.callee ? infer(*call.callee, env) : TypeInfo::unknown();
                    std::string_view callee_name;
                    if (call.callee && call.callee->template is<Ident>())
                    {
                        callee_name = call.callee->template get<Ident>().name;
                    }
                    std::vector<TypeInfo> arg_types;
                    bool placed = false;
                    for (const auto& arg : call.args)
                    {
                        if (!placed && arg.value && arg.value->template is<WildcardPat>())
                        {
                            arg_types.push_back(left_t);
                            placed = true;
                        }
                        else
                        {
                            arg_types.push_back(arg.value ? infer(*arg.value, env)
                                                          : TypeInfo::unknown());
                        }
                    }
                    if (!placed)
                    {
                        arg_types.insert(arg_types.begin(), left_t);
                    }
                    return call_result(callee_t, arg_types, callee_name);
                }
                infer(*d.right, env);
                return TypeInfo::unknown();
            },
            [&](const NullCoalExpr& d)
            {
                auto lhs = infer(*d.opt, env);
                auto rhs = infer(*d.fallback, env);
                bool async_result = false;
                if (lhs.kind() == TypeInfo::Kind::Async)
                {
                    lhs = lhs.inner();
                    async_result = true;
                }
                if (rhs.kind() == TypeInfo::Kind::Async)
                {
                    rhs = rhs.inner();
                    async_result = true;
                }
                auto wrap_async = [&](TypeInfo ty)
                { return async_result ? TypeInfo::async_(std::move(ty)) : ty; };
                // T? ?? T → T
                if (lhs.is_optional())
                {
                    TypeInfo inner = lhs.inner();
                    if (!inner.is_unknown() && !rhs.is_unknown() && !is_assignable(rhs, inner))
                    {
                        _diag.error(d.fallback ? d.fallback->span : SourceSpan{},
                                    "null-coalescing fallback type mismatch: got " +
                                        rhs.to_string() + ", expected " + inner.to_string());
                    }
                    return wrap_async(inner.is_unknown() ? rhs : inner);
                }
                if (!lhs.is_unknown())
                {
                    _diag.error(d.opt ? d.opt->span : SourceSpan{},
                                "null-coalescing left operand must be optional, got " +
                                    lhs.to_string());
                }
                return wrap_async(rhs.is_unknown() ? lhs : rhs);
            },
            [&](const TryExpr& d)
            {
                auto inner = infer(*d.expr, env);
                bool async_result = false;
                if (inner.kind() == TypeInfo::Kind::Async)
                {
                    inner = inner.inner();
                    async_result = true;
                }
                auto wrap_async = [&](TypeInfo ty)
                { return async_result ? TypeInfo::async_(std::move(ty)) : ty; };
                if (!inner.is_unknown() && !inner.is_throwable())
                {
                    _diag.error(d.expr ? d.expr->span : SourceSpan{},
                                "try operand must have throwable type, got " + inner.to_string());
                }
                if (d.kind == TryKind::Optional)
                    return wrap_async(TypeInfo::optional(inner.is_throwable() ? inner.left()
                                                                               : inner));
                if (inner.is_throwable())
                {
                    if (d.kind == TryKind::Plain)
                    {
                        if (!_in_function)
                        {
                            _diag.error(d.expr ? d.expr->span : SourceSpan{},
                                        "plain try may only propagate from a function");
                        }
                        _pending_error = combine_error_types(_pending_error, inner.right());
                    }
                    return wrap_async(inner.left());
                }
                return wrap_async(inner);
            },
            [&](const CatchExpr& d)
            {
                auto inner = infer(*d.expr, env);
                bool async_result = false;
                if (inner.kind() == TypeInfo::Kind::Async)
                {
                    inner = inner.inner();
                    async_result = true;
                }
                auto wrap_async = [&](TypeInfo ty)
                { return async_result ? TypeInfo::async_(std::move(ty)) : ty; };
                if (!inner.is_unknown() && !inner.is_throwable())
                {
                    _diag.error(d.expr ? d.expr->span : SourceSpan{},
                                "catch expression must have throwable type, got " +
                                    inner.to_string());
                }
                TypeInfo result = inner.is_throwable() ? inner.left() : inner;
                std::optional<TypeInfo> remaining_error =
                    inner.is_throwable() ? std::optional<TypeInfo>{inner.right()} : std::nullopt;
                auto error_matches = [&](const TypeInfo& error, const TypeInfo& caught,
                                         const auto& self) -> bool
                {
                    if (caught.is_unknown()) return true;
                    if (error.is_union())
                        return self(error.left(), caught, self) ||
                               self(error.right(), caught, self);
                    return is_assignable(error, caught);
                };
                auto remove_caught = [&](const TypeInfo& error, const TypeInfo& caught,
                                         const auto& self) -> std::optional<TypeInfo>
                {
                    if (caught.is_unknown()) return std::nullopt;
                    if (error.is_union())
                    {
                        auto left = self(error.left(), caught, self);
                        auto right = self(error.right(), caught, self);
                        if (left && right) return combine_error_types(*left, *right);
                        if (left) return left;
                        return right;
                    }
                    if (is_assignable(error, caught)) return std::nullopt;
                    return error;
                };
                for (const auto& arm : d.arms)
                {
                    auto child = TypeEnv::make_child(env.shared_from_this());
                    TypeInfo caught =
                        arm.type_pat ? from_type_node(arm.type_pat.get(), &env)
                                     : (remaining_error ? *remaining_error : TypeInfo::unknown());
                    if (remaining_error && arm.type_pat && !caught.is_unknown() &&
                        !error_matches(*remaining_error, caught, error_matches))
                    {
                        _diag.error(arm.type_pat->span, "catch type " + caught.to_string() +
                                                            " does not handle error " +
                                                            remaining_error->to_string());
                    }
                    if (remaining_error)
                    {
                        remaining_error =
                            arm.type_pat ? remove_caught(*remaining_error, caught, remove_caught)
                                         : std::nullopt;
                    }
                    if (!arm.binding.empty())
                    {
                        child->define(arm.binding, caught);
                    }
                    if (arm.body)
                    {
                        auto arm_t = infer(*arm.body, *child);
                        if (result.is_unknown())
                        {
                            result = arm_t;
                        }
                        else if (!arm_t.is_unknown() && !is_assignable(arm_t, result))
                        {
                            _diag.error(arm.body->span, "catch handler type mismatch: got " +
                                                            arm_t.to_string() + ", expected " +
                                                            result.to_string());
                        }
                    }
                }
                if (inner.is_throwable() && remaining_error)
                    return wrap_async(TypeInfo::throwable(result, *remaining_error));
                return wrap_async(result);
            },
            [&](const AwaitExpr& d)
            {
                if (!_in_function || _current_return.kind() != TypeInfo::Kind::Async)
                {
                    _diag.error(d.expr ? d.expr->span : SourceSpan{},
                                "await may only appear in a function returning async");
                }
                auto inner = infer(*d.expr, env);
                if (inner.kind() == TypeInfo::Kind::Async) return inner.inner();
                if (inner.kind() == TypeInfo::Kind::Pack &&
                    inner.inner().kind() == TypeInfo::Kind::Async)
                {
                    return TypeInfo::pack(inner.inner().inner());
                }
                if (!inner.is_unknown())
                {
                    _diag.error(d.expr ? d.expr->span : SourceSpan{},
                                "await operand must have async type, got " + inner.to_string());
                }
                return inner;
            },
            [&](const ReturnExpr& d)
            {
                if (d.value)
                {
                    auto ret_t = infer(*d.value, env);
                    ret_t =
                        return_type_for_expected_ref(d.value.get(), env, ret_t, _current_return);
                    if (expr_contains_ref_value(d.value.get(), env))
                    {
                        if (!ref_escape_allowed_in_return(d.value.get(), env, _current_return))
                        {
                            _diag.error(
                                d.value->span,
                                "value that captures a ref cannot escape its defining scope");
                        }
                    }
                    if (!_current_return.is_unknown() && !ret_t.is_unknown() &&
                        !is_assignable(ret_t, _current_return))
                    {
                        _diag.error(d.value->span, "return type mismatch: got " +
                                                       ret_t.to_string() + ", expected " +
                                                       _current_return.to_string());
                    }
                }
                return TypeInfo::never_();
            },
            [&](const ThrowExpr& d)
            {
                TypeInfo payload_t = d.value ? infer(*d.value, env) : TypeInfo::nil();
                TypeInfo err_ty = d.type_
                                      ? TypeInfo::named(d.type_->template is<Ident>()
                                                            ? d.type_->template get<Ident>().name
                                                            : "Error")
                                      : payload_t;
                return TypeInfo::throwable(TypeInfo::unknown(), err_ty);
            },
            [&](const RefExpr& d)
            {
                if (!is_ref_argument_lvalue(d.target.get(), env, /*require_mut=*/false))
                {
                    _diag.error(d.target ? d.target->span : SourceSpan{},
                                "ref expression target must be a binding or field");
                }
                TypeInfo target_type = d.target ? infer(*d.target, env) : TypeInfo::unknown();
                return TypeInfo::ref_(std::move(target_type));
            },
            [&](const GuardExpr& d)
            {
                auto cond_t = infer(*d.cond, env);
                if (cond_t.kind() == TypeInfo::Kind::Async)
                {
                    cond_t = cond_t.inner();
                }
                if (!cond_t.is_unknown() && cond_t != TypeInfo::bool_())
                    _diag.error(d.cond->span,
                                "guard condition must be Bool, got " + cond_t.to_string());
                TypeInfo else_t = d.else_ ? infer(*d.else_, env) : TypeInfo::unknown();
                if (!else_t.is_never() && !node_always_exits(d.else_.get()))
                {
                    _diag.error(d.else_ ? d.else_->span : SourceSpan{},
                                "guard else block must exit");
                }
                return TypeInfo::nil();
            },
            [&](const GuardLetExpr& d)
            {
                TypeInfo value_t = d.value ? infer(*d.value, env) : TypeInfo::unknown();
                if (value_t.kind() == TypeInfo::Kind::Async)
                {
                    value_t = value_t.inner();
                }
                TypeInfo annot = from_type_node(d.type_annot.get(), &env);
                TypeInfo binding_t = value_t.is_optional() ? value_t.inner() : TypeInfo::unknown();
                if (!value_t.is_unknown() && !value_t.is_optional())
                {
                    _diag.error(d.value ? d.value->span : SourceSpan{},
                                "guard let value must be optional, got " + value_t.to_string());
                }
                if (!annot.is_unknown())
                {
                    if (!binding_t.is_unknown() && !is_assignable(binding_t, annot))
                    {
                        _diag.error(d.type_annot ? d.type_annot->span : SourceSpan{},
                                    "cannot bind " + binding_t.to_string() + " as " +
                                        annot.to_string());
                    }
                    binding_t = annot;
                }
                _entities.define_value(env, d.name, binding_t);
                TypeInfo else_t = d.else_ ? infer(*d.else_, env) : TypeInfo::unknown();
                if (!else_t.is_never() && !node_always_exits(d.else_.get()))
                {
                    _diag.error(d.else_ ? d.else_->span : SourceSpan{},
                                "guard else block must exit");
                }
                return TypeInfo::nil();
            },
            [&](const LazyExpr& d)
            {
                if (d.body)
                {
                    auto body_t = infer(*d.body, env);
                    return TypeInfo::func({}, body_t);
                }
                return TypeInfo::func({}, TypeInfo::unknown());
            },
            [&](const IsExpr& d)
            {
                auto expr_t = infer(*d.expr, env);
                return expr_t.kind() == TypeInfo::Kind::Async ? TypeInfo::async_(TypeInfo::bool_())
                                                              : TypeInfo::bool_();
            },
            [&](const RangeExpr& d)
            {
                if (d.start) infer(*d.start, env);
                if (d.end) infer(*d.end, env);
                return TypeInfo::unknown();
            },
            [&](const PackBroadcast& d)
            {
                auto saved_in_broadcast = _in_pack_broadcast;
                auto saved_used_pack = _pack_broadcast_used_pack;
                _in_pack_broadcast = true;
                _pack_broadcast_used_pack = false;
                TypeInfo elem_t = d.expr ? infer(*d.expr, env) : TypeInfo::unknown();
                bool used_pack = _pack_broadcast_used_pack;
                _in_pack_broadcast = saved_in_broadcast;
                _pack_broadcast_used_pack = saved_used_pack;
                if (!used_pack)
                {
                    if (elem_t.kind() == TypeInfo::Kind::NamedTuple)
                    {
                        return elem_t;
                    }
                    _diag.error(d.expr ? d.expr->span : SourceSpan{},
                                "pack broadcast requires at least one pack operand");
                }
                return TypeInfo::pack(std::move(elem_t));
            },
            [](const auto&) { return TypeInfo::unknown(); }});
}

// ── infer_block ───────────────────────────────────────────────────────────────
TypeInfo TypeChecker::infer_block(const ast::Block& blk, TypeEnv& env)
{
    auto child = TypeEnv::make_child(env.shared_from_this());
    TypeInfo last = TypeInfo::nil();
    bool unreachable = false;
    for (const auto& stmt : blk.stmts)
    {
        if (unreachable)
        {
            _diag.error(stmt ? stmt->span : SourceSpan{}, "unreachable statement");
        }
        last = infer(*stmt, *child);
        if (node_always_exits(stmt.get()))
        {
            unreachable = true;
        }
    }
    return last;
}

bool TypeChecker::func_return_contains_ref(const ast::FuncExpr& func, TypeEnv& env) const
{
    TypeInfo declared_return = from_type_node(func.return_type.get(), &env);
    if (type_contains_ref(declared_return))
    {
        return true;
    }

    auto child = TypeEnv::make_child(env.shared_from_this());
    for (const auto& param : func.params)
    {
        if (!param.name.empty())
        {
            child->define(param.name, TypeInfo::unknown(),
                          param.is_ref && ref_annotation_allows_write(param.type_annot.get()),
                          param.is_ref, false,
                          param.is_ref ? TypeEnv::RefLifetimeRank::Caller
                                       : TypeEnv::RefLifetimeRank::None);
        }
    }
    return expr_contains_ref_value(func.body.get(), *child);
}

bool TypeChecker::is_ref_argument_lvalue(const ast::Node* node, const TypeEnv& env,
                                         bool require_mut) const
{
    if (!node)
    {
        return false;
    }
    if (node->is<Ident>())
    {
        return !require_mut || env.is_mut_binding(node->get<Ident>().name);
    }
    if (node->is<FieldAccess>())
    {
        const auto& field = node->get<FieldAccess>();
        if (field.optional)
        {
            return false;
        }
        return is_ref_argument_lvalue(field.object.get(), env, require_mut);
    }
    return false;
}

bool TypeChecker::ref_arg_is_caller_origin(const ast::Node* node, const TypeEnv& env) const
{
    if (!node)
    {
        return false;
    }
    if (node->is<Ident>())
    {
        return env.ref_lifetime_rank(node->get<Ident>().name) == TypeEnv::RefLifetimeRank::Caller;
    }
    if (node->is<FieldAccess>())
    {
        const auto& field = node->get<FieldAccess>();
        if (field.optional)
        {
            return false;
        }
        return ref_arg_is_caller_origin(field.object.get(), env);
    }
    return false;
}

bool TypeChecker::call_ref_args_are_caller_origin(const ast::CallExpr& call,
                                                  const TypeEnv& env) const
{
    auto explicit_ref_args_are_caller_origin = [&]() -> bool
    {
        bool saw_ref_arg = false;
        for (const auto& arg : call.args)
        {
            if (!arg.is_ref)
            {
                continue;
            }
            saw_ref_arg = true;
            if (!ref_arg_is_caller_origin(arg.value.get(), env))
            {
                return false;
            }
        }
        return saw_ref_arg;
    };

    if (!call.callee || !call.callee->is<Ident>())
    {
        return explicit_ref_args_are_caller_origin();
    }
    auto found = _func_param_info.find(call.callee->get<Ident>().name);
    if (found == _func_param_info.end())
    {
        return explicit_ref_args_are_caller_origin();
    }
    const auto& params = found->second;
    const bool caller_named = std::any_of(call.args.begin(), call.args.end(),
                                          [](const Arg& arg) { return !arg.name.empty(); });
    for (std::size_t i = 0; i < params.size(); ++i)
    {
        if (!params[i].is_ref)
        {
            continue;
        }
        const Arg* arg = nullptr;
        if (caller_named && !params[i].name.empty())
        {
            auto arg_it = std::find_if(call.args.begin(), call.args.end(), [&](const Arg& candidate)
                                       { return candidate.name == params[i].name; });
            if (arg_it != call.args.end())
            {
                arg = &*arg_it;
            }
        }
        else if (i < call.args.size())
        {
            arg = &call.args[i];
        }
        if (!arg || !arg->is_ref || !ref_arg_is_caller_origin(arg->value.get(), env))
        {
            return explicit_ref_args_are_caller_origin();
        }
    }
    return true;
}

bool TypeChecker::ref_escape_allowed_in_return(const ast::Node* node, const TypeEnv& env,
                                               const TypeInfo& expected) const
{
    return ref_escape_allowed_in_return(node, env, expected, {});
}

bool TypeChecker::ref_escape_allowed_in_return(
    const ast::Node* node, const TypeEnv& env, const TypeInfo& expected,
    const std::unordered_map<std::string, const ast::Node*>& local_aliases) const
{
    if (node && node->is<Block>())
    {
        const auto& block = node->get<Block>();
        if (block.stmts.empty())
        {
            return false;
        }
        auto block_aliases = local_aliases;
        for (std::size_t i = 0; i + 1 < block.stmts.size(); ++i)
        {
            const auto& stmt = block.stmts[i];
            if (stmt && stmt->is<LetDecl>())
            {
                const auto& let = stmt->get<LetDecl>();
                if (!let.name.empty() && let.value)
                {
                    block_aliases[let.name] = let.value.get();
                }
                const ast::Node* pattern_value = let.value.get();
                if (pattern_value && pattern_value->is<Ident>())
                {
                    if (auto alias = block_aliases.find(pattern_value->get<Ident>().name);
                        alias != block_aliases.end())
                    {
                        pattern_value = alias->second;
                    }
                }
                collect_pattern_aliases(let.pattern.get(), pattern_value, block_aliases);
            }
        }
        const auto& last = block.stmts.back();
        return ref_escape_allowed_in_return(last.get(), env, expected, block_aliases);
    }
    if (node && node->is<ReturnExpr>())
    {
        return ref_escape_allowed_in_return(node->get<ReturnExpr>().value.get(), env, expected,
                                            local_aliases);
    }
    if (node && node->is<Ident>())
    {
        const auto& name = node->get<Ident>().name;
        if (auto alias = local_aliases.find(name); alias != local_aliases.end())
        {
            return ref_escape_allowed_in_return(alias->second, env, expected, local_aliases);
        }
        if (!env.is_ref_binding(name) ||
            env.ref_lifetime_rank(name) != TypeEnv::RefLifetimeRank::Caller)
        {
            return false;
        }
        TypeInfo value_type = env.lookup(name).value_or(TypeInfo::unknown());
        TypeInfo ref_type =
            value_type.is_ref() ? value_type : TypeInfo::ref_(std::move(value_type));
        if (!is_assignable(ref_type, expected))
        {
            ref_type = ref_type.is_ref() ? TypeInfo::ref_(read_type(ref_type.inner())) : ref_type;
        }
        return is_assignable(ref_type, expected);
    }
    if (node && node->is<RefExpr>())
    {
        const auto& ref_expr = node->get<RefExpr>();
        return expected.is_ref() && ref_arg_is_caller_origin(ref_expr.target.get(), env);
    }
    if (node && node->is<IfExpr>())
    {
        const auto& if_expr = node->get<IfExpr>();
        return ref_escape_allowed_in_return(if_expr.then_.get(), env, expected, local_aliases) &&
               ref_escape_allowed_in_return(if_expr.else_.get(), env, expected, local_aliases);
    }
    if (node && node->is<MatchExpr>())
    {
        const auto& match = node->get<MatchExpr>();
        return std::all_of(match.arms.begin(), match.arms.end(),
                           [&](const CaseArm& arm)
                           {
                               return ref_escape_allowed_in_return(arm.result.get(), env, expected,
                                                                   local_aliases);
                           });
    }
    if (node && node->is<TupleLit>())
    {
        const auto& tuple = node->get<TupleLit>();
        auto element_allowed = [&](const ast::NodePtr& value, const TypeInfo& elem_expected)
        {
            return (!type_contains_ref(elem_expected) &&
                    !expr_contains_ref_value(value.get(), env)) ||
                   ref_escape_allowed_in_return(value.get(), env, elem_expected, local_aliases);
        };
        if (!tuple.is_named() && expected.kind() == TypeInfo::Kind::Positional &&
            tuple.elements.size() == expected.type_list().size())
        {
            for (std::size_t i = 0; i < tuple.elements.size(); ++i)
            {
                if (!element_allowed(tuple.elements[i].value, expected.type_list()[i]))
                {
                    return false;
                }
            }
            return true;
        }
        if (!tuple.is_named() && expected.kind() == TypeInfo::Kind::Pack)
        {
            return std::all_of(tuple.elements.begin(), tuple.elements.end(),
                               [&](const TupleLit::Elem& elem)
                               { return element_allowed(elem.value, expected.inner()); });
        }
        if (tuple.is_named() && expected.kind() == TypeInfo::Kind::NamedTuple)
        {
            for (const auto& [field_name, field_expected] : expected.fields())
            {
                auto found = std::find_if(tuple.elements.begin(), tuple.elements.end(),
                                          [&](const TupleLit::Elem& elem)
                                          { return elem.name == field_name; });
                if (found != tuple.elements.end() && !element_allowed(found->value, field_expected))
                {
                    return false;
                }
            }
            return true;
        }
    }
    if (node && node->is<DictLit>() && expected.kind() == TypeInfo::Kind::Dict)
    {
        const auto& dict = node->get<DictLit>();
        return std::all_of(dict.entries.begin(), dict.entries.end(),
                           [&](const DictLit::Entry& entry)
                           {
                               bool key_allowed =
                                   (!type_contains_ref(expected.left()) &&
                                    !expr_contains_ref_value(entry.key.get(), env)) ||
                                   ref_escape_allowed_in_return(entry.key.get(), env,
                                                                expected.left(), local_aliases);
                               bool value_allowed =
                                   (!type_contains_ref(expected.right()) &&
                                    !expr_contains_ref_value(entry.value.get(), env)) ||
                                   ref_escape_allowed_in_return(entry.value.get(), env,
                                                                expected.right(), local_aliases);
                               return key_allowed && value_allowed;
                           });
    }
    if (node && node->is<CallExpr>() && expected.kind() == TypeInfo::Kind::NamedTuple)
    {
        const auto& call = node->get<CallExpr>();
        if (!call.callee || !call.callee->is<Ident>())
        {
            return false;
        }
        auto callee_t = env.lookup(call.callee->get<Ident>().name);
        if (!callee_t || callee_t->kind() != TypeInfo::Kind::NamedTuple)
        {
            return false;
        }
        const auto& fields = expected.fields();
        for (std::size_t i = 0; i < call.args.size(); ++i)
        {
            const auto& arg = call.args[i];
            const TypeInfo* field_expected = nullptr;
            if (!arg.name.empty())
            {
                auto found = std::find_if(fields.begin(), fields.end(), [&](const auto& field)
                                          { return field.first == arg.name; });
                if (found != fields.end())
                {
                    field_expected = &found->second;
                }
            }
            else if (i < fields.size())
            {
                field_expected = &fields[i].second;
            }
            if (field_expected &&
                (type_contains_ref(*field_expected) ||
                 expr_contains_ref_value(arg.value.get(), env)) &&
                !ref_escape_allowed_in_return(arg.value.get(), env, *field_expected, local_aliases))
            {
                return false;
            }
        }
        return true;
    }
    return type_contains_ref(expected) && node && node->is<CallExpr>() &&
           call_ref_args_are_caller_origin(node->get<CallExpr>(), env);
}

void TypeChecker::collect_pattern_aliases(
    const ast::Node* pat, const ast::Node* value,
    std::unordered_map<std::string, const ast::Node*>& out) const
{
    if (!pat || !value)
    {
        return;
    }
    variant_visit<void>(
        pat->data,
        overloads{
            [&](const BindPat& d) { out[d.name] = value; },
            [&](const TypePat& d)
            {
                if (d.strict)
                {
                    if (!d.binding.empty())
                    {
                        out[d.binding] = value;
                    }
                    return;
                }
                collect_pattern_aliases(d.pattern.get(), value, out);
            },
            [&](const NestedPat& d)
            {
                collect_pattern_aliases(d.base.get(), value, out);
                collect_pattern_aliases(d.nested.get(), value, out);
            },
            [&](const NamedTuplePat& d)
            {
                const TupleLit* tuple = value->is<TupleLit>() ? &value->get<TupleLit>() : nullptr;
                for (const auto& field : d.fields)
                {
                    const ast::Node* field_value = value;
                    if (tuple && tuple->is_named())
                    {
                        auto found = std::find_if(tuple->elements.begin(), tuple->elements.end(),
                                                  [&](const TupleLit::Elem& elem)
                                                  { return elem.name == field.name; });
                        if (found != tuple->elements.end())
                        {
                            field_value = found->value.get();
                        }
                    }
                    if (field.value_pat)
                    {
                        collect_pattern_aliases(field.value_pat.get(), field_value, out);
                    }
                    else
                    {
                        out[field.name] = field_value;
                    }
                }
            },
            [&](const ListPat& d)
            {
                const TupleLit* tuple = value->is<TupleLit>() ? &value->get<TupleLit>() : nullptr;
                for (std::size_t i = 0; i < d.elements.size(); ++i)
                {
                    const ast::Node* elem_value = value;
                    if (tuple && !tuple->is_named() && i < tuple->elements.size())
                    {
                        elem_value = tuple->elements[i].value.get();
                    }
                    collect_pattern_aliases(d.elements[i].pat.get(), elem_value, out);
                }
            },
            [](const auto&) {}});
}

// ── check_let_decl ────────────────────────────────────────────────────────────
void TypeChecker::check_let_decl(const ast::LetDecl& d, TypeEnv& env)
{
    if (!d.name.empty() && env.contains_local(d.name))
    {
        _diag.error(d.value ? d.value->span : SourceSpan{}, "duplicate binding '" + d.name + "'");
    }
    if (!d.name.empty() &&
        (_user_declared_traits.contains(d.name) || _trait_aliases.contains(d.name)))
    {
        _diag.error(d.value ? d.value->span : SourceSpan{}, "duplicate binding '" + d.name + "'");
    }

    // Validate annotation position (predicate types allowed here).
    check_type_positions(d.type_annot.get(), /*storage=*/false);

    if (d.pattern)
    {
        std::set<std::string> pattern_bindings;
        diagnose_duplicate_pattern_binding_names(d.pattern.get(), _diag, pattern_bindings);

        TypeInfo inferred = d.value ? infer(*d.value, env) : TypeInfo::unknown();
        TypeInfo annotated = from_type_node(d.type_annot.get(), &env);
        if (!annotated.is_unknown() && !inferred.is_unknown() &&
            !is_assignable(inferred, annotated))
        {
            SourceSpan span = d.value ? d.value->span : SourceSpan{};
            _diag.error(span, "type mismatch in pattern binding: got " + inferred.to_string() +
                                  ", annotation requires " + annotated.to_string());
        }
        TypeInfo stored = annotated.is_unknown() ? inferred : annotated;
        check_pattern(d.pattern.get(), env, &stored);
        define_pattern_ref_bindings(d.pattern.get(), d.value.get(), env);
        return;
    }

    // Generic struct declaration: `let Pair = struct <forall T, U> (...)` —
    // register it for later explicit instantiation (Docs/LANGUAGE_TYPE.md §9.2).
    if (d.value && d.value->is<StructExpr>())
    {
        const auto& se = d.value->get<StructExpr>();
        if (se.type_params && se.type_params->is<GenericTypeParams>())
        {
            // Still validate the (storage-position) field types.
            infer(*d.value, env);
            GenericStructDef def;
            for (const auto& tp : se.type_params->get<GenericTypeParams>().params)
                def.param_names.push_back(tp.name);
            def.fields = &se.fields;
            def.scope = env.shared_from_this();
            _entities.define_generic_struct(d.name, std::move(def));
            _entities.define_type(env, d.name, TypeInfo::named(d.name), d.is_mut);
            return;
        }
    }

    if (d.value && d.value->is<EnumExpr>())
    {
        infer(*d.value, env);
        TypeInfo enum_type = TypeInfo::named(d.name);
        _entities.define_type(env, d.name, enum_type, d.is_mut);
        const auto& enum_expr = d.value->get<EnumExpr>();
        for (const auto& enum_case : enum_expr.cases)
        {
            if (enum_case.fields.empty())
            {
                _entities.define_value(env, enum_case.name, enum_type);
                continue;
            }
            std::vector<TypeInfo> params;
            std::vector<CallableParamInfo> param_info;
                std::vector<std::pair<std::string, TypeInfo>> payload_fields;
            params.reserve(enum_case.fields.size());
            param_info.reserve(enum_case.fields.size());
                payload_fields.reserve(enum_case.fields.size());
            for (const auto& field : enum_case.fields)
            {
                    TypeInfo field_type = from_type_node(field.type_annot.get(), &env);
                    params.push_back(field_type);
                    payload_fields.emplace_back(field.name, std::move(field_type));
                param_info.push_back({field.name, false, false, false});
            }
                _enum_case_payload_types[enum_case.name] = std::move(payload_fields);
            _entities.define_value(env, enum_case.name,
                                   TypeInfo::func(std::move(params), enum_type));
            _entities.define_callable_param_info(enum_case.name, std::move(param_info));
        }
        return;
    }

    // Infer RHS type
    TypeInfo inferred = d.value ? infer(*d.value, env) : TypeInfo::unknown();
    if (d.value && d.value->is<FuncExpr>())
    {
        std::vector<CallableParamInfo> params;
        for (const auto& p : d.value->get<FuncExpr>().params)
        {
            params.push_back({p.name, p.is_ref, ref_annotation_allows_write(p.type_annot.get()),
                              p.default_val != nullptr});
        }
        _entities.define_callable_param_info(d.name, std::move(params));
        _entities.define_callable_return_contains_ref(
            d.name, func_return_contains_ref(d.value->get<FuncExpr>(), env));
    }

    // Tag a (non-generic) struct value with its binding name so that the
    // resulting named tuple carries nominal identity for trait conformance
    // (Docs/LANGUAGE.md §10.4).
    if (d.value && d.value->is<StructExpr>() && inferred.kind() == TypeInfo::Kind::NamedTuple)
    {
        inferred = TypeInfo::named_tuple(d.name, inferred.fields());
    }

    // Resolve annotation (handle Mut wrapper)
    bool is_mut = d.is_mut;
    if (d.type_annot && contains_infer_hole(d.type_annot.get()) && !d.value)
    {
        _diag.error(d.type_annot->span,
                    "cannot infer type for '_' without a value or contextual type");
    }

    TypeInfo annotated =
        d.type_annot && contains_infer_hole(d.type_annot.get())
            ? resolve_type_annotation(d.type_annot.get(), inferred, env, d.type_annot->span)
            : from_type_node(d.type_annot.get(), &env);
    if (annotated.is_mut())
    {
        is_mut = true;
        annotated = annotated.inner(); // strip Mut wrapper — stored type is inner
    }

    // Check compatibility when both sides are known
    if (!annotated.is_unknown() && !inferred.is_unknown())
    {
        if (!is_assignable(inferred, annotated))
        {
            SourceSpan span = d.value ? d.value->span : SourceSpan{};
            _diag.error(span, "type mismatch in '" + d.name + "': got " + inferred.to_string() +
                                  ", annotation requires " + annotated.to_string());
        }
    }

    // Store the more precise type in the env
    TypeInfo stored = annotated.is_unknown() ? inferred : annotated;
    bool contains_ref = expr_contains_ref_value(d.value.get(), env);
    bool is_ref_alias = stored.is_ref();
    TypeEnv::RefLifetimeRank ref_rank = TypeEnv::RefLifetimeRank::None;
    if (is_ref_alias)
    {
        contains_ref = true;
        bool caller_origin_value = ref_escape_allowed_in_return(d.value.get(), env, stored);
        if (!caller_origin_value && d.value && d.value->is<CallExpr>())
        {
            caller_origin_value = call_ref_args_are_caller_origin(d.value->get<CallExpr>(), env);
        }
        ref_rank = caller_origin_value ? TypeEnv::RefLifetimeRank::Caller
                                       : TypeEnv::RefLifetimeRank::Local;
    }
    _entities.define_value(env, d.name, std::move(stored), is_mut, contains_ref, is_ref_alias,
                           ref_rank);

    // Also walk static/intrinsic bodies (skip intrinsic: no body)
    // Value is already inferred above.
}

// ── check_assign ──────────────────────────────────────────────────────────────
void TypeChecker::check_assign(const ast::AssignExpr& d, TypeEnv& env)
{
    if (!d.target) return;

    // Collect the target name
    std::string target_name;
    if (d.target->is<Ident>()) target_name = d.target->get<Ident>().name;

    if (!target_name.empty())
    {
        if (!env.is_mut_binding(target_name))
        {
            _diag.error(d.target->span, "assignment to immutable binding '" + target_name +
                                            "' — declare with 'let " + target_name + " : mut T'");
        }
        // Type-check the value against the stored type
        auto target_ty = env.lookup(target_name).value_or(TypeInfo::unknown());
        if (d.value)
        {
            auto val_ty = infer(*d.value, env);
            if (!target_ty.is_unknown() && !val_ty.is_unknown() &&
                !is_assignable(val_ty, target_ty))
            {
                _diag.error(d.value->span, "cannot assign " + val_ty.to_string() + " to '" +
                                               target_name + "' of type " + target_ty.to_string());
            }
        }
    }
    else if (d.target->is<FieldAccess>())
    {
        const auto& field = d.target->get<FieldAccess>();
        auto object_ty = field.object ? infer(*field.object, env) : TypeInfo::unknown();
        auto object_name = name_of_type(object_ty);
        bool has_property_setter = false;
        TypeInfo setter_value_ty = TypeInfo::unknown();
        if (!object_name.empty())
        {
            if (auto mt = _method_types.find(object_name); mt != _method_types.end())
            {
                if (auto setter = mt->second.find(property_setter_name(field.field));
                    setter != mt->second.end())
                {
                    has_property_setter = true;
                    if (setter->second.type_list().size() >= 2)
                    {
                        setter_value_ty = setter->second.type_list()[1];
                    }
                }
            }
        }
        bool ref_value_target = field.field == "value" && field.object &&
                                object_ty.kind() == TypeInfo::Kind::Ref;
        if (!ref_value_target && !has_property_setter &&
            !is_ref_argument_lvalue(d.target.get(), env, /*require_mut=*/true))
        {
            _diag.error(d.target->span, "assignment target must be a mutable binding or field");
        }
        if (has_property_setter && field.object &&
            !is_ref_argument_lvalue(field.object.get(), env, /*require_mut=*/true))
        {
            _diag.error(field.object->span, "property setter receiver must be mutable");
        }
        auto target_ty = has_property_setter ? std::move(setter_value_ty) : infer(*d.target, env);
        if (d.value)
        {
            auto val_ty = infer(*d.value, env);
            if (!target_ty.is_unknown() && !val_ty.is_unknown() &&
                !is_assignable(val_ty, target_ty))
            {
                _diag.error(d.value->span, "cannot assign " + val_ty.to_string() +
                                               " to field of type " + target_ty.to_string());
            }
        }
    }
    else if (d.value)
    {
        infer(*d.value, env);
    }
}

// ── infer_binop ───────────────────────────────────────────────────────────────
TypeInfo TypeChecker::infer_binop(const ast::BinExpr& d, TypeEnv& env)
{
    auto lhs = d.left ? infer(*d.left, env) : TypeInfo::unknown();
    auto rhs = d.right ? infer(*d.right, env) : TypeInfo::unknown();
    bool async_result = false;
    if (lhs.kind() == TypeInfo::Kind::Async)
    {
        lhs = lhs.inner();
        async_result = true;
    }
    if (rhs.kind() == TypeInfo::Kind::Async)
    {
        rhs = rhs.inner();
        async_result = true;
    }
    auto wrap_async = [&](TypeInfo ty)
    { return async_result ? TypeInfo::async_(std::move(ty)) : ty; };

    const auto& op = d.op;

    // Comparison / equality → Bool
    if (op == "=" || op == "!=" || op == "<" || op == ">" || op == "<=" || op == ">=" ||
        op == "and" || op == "or")
    {
        return wrap_async(TypeInfo::bool_());
    }

    // Arithmetic — return numeric type if both sides match
    if (op == "+" || op == "-" || op == "*" || op == "/" || op == "%")
    {
        if (op == "/" &&
            ((lhs.kind() == TypeInfo::Kind::Path &&
              (rhs.kind() == TypeInfo::Kind::Path || rhs.kind() == TypeInfo::Kind::String)) ||
             (lhs.kind() == TypeInfo::Kind::String && rhs.kind() == TypeInfo::Kind::Path)))
        {
            return wrap_async(TypeInfo::path());
        }
        if (lhs.kind() == TypeInfo::Kind::Path || rhs.kind() == TypeInfo::Kind::Path)
        {
            _diag.error(d.left ? d.left->span : SourceSpan{},
                        "operator '" + op + "' type mismatch: " + lhs.to_string() + " vs " +
                            rhs.to_string());
            return wrap_async(TypeInfo::unknown());
        }
        if (lhs.is_typevar() || rhs.is_typevar())
        {
            return wrap_async(lhs.is_typevar() ? rhs : lhs);
        }
        if (!lhs.is_unknown() && !rhs.is_unknown())
        {
            if (lhs == rhs) return wrap_async(lhs);
            // Int + Float → Float (widening)
            if ((lhs.kind() == TypeInfo::Kind::Int && rhs.kind() == TypeInfo::Kind::Float) ||
                (lhs.kind() == TypeInfo::Kind::Float && rhs.kind() == TypeInfo::Kind::Int))
                return wrap_async(TypeInfo::float_());
            // String + String → String (concatenation)
            if (lhs.kind() == TypeInfo::Kind::String && rhs.kind() == TypeInfo::Kind::String)
                return wrap_async(TypeInfo::string_());
            if (!lhs.is_unknown() && !rhs.is_unknown() && lhs != rhs)
            {
                _diag.error(d.left ? d.left->span : SourceSpan{},
                            "operator '" + op + "' type mismatch: " + lhs.to_string() + " vs " +
                                rhs.to_string());
            }
        }
        return wrap_async(lhs.is_unknown() ? rhs : lhs);
    }

    return TypeInfo::unknown();
}

// ── infer_call ────────────────────────────────────────────────────────────────
TypeInfo TypeChecker::infer_call(const ast::CallExpr& d, TypeEnv& env)
{
    if (d.callee && d.callee->is<FieldAccess>())
    {
        const auto& fa = d.callee->get<FieldAccess>();
        TypeInfo field_callee_t = infer(*d.callee, env);

        // Trait-qualified syntax: Trait.method(receiver, args...).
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

    // Generic struct value construction can infer type parameters from field arguments.
    // Type-level instantiation stays in angle-bracket type syntax: `Pair<Int, String>`.
    if (d.callee && d.callee->is<Ident>())
    {
        const auto* generic_def = lookup_generic_struct(d.callee->get<Ident>().name, env);
        if (generic_def && generic_def->fields)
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
                for (std::size_t field_index = 0; field_index < generic_def->fields->size(); ++field_index)
                {
                    const auto& field = (*generic_def->fields)[field_index];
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

    // Evaluate argument types (always, for side effects on nested exprs)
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

    // Struct construction: calling a struct type object yields a value of that
    // struct type (Docs/LANGUAGE_TYPE.md §9.2 — `IntStringPair(first 42, ...)`).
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

    // Non-function in call position is always an error
    if (callee_t.kind() != TypeInfo::Kind::Func)
    {
        _diag.error(d.callee ? d.callee->span : SourceSpan{},
                    "called value has type " + callee_t.to_string() + " which is not callable");
        return TypeInfo::unknown();
    }

    // Arity check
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
                // A constraint atom names either a trait (satisfaction test) or a
                // concrete type (identity test, e.g. `not U is Float`).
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

        // Enforce combined predicate constraints (`any (A & B) T`, `any Alias T`).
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

        // Check `where T = U` / `T != U` relations between type parameters.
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

        // Check `where ... or ...` disjunctions: at least one branch must hold.
        // A disjunction is only rejected when every branch *definitively* fails;
        // branches with unresolved type variables stay inconclusive so partially
        // resolved generics are never falsely rejected.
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

        // Argument type check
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

// ── infer_if ──────────────────────────────────────────────────────────────────
TypeInfo TypeChecker::infer_if(const ast::IfExpr& d, TypeEnv& env)
{
    bool async_condition = false;
    if (d.cond)
    {
        auto cond_t = infer(*d.cond, env);
        if (cond_t.kind() == TypeInfo::Kind::Async)
        {
            cond_t = cond_t.inner();
            async_condition = true;
        }
        if (!cond_t.is_unknown() && cond_t != TypeInfo::bool_())
        {
            _diag.error(d.cond->span, "if condition must be Bool, got " + cond_t.to_string());
        }
    }
    auto then_t = d.then_ ? infer(*d.then_, env) : TypeInfo::nil();
    auto else_t = d.else_ ? infer(*d.else_, env) : TypeInfo::nil();

    if (then_t.is_unknown() || else_t.is_unknown()) return TypeInfo::unknown();
    if (async_condition)
    {
        return wrap_async_result(combine_async_inner_result_types(then_t, else_t));
    }
    if (then_t == else_t) return then_t;
    return TypeInfo::union_(then_t, else_t);
}

// ── infer_func ────────────────────────────────────────────────────────────────
TypeInfo TypeChecker::infer_func(const ast::FuncExpr& d, TypeEnv& env)
{
    // Generic type params become concrete type variables in checker scope.
    auto generic_env = TypeEnv::make_child(env.shared_from_this());
    std::unordered_map<std::string, std::string> param_to_tv;
    if (d.type_params && d.type_params->template is<GenericTypeParams>())
    {
        const auto& g = d.type_params->template get<GenericTypeParams>();
        for (const auto& tp : g.params)
        {
            auto tv = fresh_type_var();
            generic_env->define(tp.name, tv);
            param_to_tv[tp.name] = tv.type_name();
            if (tp.is_any && tp.constraint)
            {
                TypeInfo cty = from_type_node(tp.constraint.get(), &env);
                auto cname = trait_constraint_name(cty);
                if (!cname.empty())
                {
                    _typevar_constraints[tv.type_name()].push_back({cname, false});
                }
                else if (cty.is_predicate())
                {
                    // Combined predicate (`any (A & B) T`, `any Alias T`, …) —
                    // keep the whole predicate for call-site enforcement.
                    _typevar_predicates[tv.type_name()].push_back(std::move(cty));
                }
            }
        }
        // Solve `where` clause constraints into per-type-variable atoms.
        collect_where_atoms(g.where_clause.get(), param_to_tv, /*negated=*/false);
    }

    std::vector<TypeInfo> param_types;
    param_types.reserve(d.params.size());
    for (const auto& p : d.params)
    {
        check_type_positions(p.type_annot.get(), /*storage=*/false);
        TypeInfo param_type =
            contains_infer_hole(p.type_annot.get())
                ? resolve_type_annotation(p.type_annot.get(), TypeInfo::unknown(), *generic_env,
                                          p.type_annot ? p.type_annot->span : SourceSpan{},
                                          /*allow_fresh_holes=*/true)
                : from_type_node(p.type_annot.get(), generic_env.get());
        if (p.is_ref && param_type.is_ref())
        {
            param_type = param_type.inner();
        }
        param_types.push_back(std::move(param_type));
    }

    check_type_positions(d.return_type.get(), /*storage=*/false);
    bool return_has_hole = contains_infer_hole(d.return_type.get());
    TypeInfo ret_t = return_has_hole ? TypeInfo::unknown()
                                     : from_type_node(d.return_type.get(), generic_env.get());

    // Check body in child scope with params defined
    auto child = TypeEnv::make_child(generic_env);
    std::unordered_set<std::string> param_names;
    for (std::size_t i = 0; i < d.params.size(); ++i)
    {
        if (!d.params[i].name.empty())
        {
            if (!param_names.insert(d.params[i].name).second)
            {
                _diag.error(d.params[i].type_annot ? d.params[i].type_annot->span : SourceSpan{},
                            "duplicate binding '" + d.params[i].name + "'");
            }
            bool is_mut_ref =
                d.params[i].is_ref && ref_annotation_allows_write(d.params[i].type_annot.get());
            child->define(d.params[i].name, param_types[i], is_mut_ref, d.params[i].is_ref, false,
                          d.params[i].is_ref ? TypeEnv::RefLifetimeRank::Caller
                                             : TypeEnv::RefLifetimeRank::None);
        }
    }

    for (std::size_t i = 0; i < d.params.size(); ++i)
    {
        if (!d.params[i].default_val)
        {
            continue;
        }
        TypeInfo default_t = infer(*d.params[i].default_val, *child);
        if (!default_t.is_unknown() && !param_types[i].is_unknown() &&
            !is_assignable(default_t, param_types[i]))
        {
            _diag.error(d.params[i].default_val->span, "default argument type mismatch: got " +
                                                           default_t.to_string() + ", expected " +
                                                           param_types[i].to_string());
        }
    }

    auto saved_ret = _current_return;
    auto saved_pending_error = _pending_error;
    bool saved_in_function = _in_function;
    _current_return = ret_t;
    _pending_error = TypeInfo::unknown();
    _in_function = true;
    TypeInfo body_t = d.body ? infer(*d.body, *child) : TypeInfo::nil();
    if (!ret_t.is_unknown())
    {
        body_t = return_type_for_expected_ref(d.body.get(), *child, body_t, ret_t);
    }
    if (expr_contains_ref_value(d.body.get(), *child))
    {
        if (!ref_escape_allowed_in_return(d.body.get(), *child, ret_t))
        {
            _diag.error(d.body ? d.body->span : SourceSpan{},
                        "value that captures a ref cannot escape its defining scope");
        }
    }
    TypeInfo pending_error = _pending_error;
    _current_return = saved_ret;
    _pending_error = saved_pending_error;
    _in_function = saved_in_function;

    if (return_has_hole)
    {
        if (d.return_type && d.return_type->is<InferTypeExpr>() && body_t.is_nil())
        {
            _diag.error(d.return_type->span,
                        "cannot infer function return type '_' from an empty body");
        }
        TypeInfo inferred_return =
            pending_error.is_unknown() ? body_t : TypeInfo::throwable(body_t, pending_error);
        ret_t = resolve_type_annotation(d.return_type.get(), inferred_return, *generic_env,
                                        d.return_type ? d.return_type->span : SourceSpan{});
        if (!pending_error.is_unknown() && !ret_t.is_throwable())
        {
            ret_t = TypeInfo::throwable(ret_t, pending_error);
        }
    }
    else if (!pending_error.is_unknown())
    {
        TypeInfo error_context = ret_t.kind() == TypeInfo::Kind::Async ? ret_t.inner() : ret_t;
        if (!error_context.is_throwable())
        {
            _diag.error(d.return_type ? d.return_type->span : SourceSpan{},
                        "plain try propagates " + pending_error.to_string() +
                            " but function return type is " + ret_t.to_string());
        }
        else if (!is_assignable(pending_error, error_context.right()))
        {
            _diag.error(d.return_type ? d.return_type->span : SourceSpan{},
                        "plain try propagates " + pending_error.to_string() +
                            " but function error type is " + error_context.right().to_string());
        }
    }

    if (!ret_t.is_unknown() && !body_t.is_unknown() && !is_assignable(body_t, ret_t))
    {
        _diag.error(d.body ? d.body->span : SourceSpan{},
                    "function body has type " + body_t.to_string() +
                        " but declared return type is " + ret_t.to_string());
    }

    return TypeInfo::func(std::move(param_types), ret_t);
}

// ── infer_tuple ───────────────────────────────────────────────────────────────
TypeInfo TypeChecker::infer_tuple(const ast::TupleLit& d, TypeEnv& env)
{
    if (d.elements.empty()) return TypeInfo::positional({});

    if (d.is_named())
    {
        diagnose_duplicate_tuple_field_names(d, _diag);
        std::vector<std::pair<std::string, TypeInfo>> fields;
        for (const auto& e : d.elements)
            fields.emplace_back(e.name, e.value ? infer(*e.value, env) : TypeInfo::unknown());
        return TypeInfo::named_tuple(std::move(fields));
    }

    std::vector<TypeInfo> elems;
    for (const auto& e : d.elements)
        elems.push_back(e.value ? infer(*e.value, env) : TypeInfo::unknown());
    return TypeInfo::positional(std::move(elems));
}

// ── infer_match ───────────────────────────────────────────────────────────────
void TypeChecker::check_pattern(const ast::Node* pat, TypeEnv& env, const TypeInfo* matched_type)
{
    if (!pat)
    {
        return;
    }
    variant_visit<void>(
        pat->data,
        overloads{[&](const auto& d)
                  {
                      using T = std::decay_t<decltype(d)>;
                      if constexpr (std::is_same_v<T, BindPat>)
                      {
                          _entities.define_value(
                              env, d.name, matched_type ? *matched_type : TypeInfo::unknown());
                      }
                      else if constexpr (std::is_same_v<T, TypePat>)
                      {
                          check_type_positions(d.type_expr.get(), /*storage=*/false);
                          TypeInfo type = from_type_node(d.type_expr.get(), &env);
                          if (d.strict)
                          {
                              if (!d.binding.empty())
                              {
                                  _entities.define_value(env, d.binding, std::move(type));
                              }
                          }
                          else if (d.pattern)
                          {
                              check_pattern(d.pattern.get(), env, &type);
                          }
                      }
                      else if constexpr (std::is_same_v<T, NestedPat>)
                      {
                          if (d.base && d.base->template is<ValuePat>())
                          {
                              const auto& value_pat = d.base->template get<ValuePat>();
                              if (value_pat.expr && value_pat.expr->template is<Ident>())
                              {
                                  const auto& case_name = value_pat.expr->template get<Ident>().name;
                                  if (auto it = _enum_case_payload_types.find(case_name);
                                      it != _enum_case_payload_types.end())
                                  {
                                      TypeInfo payload_type = TypeInfo::named_tuple(it->second);
                                      check_pattern(d.base.get(), env, matched_type);
                                      check_pattern(d.nested.get(), env, &payload_type);
                                      return;
                                  }
                              }
                          }
                          check_pattern(d.base.get(), env, matched_type);
                          check_pattern(d.nested.get(), env, matched_type);
                      }
                      else if constexpr (std::is_same_v<T, NamedTuplePat>)
                      {
                          for (const auto& field : d.fields)
                          {
                              TypeInfo field_type = TypeInfo::unknown();
                              if (matched_type && matched_type->kind() == TypeInfo::Kind::NamedTuple)
                              {
                                  for (const auto& [name, ty] : matched_type->fields())
                                  {
                                      if (name == field.name)
                                      {
                                          field_type = ty;
                                          break;
                                      }
                                  }
                              }
                              if (field.value_pat)
                              {
                                  check_pattern(field.value_pat.get(), env, &field_type);
                              }
                              else
                              {
                                  _entities.define_value(env, field.name, std::move(field_type));
                              }
                          }
                      }
                      else if constexpr (std::is_same_v<T, ListPat>)
                      {
                          for (const auto& elem : d.elements)
                          {
                              check_pattern(elem.pat.get(), env);
                          }
                      }
                  }});
}

void TypeChecker::define_pattern_ref_bindings(const ast::Node* pat, const ast::Node* value,
                                              TypeEnv& env)
{
    std::unordered_map<std::string, bool> bindings;
    collect_pattern_ref_bindings(pat, value, env, bindings);
    for (const auto& [name, contains_ref] : bindings)
    {
        TypeInfo type = env.lookup(name).value_or(TypeInfo::unknown());
        _entities.define_value(env, name, std::move(type), false, contains_ref);
    }
}

void TypeChecker::collect_pattern_ref_bindings(const ast::Node* pat, const ast::Node* value,
                                               const TypeEnv& env,
                                               std::unordered_map<std::string, bool>& out) const
{
    if (!pat)
    {
        return;
    }

    const bool value_contains_ref = expr_contains_ref_value(value, env, out);
    variant_visit<void>(
        pat->data,
        overloads{
            [&](const BindPat& d) { out[d.name] = value_contains_ref; },
            [&](const TypePat& d)
            {
                if (d.strict)
                {
                    if (!d.binding.empty())
                    {
                        out[d.binding] = value_contains_ref;
                    }
                    return;
                }
                collect_pattern_ref_bindings(d.pattern.get(), value, env, out);
            },
            [&](const NestedPat& d)
            {
                collect_pattern_ref_bindings(d.base.get(), value, env, out);
                collect_pattern_ref_bindings(d.nested.get(), value, env, out);
            },
            [&](const NamedTuplePat& d)
            {
                const TupleLit* tuple =
                    value && value->is<TupleLit>() ? &value->get<TupleLit>() : nullptr;
                for (const auto& field : d.fields)
                {
                    const ast::Node* field_value = tuple && tuple->is_named() ? nullptr : value;
                    if (tuple && tuple->is_named())
                    {
                        auto found = std::find_if(tuple->elements.begin(), tuple->elements.end(),
                                                  [&](const TupleLit::Elem& elem)
                                                  { return elem.name == field.name; });
                        if (found != tuple->elements.end())
                        {
                            field_value = found->value.get();
                        }
                    }
                    if (field.value_pat)
                    {
                        collect_pattern_ref_bindings(field.value_pat.get(), field_value, env, out);
                    }
                    else
                    {
                        out[field.name] = field_value
                                              ? expr_contains_ref_value(field_value, env, out)
                                              : value_contains_ref;
                    }
                }
            },
            [&](const ListPat& d)
            {
                const TupleLit* tuple =
                    value && value->is<TupleLit>() ? &value->get<TupleLit>() : nullptr;
                for (std::size_t i = 0; i < d.elements.size(); ++i)
                {
                    const ast::Node* elem_value = tuple && !tuple->is_named() ? nullptr : value;
                    if (tuple && !tuple->is_named() && i < tuple->elements.size())
                    {
                        elem_value = tuple->elements[i].value.get();
                    }
                    collect_pattern_ref_bindings(d.elements[i].pat.get(), elem_value, env, out);
                }
            },
            [](const auto&) {}});
}

TypeInfo TypeChecker::infer_match(const ast::MatchExpr& d, TypeEnv& env)
{
    TypeInfo subject_t = d.subject ? infer(*d.subject, env) : TypeInfo::unknown();
    bool async_subject = false;
    if (subject_t.kind() == TypeInfo::Kind::Async)
    {
        subject_t = subject_t.inner();
        async_subject = true;
    }
    auto variants = match_exhaustiveness_variants(subject_t);
    if (!variants.empty() && std::none_of(variants.begin(), variants.end(),
                                          [](const TypeInfo& type) { return type.is_unknown(); }))
    {
        bool exhaustive = false;
        std::vector<bool> covered(variants.size(), false);
        for (const auto& arm : d.arms)
        {
            if (arm.guard)
            {
                if (const ast::Node* covered_type_expr =
                        guarded_type_test_coverage(arm.body.get(), arm.guard.get()))
                {
                    TypeInfo pattern_t = from_type_node(covered_type_expr, &env);
                    for (std::size_t i = 0; i < variants.size(); ++i)
                    {
                        if (is_assignable(variants[i], pattern_t))
                        {
                            covered[i] = true;
                        }
                    }
                }
                continue;
            }
            if (pattern_covers_anything(arm.body.get()))
            {
                exhaustive = true;
                break;
            }
            if (!arm.body || !arm.body->is<TypePat>())
            {
                continue;
            }
            const auto& pattern = arm.body->get<TypePat>();
            if (!pattern.strict && pattern.pattern)
            {
                continue;
            }
            TypeInfo pattern_t = from_type_node(pattern.type_expr.get(), &env);
            for (std::size_t i = 0; i < variants.size(); ++i)
            {
                if (is_assignable(variants[i], pattern_t))
                {
                    covered[i] = true;
                }
            }
        }
        if (!exhaustive)
        {
            for (std::size_t i = 0; i < variants.size(); ++i)
            {
                if (!covered[i])
                {
                    _diag.error(d.subject ? d.subject->span : SourceSpan{},
                                "non-exhaustive match: missing case for " +
                                    variants[i].to_string());
                    break;
                }
            }
        }
    }
    TypeInfo result = TypeInfo::unknown();
    for (const auto& arm : d.arms)
    {
        auto child = TypeEnv::make_child(env.shared_from_this());
        std::set<std::string> pattern_bindings;
        diagnose_duplicate_pattern_binding_names(arm.body.get(), _diag, pattern_bindings);
        check_pattern(arm.body.get(), *child, subject_t.is_unknown() ? nullptr : &subject_t);
        if (const ast::Node* narrowed_type_expr =
                guarded_type_test_coverage(arm.body.get(), arm.guard.get()))
        {
            child->define(arm.body->get<BindPat>().name, from_type_node(narrowed_type_expr, &env));
        }
        if (arm.guard) diagnose_guard_type(arm.guard.get(), infer(*arm.guard, *child), _diag);
        if (arm.result)
        {
            auto arm_t = infer(*arm.result, *child);
            if (result.is_unknown()) result = arm_t;
            else if (async_subject) result = combine_async_inner_result_types(result, arm_t);
            else if (arm_t != result) result = TypeInfo::union_(result, arm_t);
        }
    }
    return async_subject ? wrap_async_result(std::move(result)) : result;
}

} // namespace elysc
