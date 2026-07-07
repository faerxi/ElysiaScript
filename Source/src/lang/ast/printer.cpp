#include "printer.hpp"

#include "util/overload.hpp"

#include <sstream>

namespace elysc::ast
{

void Printer::indent(int depth)
{
    for (int i = 0; i < depth * _indent_width; ++i)
    {
        _os << ' ';
    }
}

void Printer::print(const NodePtr& node, int depth)
{
    if (!node)
    {
        indent(depth);
        _os << "(null)\n";
        return;
    }
    print(*node, depth);
}

void Printer::print_param(const Param& p, int depth)
{
    indent(depth);
    _os << "Param(" << (p.is_ref ? "ref " : "") << (p.name.empty() ? "<pos>" : p.name) << ")\n";
    if (p.type_annot)
    {
        print(p.type_annot, depth + 1);
    }
    if (p.default_val)
    {
        print(p.default_val, depth + 1);
    }
}

void Printer::print_type_param(const TypeParam& tp, int depth)
{
    indent(depth);
    _os << "TypeParam(" << (tp.is_any ? "any " : "forall ") << tp.name << ")\n";
    if (tp.constraint)
    {
        print(tp.constraint, depth + 1);
    }
}

void Printer::print_arg(const Arg& a, int depth)
{
    indent(depth);
    _os << "Arg(" << (a.name.empty() ? "<pos>" : a.name) << ")\n";
    print(a.value, depth + 1);
}

void Printer::print_case_arm(const CaseArm& arm, int depth)
{
    indent(depth);
    _os << "CaseArm\n";
    print(arm.body, depth + 1);
    if (arm.guard)
    {
        indent(depth + 1);
        _os << "where:\n";
        print(arm.guard, depth + 2);
    }
    print(arm.result, depth + 1);
}

void Printer::print_catch_arm(const CatchArm& arm, int depth)
{
    indent(depth);
    _os << "CatchArm(" << arm.binding << ")\n";
    if (arm.type_pat)
    {
        print(arm.type_pat, depth + 1);
    }
    print(arm.body, depth + 1);
}

void Printer::print_struct_field(const StructField& f, int depth)
{
    indent(depth);
    _os << "Field(" << f.name << ")\n";
    if (f.type_annot)
    {
        print(f.type_annot, depth + 1);
    }
}

void Printer::print(const Node& node, int depth)
{
    variant_visit<void>(
        node.data,
        overloads{[&](const auto& d)
                  {
                      using T = std::decay_t<decltype(d)>;

                      if constexpr (std::is_same_v<T, IntLit>)
                      {
                          indent(depth);
                          _os << "IntLit(" << d.value << ")\n";
                      }
                      else if constexpr (std::is_same_v<T, FloatLit>)
                      {
                          indent(depth);
                          _os << "FloatLit(" << d.value << ")\n";
                      }
                      else if constexpr (std::is_same_v<T, BoolLit>)
                      {
                          indent(depth);
                          _os << "BoolLit(" << (d.value ? "true" : "false") << ")\n";
                      }
                      else if constexpr (std::is_same_v<T, NilLit>)
                      {
                          indent(depth);
                          _os << "NilLit\n";
                      }
                      else if constexpr (std::is_same_v<T, EmptyLit>)
                      {
                          indent(depth);
                          _os << "EmptyLit\n";
                      }
                      else if constexpr (std::is_same_v<T, PathLit>)
                      {
                          indent(depth);
                          _os << "PathLit('" << d.value << "')\n";
                      }
                      else if constexpr (std::is_same_v<T, EnvVar>)
                      {
                          indent(depth);
                          _os << "EnvVar($" << d.name << ")\n";
                      }
                      else if constexpr (std::is_same_v<T, Ident>)
                      {
                          indent(depth);
                          _os << "Ident(" << d.name << ")\n";
                      }
                      else if constexpr (std::is_same_v<T, StringLit>)
                      {
                          indent(depth);
                          _os << "StringLit(" << d.segments.size() << " segments)\n";
                      }
                      else if constexpr (std::is_same_v<T, BinExpr>)
                      {
                          indent(depth);
                          _os << "BinExpr(" << d.op << ")\n";
                          print(d.left, depth + 1);
                          print(d.right, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, UnExpr>)
                      {
                          indent(depth);
                          _os << "UnExpr(" << d.op << ")\n";
                          print(d.operand, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, AssignExpr>)
                      {
                          indent(depth);
                          _os << "AssignExpr\n";
                          print(d.target, depth + 1);
                          print(d.value, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, Block>)
                      {
                          indent(depth);
                          _os << "Block(" << d.stmts.size() << " stmts)\n";
                          for (const auto& s : d.stmts)
                          {
                              print(s, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, IfExpr>)
                      {
                          indent(depth);
                          _os << "IfExpr\n";
                          indent(depth + 1);
                          _os << "cond:\n";
                          print(d.cond, depth + 2);
                          indent(depth + 1);
                          _os << "then:\n";
                          print(d.then_, depth + 2);
                          if (d.else_)
                          {
                              indent(depth + 1);
                              _os << "else:\n";
                              print(d.else_, depth + 2);
                          }
                      }
                      else if constexpr (std::is_same_v<T, GuardExpr>)
                      {
                          indent(depth);
                          _os << "GuardExpr\n";
                          print(d.cond, depth + 1);
                          print(d.else_, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, GuardLetExpr>)
                      {
                          indent(depth);
                          _os << "GuardLet(" << d.name << ")\n";
                          if (d.type_annot)
                          {
                              print(d.type_annot, depth + 1);
                          }
                          print(d.value, depth + 1);
                          print(d.else_, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, LazyExpr>)
                      {
                          indent(depth);
                          _os << "LazyExpr\n";
                          print(d.body, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, ReturnExpr>)
                      {
                          indent(depth);
                          _os << "ReturnExpr\n";
                          if (d.value)
                          {
                              print(d.value, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, ThrowExpr>)
                      {
                          indent(depth);
                          _os << "ThrowExpr\n";
                          if (d.type_)
                          {
                              print(d.type_, depth + 1);
                          }
                          if (d.value)
                          {
                              print(d.value, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, LetDecl>)
                      {
                          indent(depth);
                          _os << "LetDecl(" << d.name << (d.modifier.is_static ? " static" : "")
                              << (d.modifier.is_intrinsic ? " intrinsic" : "")
                              << (d.modifier.is_export ? " export" : "") << ")\n";
                          if (d.pattern)
                          {
                              print(d.pattern, depth + 1);
                          }
                          if (d.type_annot)
                          {
                              print(d.type_annot, depth + 1);
                          }
                          if (d.value)
                          {
                              print(d.value, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, FuncExpr>)
                      {
                          indent(depth);
                          _os << "FuncExpr(" << d.params.size() << " params)\n";
                          if (d.type_params)
                          {
                              print(d.type_params, depth + 1);
                          }
                          for (const auto& p : d.params)
                          {
                              print_param(p, depth + 1);
                          }
                          if (d.return_type)
                          {
                              indent(depth + 1);
                              _os << "ret:\n";
                              print(d.return_type, depth + 2);
                          }
                          print(d.body, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, StructExpr>)
                      {
                          indent(depth);
                          _os << "StructExpr(" << d.fields.size() << " fields)\n";
                          for (const auto& f : d.fields)
                          {
                              print_struct_field(f, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, EnumExpr>)
                      {
                          indent(depth);
                          _os << "EnumExpr(" << d.cases.size() << " cases)\n";
                          for (const auto& c : d.cases)
                          {
                              indent(depth + 1);
                              _os << "Case(" << c.name << ")\n";
                              for (const auto& f : c.fields)
                              {
                                  print_struct_field(f, depth + 2);
                              }
                          }
                      }
                      else if constexpr (std::is_same_v<T, ClosureExpr>)
                      {
                          indent(depth);
                          _os << "ClosureExpr(" << d.params.size() << " params)\n";
                          print(d.body, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, CaseClosure>)
                      {
                          indent(depth);
                          _os << "CaseClosure(" << d.arms.size() << " arms)\n";
                          for (const auto& arm : d.arms)
                          {
                              print_case_arm(arm, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, MatchExpr>)
                      {
                          indent(depth);
                          _os << "MatchExpr\n";
                          print(d.subject, depth + 1);
                          for (const auto& arm : d.arms)
                          {
                              print_case_arm(arm, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, CallExpr>)
                      {
                          indent(depth);
                          _os << "CallExpr(" << d.args.size() << " args)\n";
                          print(d.callee, depth + 1);
                          for (const auto& a : d.args)
                          {
                              print_arg(a, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, QuoteExpr>)
                      {
                          indent(depth);
                          _os << "QuoteExpr\n";
                          print(d.body, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, SpliceExpr>)
                      {
                          indent(depth);
                          _os << "SpliceExpr\n";
                          print(d.node, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, EmitExpr>)
                      {
                          indent(depth);
                          _os << "EmitExpr\n";
                          print(d.node, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, FieldAccess>)
                      {
                          indent(depth);
                          _os << "FieldAccess(" << d.field << (d.optional ? " ?" : "") << ")\n";
                          print(d.object, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, PipeExpr>)
                      {
                          indent(depth);
                          _os << "PipeExpr\n";
                          print(d.left, depth + 1);
                          print(d.right, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, NullCoalExpr>)
                      {
                          indent(depth);
                          _os << "NullCoal\n";
                          print(d.opt, depth + 1);
                          print(d.fallback, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, IsExpr>)
                      {
                          indent(depth);
                          _os << "IsExpr\n";
                          print(d.expr, depth + 1);
                          print(d.type_expr, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, TryExpr>)
                      {
                          const char* kind = d.kind == TryKind::Optional ? "?"
                                             : d.kind == TryKind::Force  ? "!"
                                                                         : "";
                          indent(depth);
                          _os << "TryExpr(try" << kind << ")\n";
                          print(d.expr, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, CatchExpr>)
                      {
                          indent(depth);
                          _os << "CatchExpr\n";
                          print(d.expr, depth + 1);
                          for (const auto& arm : d.arms)
                          {
                              print_catch_arm(arm, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, AwaitExpr>)
                      {
                          indent(depth);
                          _os << "AwaitExpr\n";
                          print(d.expr, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, PackBroadcast>)
                      {
                          indent(depth);
                          _os << "PackBroadcast\n";
                          print(d.expr, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, RangeExpr>)
                      {
                          indent(depth);
                          _os << "RangeExpr(" << (d.inclusive ? "..." : "..") << ")\n";
                          if (d.start)
                          {
                              print(d.start, depth + 1);
                          }
                          if (d.end)
                          {
                              print(d.end, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, TupleLit>)
                      {
                          indent(depth);
                          _os << "TupleLit(" << d.elements.size() << ")\n";
                          for (const auto& e : d.elements)
                          {
                              indent(depth + 1);
                              if (!e.name.empty())
                              {
                                  _os << e.name << ":\n";
                              }
                              else
                              {
                                  _os << "<pos>:\n";
                              }
                              print(e.value, depth + 2);
                          }
                      }
                      else if constexpr (std::is_same_v<T, DictLit>)
                      {
                          indent(depth);
                          _os << "DictLit(" << d.entries.size() << ")\n";
                          for (const auto& e : d.entries)
                          {
                              indent(depth + 1);
                              _os << "entry:\n";
                              print(e.key, depth + 2);
                              print(e.value, depth + 2);
                          }
                      }
                      else if constexpr (std::is_same_v<T, ClosureArgRef>)
                      {
                          indent(depth);
                          _os << "ClosureArgRef("
                              << (d.is_all ? "$" : ("$" + std::to_string(d.index))) << ")\n";
                      }
                      else if constexpr (std::is_same_v<T, ClosureArgDynamic>)
                      {
                          indent(depth);
                          _os << "ClosureArgDynamic\n";
                          print(d.index_expr, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, ExtendDecl>)
                      {
                          indent(depth);
                          _os << "ExtendDecl\n";
                          if (d.type_params)
                          {
                              print(d.type_params, depth + 1);
                          }
                          print(d.target_type, depth + 1);
                          if (d.constraint)
                          {
                              print(d.constraint, depth + 1);
                          }
                          for (const auto& m : d.members)
                          {
                              print(m, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, TraitDecl>)
                      {
                          indent(depth);
                          _os << "TraitDecl(" << d.name << ")\n";
                          if (d.type_params)
                          {
                              print(d.type_params, depth + 1);
                          }
                          for (const auto& m : d.members)
                          {
                              print(m, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, AssociatedTypeDecl>)
                      {
                          indent(depth);
                          _os << "AssociatedTypeDecl(" << d.name << ")\n";
                          if (d.type)
                          {
                              print(d.type, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, TraitAliasDecl>)
                      {
                          indent(depth);
                          _os << "TraitAliasDecl(" << d.name << ")\n";
                          if (d.type)
                          {
                              print(d.type, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, ModuleDecl>)
                      {
                          indent(depth);
                          _os << "ModuleDecl(" << d.path << ")\n";
                      }
                      else if constexpr (std::is_same_v<T, ImportDecl>)
                      {
                          indent(depth);
                          _os << "ImportDecl(" << d.path << (d.is_wildcard ? ".*" : "")
                              << (d.alias.empty() ? "" : " as " + d.alias) << ")\n";
                      }
                      else if constexpr (std::is_same_v<T, ExportDecl>)
                      {
                          indent(depth);
                          _os << "ExportDecl\n";
                          print(d.inner, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, MacroDecl>)
                      {
                          indent(depth);
                          _os << "MacroDecl(" << d.name << ")"
                              << (d.modifier.is_export ? " export" : "")
                              << (d.modifier.is_internal ? " internal" : "") << "\n";
                          print(d.value, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, UseDecl>)
                      {
                          indent(depth);
                          _os << "UseDecl(" << d.name << ")"
                              << (d.is_expression ? " expression" : " type")
                              << (d.modifier.is_export ? " export" : "")
                              << (d.modifier.is_internal ? " internal" : "") << "\n";
                          for (const auto& p : d.params)
                          {
                              print_param(p, depth + 1);
                          }
                          print(d.replacement, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, Decorated>)
                      {
                          indent(depth);
                          _os << "Decorated(@" << d.decorator << ")\n";
                          for (const auto& a : d.args)
                          {
                              print(a, depth + 1);
                          }
                          print(d.decl, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, ScopedAnnot>)
                      {
                          indent(depth);
                          _os << "ScopedAnnot(" << d.name << ")\n";
                          for (const auto& a : d.args)
                          {
                              print(a, depth + 1);
                          }
                          print(d.inner, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, DslBlock>)
                      {
                          indent(depth);
                          _os << "DslBlock(#" << d.plugin << ", "
                              << dsl_block_context_name(d.context) << ", " << d.tokens.size()
                              << " tokens)\n";
                      }
                      else if constexpr (std::is_same_v<T, EmitDecl>)
                      {
                          indent(depth);
                          _os << "EmitDecl" << (d.node ? "\n" : "(<subject>)\n");
                          if (d.node)
                          {
                              print(d.node, depth + 1);
                          }
                      }
                      // ── Type nodes ──────────────────────────────────────────────────────
                      else if constexpr (std::is_same_v<T, NamedTypeExpr>)
                      {
                          indent(depth);
                          _os << "NamedType(" << d.name << ")\n";
                          for (const auto& a : d.args)
                          {
                              print(a, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, OptTypeExpr>)
                      {
                          indent(depth);
                          _os << "OptType\n";
                          print(d.inner, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, ThrowTypeExpr>)
                      {
                          indent(depth);
                          _os << "ThrowType\n";
                          print(d.value_type, depth + 1);
                          print(d.error_type, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, AsyncTypeExpr>)
                      {
                          indent(depth);
                          _os << "AsyncType\n";
                          print(d.inner, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, MutTypeExpr>)
                      {
                          indent(depth);
                          _os << "MutType\n";
                          print(d.inner, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, RefTypeExpr>)
                      {
                          indent(depth);
                          _os << "RefType\n";
                          print(d.inner, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, PackTypeExpr>)
                      {
                          indent(depth);
                          _os << "PackType\n";
                          print(d.inner, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, OwnedTypeExpr>)
                      {
                          indent(depth);
                          _os << "OwnedType\n";
                          print(d.inner, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, SharedTypeExpr>)
                      {
                          indent(depth);
                          _os << "SharedType\n";
                          print(d.inner, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, WeakTypeExpr>)
                      {
                          indent(depth);
                          _os << "WeakType\n";
                          print(d.inner, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, UnionTypeExpr>)
                      {
                          indent(depth);
                          _os << "UnionType\n";
                          print(d.left, depth + 1);
                          print(d.right, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, FuncTypeExpr>)
                      {
                          indent(depth);
                          _os << "FuncType\n";
                          for (const auto& p : d.params)
                          {
                              print(p, depth + 1);
                          }
                          print(d.ret, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, DictTypeExpr>)
                      {
                          indent(depth);
                          _os << "DictType\n";
                          print(d.key, depth + 1);
                          print(d.val, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, NamedTupleTypeExpr>)
                      {
                          indent(depth);
                          _os << "NamedTupleType(" << d.fields.size() << " fields)\n";
                          for (const auto& f : d.fields)
                          {
                              print_struct_field(f, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, PositionalTypeExpr>)
                      {
                          indent(depth);
                          _os << "PositionalType(" << d.elements.size() << " elements)\n";
                          for (const auto& elem : d.elements)
                          {
                              print(elem, depth + 1);
                          }
                      }
                      else if constexpr (std::is_same_v<T, InferTypeExpr>)
                      {
                          indent(depth);
                          _os << "InferType(_)\n";
                      }
                      else if constexpr (std::is_same_v<T, TraitAndExpr>)
                      {
                          indent(depth);
                          _os << "TraitAnd\n";
                          print(d.left, depth + 1);
                          print(d.right, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, TraitNotExpr>)
                      {
                          indent(depth);
                          _os << "TraitNot\n";
                          print(d.inner, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, AnyTypeExpr>)
                      {
                          indent(depth);
                          _os << "AnyType\n";
                          print(d.trait, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, SomeTypeExpr>)
                      {
                          indent(depth);
                          _os << "SomeType\n";
                          print(d.trait, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, GenericTypeParams>)
                      {
                          indent(depth);
                          _os << "GenericTypeParams(" << d.params.size() << ")\n";
                          for (const auto& tp : d.params)
                          {
                              print_type_param(tp, depth + 1);
                          }
                          if (d.where_clause)
                          {
                              print(d.where_clause, depth + 1);
                          }
                      }
                      // ── Pattern nodes ────────────────────────────────────────────────────
                      else if constexpr (std::is_same_v<T, WildcardPat>)
                      {
                          indent(depth);
                          _os << "WildcardPat\n";
                      }
                      else if constexpr (std::is_same_v<T, BindPat>)
                      {
                          indent(depth);
                          _os << "BindPat(" << d.name << ")\n";
                      }
                      else if constexpr (std::is_same_v<T, ValuePat>)
                      {
                          indent(depth);
                          _os << "ValuePat\n";
                          print(d.expr, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, TypePat>)
                      {
                          indent(depth);
                          _os << "TypePat(" << (d.strict ? "strict" : "compat")
                              << (d.binding.empty() ? "" : " " + d.binding) << ")\n";
                          if (d.pattern)
                          {
                              print(d.pattern, depth + 1);
                          }
                          print(d.type_expr, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, NestedPat>)
                      {
                          indent(depth);
                          _os << "NestedPat\n";
                          print(d.base, depth + 1);
                          print(d.nested, depth + 1);
                      }
                      else if constexpr (std::is_same_v<T, NamedTuplePat>)
                      {
                          indent(depth);
                          _os << "NamedTuplePat(" << d.fields.size() << ")\n";
                          for (const auto& f : d.fields)
                          {
                              indent(depth + 1);
                              _os << f.name << ":\n";
                              if (f.value_pat)
                              {
                                  print(f.value_pat, depth + 2);
                              }
                          }
                      }
                      else if constexpr (std::is_same_v<T, ListPat>)
                      {
                          indent(depth);
                          _os << "ListPat(" << d.elements.size() << ")\n";
                          for (const auto& e : d.elements)
                          {
                              indent(depth + 1);
                              _os << (e.is_pack ? "*" : "") << "\n";
                              print(e.pat, depth + 2);
                          }
                      }
                  }});
}

std::string dump(const Node& node, int indent_width)
{
    std::ostringstream os;
    Printer p{os, indent_width};
    p.print(node);
    return os.str();
}

std::string dump(const NodePtr& node, int indent_width)
{
    if (!node)
    {
        return "(null)\n";
    }
    return dump(*node, indent_width);
}

} // namespace elysc::ast
