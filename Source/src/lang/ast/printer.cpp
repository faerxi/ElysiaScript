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

void Printer::print(NodePtr const& node, int depth)
{
    if (!node)
    {
        indent(depth);
        _os << "(null)\n";
        return;
    }
    print(*node, depth);
}

void Printer::print_param(Param const& p, int depth)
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

void Printer::print_type_param(TypeParam const& tp, int depth)
{
    indent(depth);
    _os << "TypeParam(" << (tp.is_any ? "any " : "forall ") << tp.name << ")\n";
    if (tp.constraint)
    {
        print(tp.constraint, depth + 1);
    }
}

void Printer::print_arg(Arg const& a, int depth)
{
    indent(depth);
    _os << "Arg(" << (a.name.empty() ? "<pos>" : a.name) << ")\n";
    print(a.value, depth + 1);
}

void Printer::print_case_arm(CaseArm const& arm, int depth)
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

void Printer::print_catch_arm(CatchArm const& arm, int depth)
{
    indent(depth);
    _os << "CatchArm(" << arm.binding << ")\n";
    if (arm.type_pat)
    {
        print(arm.type_pat, depth + 1);
    }
    print(arm.body, depth + 1);
}

void Printer::print_struct_field(StructField const& f, int depth)
{
    indent(depth);
    _os << "Field(" << f.name << ")\n";
    if (f.type_annot)
    {
        print(f.type_annot, depth + 1);
    }
}

