#include "node.hpp"

#include "util/overload.hpp"

#include <type_traits>

namespace elysc::ast
{

// Defined here so the compiler can see the complete Node type when generating
// destructors for variant alternatives that contain NodePtr fields.
Node::~Node() = default;

namespace
{

NodeList clone_node_list(const NodeList& nodes)
{
    NodeList out;
    out.reserve(nodes.size());
    for (const auto& node : nodes)
    {
        out.push_back(clone_node(node));
    }
    return out;
}

std::vector<NodePtr> clone_node_vector(const std::vector<NodePtr>& nodes)
{
    std::vector<NodePtr> out;
    out.reserve(nodes.size());
    for (const auto& node : nodes)
    {
        out.push_back(clone_node(node));
    }
    return out;
}

StringSegment clone_string_segment(const StringSegment& segment)
{
    return StringSegment{segment.text, clone_node(segment.expr), segment.closure_param,
                         segment.is_interp};
}

Param clone_param(const Param& param)
{
    return Param{param.name, clone_node(param.type_annot), clone_node(param.default_val),
                 param.is_ref};
}

StructField clone_struct_field(const StructField& field)
{
    return StructField{field.name, clone_node(field.type_annot)};
}

EnumCase clone_enum_case(const EnumCase& enum_case)
{
    EnumCase out;
    out.name = enum_case.name;
    out.fields.reserve(enum_case.fields.size());
    for (const auto& field : enum_case.fields)
    {
        out.fields.push_back(clone_struct_field(field));
    }
    return out;
}

TypeParam clone_type_param(const TypeParam& param)
{
    return TypeParam{param.name, clone_node(param.constraint), param.is_any};
}

Arg clone_arg(const Arg& arg)
{
    return Arg{arg.name, clone_node(arg.value), arg.is_ref};
}

CaseArm clone_case_arm(const CaseArm& arm)
{
    return CaseArm{clone_node(arm.body), clone_node(arm.guard), clone_node(arm.result)};
}

CatchArm clone_catch_arm(const CatchArm& arm)
{
    return CatchArm{clone_node(arm.type_pat), arm.binding, clone_node(arm.body)};
}

NamedTuplePat::Field clone_named_tuple_pat_field(const NamedTuplePat::Field& field)
{
    return NamedTuplePat::Field{field.name, clone_node(field.value_pat)};
}

ListPat::Elem clone_list_pat_elem(const ListPat::Elem& elem)
{
    return ListPat::Elem{clone_node(elem.pat), elem.is_pack};
}

TupleLit::Elem clone_tuple_elem(const TupleLit::Elem& elem)
{
    return TupleLit::Elem{elem.name, clone_node(elem.value)};
}

DictLit::Entry clone_dict_entry(const DictLit::Entry& entry)
{
    return DictLit::Entry{clone_node(entry.key), clone_node(entry.value)};
}

template <typename T, typename Fn>
auto clone_vector(const std::vector<T>& values, Fn clone_one)
    -> std::vector<decltype(clone_one(values.front()))>
{
    std::vector<decltype(clone_one(values.front()))> out;
    out.reserve(values.size());
    for (const auto& value : values)
    {
        out.push_back(clone_one(value));
    }
    return out;
}

NodeData clone_data(const NodeData& data)
{
    return std::visit(
        overloads{
            [](const StringLit& d) -> NodeData
            { return StringLit{clone_vector(d.segments, clone_string_segment)}; },
            [](const NamedTypeExpr& d) -> NodeData
            { return NamedTypeExpr{d.name, clone_node_vector(d.args)}; },
            [](const OptTypeExpr& d) -> NodeData { return OptTypeExpr{clone_node(d.inner)}; },
            [](const ThrowTypeExpr& d) -> NodeData
            { return ThrowTypeExpr{clone_node(d.value_type), clone_node(d.error_type)}; },
            [](const AsyncTypeExpr& d) -> NodeData { return AsyncTypeExpr{clone_node(d.inner)}; },
            [](const MutTypeExpr& d) -> NodeData { return MutTypeExpr{clone_node(d.inner)}; },
            [](const RefTypeExpr& d) -> NodeData { return RefTypeExpr{clone_node(d.inner)}; },
            [](const PackTypeExpr& d) -> NodeData { return PackTypeExpr{clone_node(d.inner)}; },
            [](const OwnedTypeExpr& d) -> NodeData { return OwnedTypeExpr{clone_node(d.inner)}; },
            [](const SharedTypeExpr& d) -> NodeData { return SharedTypeExpr{clone_node(d.inner)}; },
            [](const WeakTypeExpr& d) -> NodeData { return WeakTypeExpr{clone_node(d.inner)}; },
            [](const UnionTypeExpr& d) -> NodeData
            { return UnionTypeExpr{clone_node(d.left), clone_node(d.right)}; },
            [](const FuncTypeExpr& d) -> NodeData
            { return FuncTypeExpr{clone_node_vector(d.params), clone_node(d.ret)}; },
            [](const DictTypeExpr& d) -> NodeData
            { return DictTypeExpr{clone_node(d.key), clone_node(d.val)}; },
            [](const NamedTupleTypeExpr& d) -> NodeData
            { return NamedTupleTypeExpr{clone_vector(d.fields, clone_struct_field)}; },
            [](const PositionalTypeExpr& d) -> NodeData
            { return PositionalTypeExpr{clone_node_vector(d.elements)}; },
            [](const TraitAndExpr& d) -> NodeData
            { return TraitAndExpr{clone_node(d.left), clone_node(d.right)}; },
            [](const TraitNotExpr& d) -> NodeData { return TraitNotExpr{clone_node(d.inner)}; },
            [](const AnyTypeExpr& d) -> NodeData { return AnyTypeExpr{clone_node(d.trait)}; },
            [](const SomeTypeExpr& d) -> NodeData { return SomeTypeExpr{clone_node(d.trait)}; },
            [](const GenericTypeParams& d) -> NodeData
            {
                return GenericTypeParams{clone_vector(d.params, clone_type_param),
                                         clone_node(d.where_clause)};
            },
            [](const TypePat& d) -> NodeData
            {
                return TypePat{clone_node(d.pattern), clone_node(d.type_expr), d.strict, d.binding};
            },
            [](const NestedPat& d) -> NodeData
            { return NestedPat{clone_node(d.base), clone_node(d.nested)}; },
            [](const NamedTuplePat& d) -> NodeData
            { return NamedTuplePat{clone_vector(d.fields, clone_named_tuple_pat_field)}; },
            [](const ListPat& d) -> NodeData
            { return ListPat{clone_vector(d.elements, clone_list_pat_elem)}; },
            [](const ValuePat& d) -> NodeData { return ValuePat{clone_node(d.expr)}; },
            [](const BinExpr& d) -> NodeData
            { return BinExpr{clone_node(d.left), d.op, clone_node(d.right)}; },
            [](const UnExpr& d) -> NodeData { return UnExpr{d.op, clone_node(d.operand)}; },
            [](const AssignExpr& d) -> NodeData
            { return AssignExpr{clone_node(d.target), clone_node(d.value)}; },
            [](const Block& d) -> NodeData { return Block{clone_node_list(d.stmts)}; },
            [](const IfExpr& d) -> NodeData
            { return IfExpr{clone_node(d.cond), clone_node(d.then_), clone_node(d.else_)}; },
            [](const GuardExpr& d) -> NodeData
            { return GuardExpr{clone_node(d.cond), clone_node(d.else_)}; },
            [](const GuardLetExpr& d) -> NodeData
            {
                return GuardLetExpr{d.name, clone_node(d.type_annot), clone_node(d.value),
                                    clone_node(d.else_)};
            },
            [](const LazyExpr& d) -> NodeData { return LazyExpr{clone_node(d.body)}; },
            [](const ReturnExpr& d) -> NodeData { return ReturnExpr{clone_node(d.value)}; },
            [](const ThrowExpr& d) -> NodeData
            { return ThrowExpr{clone_node(d.type_), clone_node(d.value)}; },
            [](const RefExpr& d) -> NodeData { return RefExpr{clone_node(d.target)}; },
            [](const LetDecl& d) -> NodeData
            {
                return LetDecl{d.name,
                               clone_node(d.pattern),
                               clone_node(d.type_annot),
                               clone_node(d.value),
                               d.modifier,
                               d.is_mut,
                               d.name_escaped};
            },
            [](const FuncExpr& d) -> NodeData
            {
                return FuncExpr{clone_node(d.type_params), clone_vector(d.params, clone_param),
                                clone_node(d.return_type), clone_node(d.body), d.is_named_params};
            },
            [](const StructExpr& d) -> NodeData
            {
                return StructExpr{clone_node(d.type_params),
                                  clone_vector(d.fields, clone_struct_field)};
            },
            [](const EnumExpr& d) -> NodeData
            { return EnumExpr{clone_vector(d.cases, clone_enum_case)}; },
            [](const ClosureExpr& d) -> NodeData
            { return ClosureExpr{d.params, clone_node(d.body)}; },
            [](const CaseClosure& d) -> NodeData
            { return CaseClosure{clone_vector(d.arms, clone_case_arm)}; },
            [](const MatchExpr& d) -> NodeData
            { return MatchExpr{clone_node(d.subject), clone_vector(d.arms, clone_case_arm)}; },
            [](const CallExpr& d) -> NodeData
            { return CallExpr{clone_node(d.callee), clone_vector(d.args, clone_arg)}; },
            [](const FieldAccess& d) -> NodeData
            { return FieldAccess{clone_node(d.object), d.field, d.optional}; },
            [](const PipeExpr& d) -> NodeData
            { return PipeExpr{clone_node(d.left), clone_node(d.right)}; },
            [](const NullCoalExpr& d) -> NodeData
            { return NullCoalExpr{clone_node(d.opt), clone_node(d.fallback)}; },
            [](const IsExpr& d) -> NodeData
            { return IsExpr{clone_node(d.expr), clone_node(d.type_expr)}; },
            [](const TryExpr& d) -> NodeData { return TryExpr{clone_node(d.expr), d.kind}; },
            [](const CatchExpr& d) -> NodeData
            { return CatchExpr{clone_node(d.expr), clone_vector(d.arms, clone_catch_arm)}; },
            [](const AwaitExpr& d) -> NodeData { return AwaitExpr{clone_node(d.expr)}; },
            [](const PackBroadcast& d) -> NodeData { return PackBroadcast{clone_node(d.expr)}; },
            [](const RangeExpr& d) -> NodeData
            { return RangeExpr{clone_node(d.start), clone_node(d.end), d.inclusive}; },
            [](const TupleLit& d) -> NodeData
            { return TupleLit{clone_vector(d.elements, clone_tuple_elem)}; },
            [](const DictLit& d) -> NodeData
            { return DictLit{clone_vector(d.entries, clone_dict_entry)}; },
            [](const ClosureArgDynamic& d) -> NodeData
            { return ClosureArgDynamic{clone_node(d.index_expr)}; },
            [](const Decorated& d) -> NodeData
            { return Decorated{d.decorator, clone_node_vector(d.args), clone_node(d.decl)}; },
            [](const MacroDecl& d) -> NodeData
            { return MacroDecl{d.name, clone_node(d.value), d.modifier}; },
            [](const UseDecl& d) -> NodeData
            {
                return UseDecl{d.name, clone_vector(d.params, clone_param),
                               clone_node(d.replacement), d.modifier, d.is_expression};
            },
            [](const ScopedAnnot& d) -> NodeData
            { return ScopedAnnot{d.name, clone_node_vector(d.args), clone_node(d.inner)}; },
            [](const QuoteExpr& d) -> NodeData { return QuoteExpr{clone_node(d.body)}; },
            [](const SpliceExpr& d) -> NodeData { return SpliceExpr{clone_node(d.node)}; },
            [](const EmitExpr& d) -> NodeData { return EmitExpr{clone_node(d.node)}; },
            [](const EmitDecl& d) -> NodeData { return EmitDecl{clone_node(d.node)}; },
            [](const ExtendDecl& d) -> NodeData
            {
                return ExtendDecl{clone_node(d.type_params), clone_node(d.target_type),
                                  clone_node(d.constraint), clone_node_list(d.members)};
            },
            [](const TraitDecl& d) -> NodeData
            { return TraitDecl{d.name, clone_node(d.type_params), clone_node_list(d.members)}; },
            [](const AssociatedTypeDecl& d) -> NodeData
            { return AssociatedTypeDecl{d.name, clone_node(d.type)}; },
            [](const TraitAliasDecl& d) -> NodeData
            { return TraitAliasDecl{d.name, clone_node(d.type)}; },
            [](const ExportDecl& d) -> NodeData { return ExportDecl{clone_node(d.inner)}; },
            [](const auto& d) -> NodeData
            {
                static_assert(std::is_copy_constructible_v<std::decay_t<decltype(d)>>,
                              "AST node clone missing non-copyable variant overload");
                return d;
            }},
        data);
}

} // namespace

NodePtr clone_node(const Node* node)
{
    if (!node)
    {
        return nullptr;
    }
    return std::make_unique<Node>(node->span, clone_data(node->data));
}

NodePtr clone_node(const NodePtr& node)
{
    return clone_node(node.get());
}

} // namespace elysc::ast