void Printer::print(Node const& node, int depth)
{
    variant_visit<void>(
        node.data,
        overloads{
            [&](IntLit const& d) { indent(depth); _os << "IntLit(" << d.value << ")\n"; },
            [&](FloatLit const& d) { indent(depth); _os << "FloatLit(" << d.value << ")\n"; },
            [&](BoolLit const& d) {
                indent(depth);
                _os << "BoolLit(" << (d.value ? "true" : "false") << ")\n";
            },
            [&](NilLit const&) { indent(depth); _os << "NilLit\n"; },
            [&](EmptyLit const&) { indent(depth); _os << "EmptyLit\n"; },
            [&](PathLit const& d) { indent(depth); _os << "PathLit('" << d.value << "')\n"; },
            [&](EnvVar const& d) { indent(depth); _os << "EnvVar($" << d.name << ")\n"; },
            [&](Ident const& d) { indent(depth); _os << "Ident(" << d.name << ")\n"; },
            [&](StringLit const& d) {
                indent(depth);
                _os << "StringLit(" << d.segments.size() << " segments)\n";
            },
            [&](BinExpr const& d) {
                indent(depth);
                _os << "BinExpr(" << d.op << ")\n";
                print(d.left, depth + 1);
                print(d.right, depth + 1);
            },
            [&](UnExpr const& d) {
                indent(depth);
                _os << "UnExpr(" << d.op << ")\n";
                print(d.operand, depth + 1);
            },
            [&](AssignExpr const& d) {
                indent(depth);
                _os << "AssignExpr\n";
                print(d.target, depth + 1);
                print(d.value, depth + 1);
            },
            [&](Block const& d) {
                indent(depth);
                _os << "Block(" << d.stmts.size() << " stmts)\n";
                for (auto const& s : d.stmts) {
                    print(s, depth + 1);
                }
            },
            [&](IfExpr const& d) {
                indent(depth);
                _os << "IfExpr\n";
                indent(depth + 1);
                _os << "cond:\n";
                print(d.cond, depth + 2);
                indent(depth + 1);
                _os << "then:\n";
                print(d.then_, depth + 2);
                if (d.else_) {
                    indent(depth + 1);
                    _os << "else:\n";
                    print(d.else_, depth + 2);
                }
            },
            [&](GuardExpr const& d) {
                indent(depth);
                _os << "GuardExpr\n";
                print(d.cond, depth + 1);
                print(d.else_, depth + 1);
            },
            [&](GuardLetExpr const& d) {
                indent(depth);
                _os << "GuardLet(" << d.name << ")\n";
                if (d.type_annot) {
                    print(d.type_annot, depth + 1);
                }
                print(d.value, depth + 1);
                print(d.else_, depth + 1);
            },
            [&](LazyExpr const& d) {
                indent(depth);
                _os << "LazyExpr\n";
                print(d.body, depth + 1);
            },
            [&](ReturnExpr const& d) {
                indent(depth);
                _os << "ReturnExpr\n";
                if (d.value) {
                    print(d.value, depth + 1);
                }
            },
            [&](ThrowExpr const& d) {
                indent(depth);
                _os << "ThrowExpr\n";
                if (d.type_) {
                    print(d.type_, depth + 1);
                }
                if (d.value) {
                    print(d.value, depth + 1);
                }
            },
            [&](LetDecl const& d) {
                indent(depth);
                _os << "LetDecl(" << d.name << (d.modifier.is_static ? " static" : "")
                    << (d.modifier.is_intrinsic ? " intrinsic" : "")
                    << (d.modifier.is_export ? " export" : "") << ")\n";
                if (d.pattern) {
                    print(d.pattern, depth + 1);
                }
                if (d.type_annot) {
                    print(d.type_annot, depth + 1);
                }
                if (d.value) {
                    print(d.value, depth + 1);
                }
            },
            [&](FuncExpr const& d) {
                indent(depth);
                _os << "FuncExpr(" << d.params.size() << " params)\n";
                if (d.type_params) {
                    print(d.type_params, depth + 1);
                }
                for (auto const& p : d.params) {
                    print_param(p, depth + 1);
                }
                if (d.return_type) {
                    indent(depth + 1);
                    _os << "ret:\n";
                    print(d.return_type, depth + 2);
                }
                print(d.body, depth + 1);
            },
            [&](StructExpr const& d) {
                indent(depth);
                _os << "StructExpr(" << d.fields.size() << " fields)\n";
                for (auto const& f : d.fields) {
                    print_struct_field(f, depth + 1);
                }
            },
            [&](EnumExpr const& d) {
                indent(depth);
                _os << "EnumExpr(" << d.cases.size() << " cases)\n";
                for (auto const& c : d.cases) {
                    indent(depth + 1);
                    _os << "Case(" << c.name << ")\n";
                    for (auto const& f : c.fields) {
                        print_struct_field(f, depth + 2);
                    }
                }
            },
            [&](ClosureExpr const& d) {
                indent(depth);
                _os << "ClosureExpr(" << d.params.size() << " params)\n";
                print(d.body, depth + 1);
            },
            [&](CaseClosure const& d) {
                indent(depth);
                _os << "CaseClosure(" << d.arms.size() << " arms)\n";
                for (auto const& arm : d.arms) {
                    print_case_arm(arm, depth + 1);
                }
            },
            [&](MatchExpr const& d) {
                indent(depth);
                _os << "MatchExpr\n";
                print(d.subject, depth + 1);
                for (auto const& arm : d.arms) {
                    print_case_arm(arm, depth + 1);
                }
            },
            [&](CallExpr const& d) {
                indent(depth);
                _os << "CallExpr(" << d.args.size() << " args)\n";
                print(d.callee, depth + 1);
                for (auto const& a : d.args) {
                    print_arg(a, depth + 1);
                }
            },
            [&](QuoteExpr const& d) {
                indent(depth);
                _os << "QuoteExpr\n";
                print(d.body, depth + 1);
            },
            [&](SpliceExpr const& d) {
                indent(depth);
                _os << "SpliceExpr\n";
                print(d.node, depth + 1);
            },
            [&](EmitExpr const& d) {
                indent(depth);
                _os << "EmitExpr\n";
                print(d.node, depth + 1);
            },
            [&](FieldAccess const& d) {
                indent(depth);
                _os << "FieldAccess(" << d.field << (d.optional ? " ?" : "") << ")\n";
                print(d.object, depth + 1);
            },
            [&](PipeExpr const& d) {
                indent(depth);
                _os << "PipeExpr\n";
                print(d.left, depth + 1);
                print(d.right, depth + 1);
            },
            [&](NullCoalExpr const& d) {
                indent(depth);
                _os << "NullCoal\n";
                print(d.opt, depth + 1);
                print(d.fallback, depth + 1);
            },
            [&](IsExpr const& d) {
                indent(depth);
                _os << "IsExpr\n";
                print(d.expr, depth + 1);
                print(d.type_expr, depth + 1);
            },
            [&](TryExpr const& d) {
                const char* kind = d.kind == TryKind::Optional ? "?"
                                   : d.kind == TryKind::Force  ? "!"
                                                               : "";
                indent(depth);
                _os << "TryExpr(try" << kind << ")\n";
                print(d.expr, depth + 1);
            },
            [&](CatchExpr const& d) {
                indent(depth);
                _os << "CatchExpr\n";
                print(d.expr, depth + 1);
                for (auto const& arm : d.arms) {
                    print_catch_arm(arm, depth + 1);
                }
            },
            [&](AwaitExpr const& d) {
                indent(depth);
                _os << "AwaitExpr\n";
                print(d.expr, depth + 1);
            },
            [&](PackBroadcast const& d) {
                indent(depth);
                _os << "PackBroadcast\n";
                print(d.expr, depth + 1);
            },
            [&](RangeExpr const& d) {
                indent(depth);
                _os << "RangeExpr(" << (d.inclusive ? "..." : "..") << ")\n";
                if (d.start) {
                    print(d.start, depth + 1);
                }
                if (d.end) {
                    print(d.end, depth + 1);
                }
            },
            [&](TupleLit const& d) {
                indent(depth);
                _os << "TupleLit(" << d.elements.size() << ")\n";
                for (auto const& e : d.elements) {
                    indent(depth + 1);
                    if (!e.name.empty()) {
                        _os << e.name << ":\n";
                    }
                    else {
                        _os << "<pos>:\n";
                    }
                    print(e.value, depth + 2);
                }
            },
            [&](DictLit const& d) {
                indent(depth);
                _os << "DictLit(" << d.entries.size() << ")\n";
                for (auto const& e : d.entries) {
                    indent(depth + 1);
                    _os << "entry:\n";
                    print(e.key, depth + 2);
                    print(e.value, depth + 2);
                }
            },
            [&](ClosureArgRef const& d) {
                indent(depth);
                _os << "ClosureArgRef(" << (d.is_all ? "$" : ("$" + std::to_string(d.index))) << ")\n";
            },
            [&](ClosureArgDynamic const& d) {
                indent(depth);
                _os << "ClosureArgDynamic\n";
                print(d.index_expr, depth + 1);
            },
            [&](ExtendDecl const& d) {
                indent(depth);
                _os << "ExtendDecl\n";
                if (d.type_params) {
                    print(d.type_params, depth + 1);
                }
                print(d.target_type, depth + 1);
                if (d.constraint) {
                    print(d.constraint, depth + 1);
                }
                for (auto const& m : d.members) {
                    print(m, depth + 1);
                }
            },
            [&](TraitDecl const& d) {
                indent(depth);
                _os << "TraitDecl(" << d.name << ")\n";
                if (d.type_params) {
                    print(d.type_params, depth + 1);
                }
                for (auto const& m : d.members) {
                    print(m, depth + 1);
                }
            },
            [&](AssociatedTypeDecl const& d) {
                indent(depth);
                _os << "AssociatedTypeDecl(" << d.name << ")\n";
                if (d.type) {
                    print(d.type, depth + 1);
                }
            },
            [&](TraitAliasDecl const& d) {
                indent(depth);
                _os << "TraitAliasDecl(" << d.name << ")\n";
                if (d.type) {
                    print(d.type, depth + 1);
                }
            },
            [&](ModuleDecl const& d) { indent(depth); _os << "ModuleDecl(" << d.path << ")\n"; },
            [&](ImportDecl const& d) {
                indent(depth);
                _os << "ImportDecl(" << d.path << (d.is_wildcard ? ".*" : "")
                    << (d.alias.empty() ? "" : " as " + d.alias) << ")\n";
            },
            [&](ExportDecl const& d) {
                indent(depth);
                _os << "ExportDecl\n";
                print(d.inner, depth + 1);
            },
            [&](MacroDecl const& d) {
                indent(depth);
                _os << "MacroDecl(" << d.name << ")" << (d.modifier.is_export ? " export" : "")
                    << (d.modifier.is_internal ? " internal" : "") << "\n";
                print(d.value, depth + 1);
            },
            [&](UseDecl const& d) {
                indent(depth);
                _os << "UseDecl(" << d.name << ")" << (d.is_expression ? " expression" : " type")
                    << (d.modifier.is_export ? " export" : "")
                    << (d.modifier.is_internal ? " internal" : "") << "\n";
                for (auto const& p : d.params) {
                    print_param(p, depth + 1);
                }
                print(d.replacement, depth + 1);
            },
            [&](Decorated const& d) {
                indent(depth);
                _os << "Decorated(@" << d.decorator << ")\n";
                for (auto const& a : d.args) {
                    print(a, depth + 1);
                }
                print(d.decl, depth + 1);
            },
            [&](ScopedAnnot const& d) {
                indent(depth);
                _os << "ScopedAnnot(" << d.name << ")\n";
                for (auto const& a : d.args) {
                    print(a, depth + 1);
                }
                print(d.inner, depth + 1);
            },
            [&](DslBlock const& d) {
                indent(depth);
                _os << "DslBlock(#" << d.plugin << ", " << dsl_block_context_name(d.context) << ", "
                    << d.tokens.size() << " tokens)\n";
            },
            [&](EmitDecl const& d) {
                indent(depth);
                _os << "EmitDecl" << (d.node ? "\n" : "(<subject>)\n");
                if (d.node) {
                    print(d.node, depth + 1);
                }
            },
            [&](NamedTypeExpr const& d) {
                indent(depth);
                _os << "NamedType(" << d.name << ")\n";
                for (auto const& a : d.args) {
                    print(a, depth + 1);
                }
            },
            [&](OptTypeExpr const& d) {
                indent(depth);
                _os << "OptType\n";
                print(d.inner, depth + 1);
            },
            [&](ThrowTypeExpr const& d) {
                indent(depth);
                _os << "ThrowType\n";
                print(d.value_type, depth + 1);
                print(d.error_type, depth + 1);
            },
            [&](AsyncTypeExpr const& d) {
                indent(depth);
                _os << "AsyncType\n";
                print(d.inner, depth + 1);
            },
            [&](MutTypeExpr const& d) {
                indent(depth);
                _os << "MutType\n";
                print(d.inner, depth + 1);
            },
            [&](RefTypeExpr const& d) {
                indent(depth);
                _os << "RefType\n";
                print(d.inner, depth + 1);
            },
            [&](PackTypeExpr const& d) {
                indent(depth);
                _os << "PackType\n";
                print(d.inner, depth + 1);
            },
            [&](OwnedTypeExpr const& d) {
                indent(depth);
                _os << "OwnedType\n";
                print(d.inner, depth + 1);
            },
            [&](SharedTypeExpr const& d) {
                indent(depth);
                _os << "SharedType\n";
                print(d.inner, depth + 1);
            },
            [&](WeakTypeExpr const& d) {
                indent(depth);
                _os << "WeakType\n";
                print(d.inner, depth + 1);
            },
            [&](UnionTypeExpr const& d) {
                indent(depth);
                _os << "UnionType\n";
                print(d.left, depth + 1);
                print(d.right, depth + 1);
            },
            [&](FuncTypeExpr const& d) {
                indent(depth);
                _os << "FuncType\n";
                for (auto const& p : d.params) {
                    print(p, depth + 1);
                }
                print(d.ret, depth + 1);
            },
            [&](DictTypeExpr const& d) {
                indent(depth);
                _os << "DictType\n";
                print(d.key, depth + 1);
                print(d.val, depth + 1);
            },
            [&](NamedTupleTypeExpr const& d) {
                indent(depth);
                _os << "NamedTupleType(" << d.fields.size() << " fields)\n";
                for (auto const& f : d.fields) {
                    print_struct_field(f, depth + 1);
                }
            },
            [&](PositionalTypeExpr const& d) {
                indent(depth);
                _os << "PositionalType(" << d.elements.size() << " elements)\n";
                for (auto const& elem : d.elements) {
                    print(elem, depth + 1);
                }
            },
            [&](InferTypeExpr const&) { indent(depth); _os << "InferType(_)\n"; },
            [&](TraitAndExpr const& d) {
                indent(depth);
                _os << "TraitAnd\n";
                print(d.left, depth + 1);
                print(d.right, depth + 1);
            },
            [&](TraitNotExpr const& d) {
                indent(depth);
                _os << "TraitNot\n";
                print(d.inner, depth + 1);
            },
            [&](AnyTypeExpr const& d) {
                indent(depth);
                _os << "AnyType\n";
                print(d.trait, depth + 1);
            },
            [&](SomeTypeExpr const& d) {
                indent(depth);
                _os << "SomeType\n";
                print(d.trait, depth + 1);
            },
            [&](GenericTypeParams const& d) {
                indent(depth);
                _os << "GenericTypeParams(" << d.params.size() << ")\n";
                for (auto const& tp : d.params) {
                    print_type_param(tp, depth + 1);
                }
                if (d.where_clause) {
                    print(d.where_clause, depth + 1);
                }
            },
            [&](WildcardPat const&) { indent(depth); _os << "WildcardPat\n"; },
            [&](BindPat const& d) { indent(depth); _os << "BindPat(" << d.name << ")\n"; },
            [&](ValuePat const& d) {
                indent(depth);
                _os << "ValuePat\n";
                print(d.expr, depth + 1);
            },
            [&](TypePat const& d) {
                indent(depth);
                _os << "TypePat(" << (d.strict ? "strict" : "compat")
                    << (d.binding.empty() ? "" : " " + d.binding) << ")\n";
                if (d.pattern) {
                    print(d.pattern, depth + 1);
                }
                print(d.type_expr, depth + 1);
            },
            [&](NestedPat const& d) {
                indent(depth);
                _os << "NestedPat\n";
                print(d.base, depth + 1);
                print(d.nested, depth + 1);
            },
            [&](NamedTuplePat const& d) {
                indent(depth);
                _os << "NamedTuplePat(" << d.fields.size() << ")\n";
                for (auto const& f : d.fields) {
                    indent(depth + 1);
                    _os << f.name << ":\n";
                    if (f.value_pat) {
                        print(f.value_pat, depth + 2);
                    }
                }
            },
            [&](ListPat const& d) {
                indent(depth);
                _os << "ListPat(" << d.elements.size() << ")\n";
                for (auto const& e : d.elements) {
                    indent(depth + 1);
                    _os << (e.is_pack ? "*" : "") << "\n";
                    print(e.pat, depth + 2);
                }
            },
            [&](auto const&) {
                // Keep a no-op fallback so adding new Node variants does not break printer builds.
            }});
}

std::string dump(Node const& node, int indent_width)
{
    std::ostringstream os;
    Printer p{os, indent_width};
    p.print(node);
    return os.str();
}

std::string dump(NodePtr const& node, int indent_width)
{
    if (!node)
    {
        return "(null)\n";
    }
    return dump(*node, indent_width);
}

} // namespace elysc::ast
