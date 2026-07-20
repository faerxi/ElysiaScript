#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "lang/ast/printer.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/parser/parser.hpp"
#include "runtime/execution_limits.hpp"

#include <filesystem>
#include <gtest/gtest.h>
#include <sstream>
#include <vector>

using namespace elysc;

static ast::NodePtr parse_expr(std::string_view src)
{
    SourceManager sm{std::string{src}};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    return p.parse_expr();
}

static ast::NodePtr parse_prog(std::string_view src)
{
    SourceManager sm{std::string{src}};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    return p.parse_program();
}

static void parse_file_ok(const std::filesystem::path& path)
{
    auto root = std::filesystem::current_path();
    while (!root.empty() && !std::filesystem::exists(root / "CMakeLists.txt"))
    {
        if (root == root.parent_path()) break;
        root = root.parent_path();
    }
    std::string err;
    auto full_path = root / path;
    auto sm = SourceManager::from_file(full_path.string(), &err);
    ASSERT_FALSE(sm.source().empty()) << err;
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto node = p.parse_program();
    ASSERT_NE(node, nullptr) << full_path;
    std::ostringstream rendered;
    diag.render(rendered, sm);
    EXPECT_FALSE(diag.has_errors()) << full_path << "\n" << rendered.str();
}

// ── Integer expression ────────────────────────────────────────────────────────
TEST(Parser, IntLit)
{
    auto node = parse_expr("42");
    ASSERT_NE(node, nullptr);
    EXPECT_TRUE(node->is<ast::IntLit>());
    EXPECT_EQ(node->get<ast::IntLit>().value, 42);
}

TEST(ParserLimits, RecursionAcceptsAtLimitAndRejectsOverLimit)
{
    auto limits = std::make_shared<ExecutionLimits>();
    limits->parser_recursion = 3;

    SourceManager accepted_source{"((1))"};
    DiagnosticEngine accepted_diag{limits};
    Lexer accepted_lexer{accepted_source, accepted_diag};
    Parser accepted_parser{accepted_lexer, accepted_diag, limits};
    EXPECT_NE(accepted_parser.parse_expr(), nullptr);
    EXPECT_FALSE(accepted_diag.has_errors());

    SourceManager rejected_source{"(((1)))"};
    DiagnosticEngine rejected_diag{limits};
    Lexer rejected_lexer{rejected_source, rejected_diag};
    Parser rejected_parser{rejected_lexer, rejected_diag, limits};
    EXPECT_EQ(rejected_parser.parse_expr(), nullptr);
    ASSERT_TRUE(rejected_diag.has_errors());
    EXPECT_EQ(rejected_diag.diagnostics().back().message, "parser recursion limit exceeded");
}

TEST(ParserLimits, AstNodeFactoryAcceptsAtLimitAndRejectsOverLimit)
{
    auto limits = std::make_shared<ExecutionLimits>();
    limits->ast_nodes = 3;

    SourceManager accepted_source{"1\n2"};
    DiagnosticEngine accepted_diag{limits};
    Lexer accepted_lexer{accepted_source, accepted_diag};
    Parser accepted_parser{accepted_lexer, accepted_diag, limits};
    EXPECT_NE(accepted_parser.parse_program(), nullptr);
    EXPECT_FALSE(accepted_diag.has_errors());

    limits = std::make_shared<ExecutionLimits>(*limits);
    limits->ast_nodes = 2;
    SourceManager rejected_source{"1\n2"};
    DiagnosticEngine rejected_diag{limits};
    Lexer rejected_lexer{rejected_source, rejected_diag};
    Parser rejected_parser{rejected_lexer, rejected_diag, limits};
    EXPECT_EQ(rejected_parser.parse_program(), nullptr);
    ASSERT_TRUE(rejected_diag.has_errors());
    EXPECT_EQ(rejected_diag.diagnostics().back().message, "AST node limit exceeded");
}

TEST(ParserLimits, InterpolationSharesAstNodeBudget)
{
    auto accepted_limits = std::make_shared<ExecutionLimits>();
    accepted_limits->ast_nodes = 2;
    SourceManager accepted_source{"\"{1}\""};
    DiagnosticEngine accepted_diag{accepted_limits};
    Lexer accepted_lexer{accepted_source, accepted_diag};
    Parser accepted_parser{accepted_lexer, accepted_diag, accepted_limits};
    EXPECT_NE(accepted_parser.parse_expr(), nullptr);
    EXPECT_FALSE(accepted_diag.has_errors());

    auto rejected_limits = std::make_shared<ExecutionLimits>(*accepted_limits);
    rejected_limits->ast_nodes = 1;
    SourceManager rejected_source{"\"{1}\""};
    DiagnosticEngine rejected_diag{rejected_limits};
    Lexer rejected_lexer{rejected_source, rejected_diag};
    Parser rejected_parser{rejected_lexer, rejected_diag, rejected_limits};
    EXPECT_EQ(rejected_parser.parse_expr(), nullptr);
    ASSERT_TRUE(rejected_diag.has_errors());
    EXPECT_EQ(rejected_diag.diagnostics().back().message, "AST node limit exceeded");
}

TEST(ParserLimits, ElseIfRecursionUsesParserBudget)
{
    constexpr std::string_view source =
        "if true { 1 } else if true { 2 } else if true { 3 } else { 4 }";
    auto accepted_limits = std::make_shared<ExecutionLimits>();
    accepted_limits->parser_recursion = 16;
    SourceManager accepted_source{std::string{source}};
    DiagnosticEngine accepted_diag{accepted_limits};
    Lexer accepted_lexer{accepted_source, accepted_diag};
    Parser accepted_parser{accepted_lexer, accepted_diag, accepted_limits};
    EXPECT_NE(accepted_parser.parse_expr(), nullptr);
    EXPECT_FALSE(accepted_diag.has_errors());

    auto rejected_limits = std::make_shared<ExecutionLimits>(*accepted_limits);
    rejected_limits->parser_recursion = 4;
    SourceManager rejected_source{std::string{source}};
    DiagnosticEngine rejected_diag{rejected_limits};
    Lexer rejected_lexer{rejected_source, rejected_diag};
    Parser rejected_parser{rejected_lexer, rejected_diag, rejected_limits};
    EXPECT_EQ(rejected_parser.parse_expr(), nullptr);
    ASSERT_TRUE(rejected_diag.has_errors());
    EXPECT_EQ(rejected_diag.diagnostics().back().message, "parser recursion limit exceeded");
}

TEST(Parser, RefTypeAnnotation)
{
    auto node = parse_prog("let x : ref Int = 1");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& stmts = node->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::LetDecl>());
    const auto& let = stmts[0]->get<ast::LetDecl>();
    ASSERT_TRUE(let.type_annot);
    ASSERT_TRUE(let.type_annot->is<ast::RefTypeExpr>());
    const auto& ref = let.type_annot->get<ast::RefTypeExpr>();
    ASSERT_TRUE(ref.inner);
    EXPECT_TRUE(ref.inner->is<ast::NamedTypeExpr>());
}

TEST(Parser, GenericTypeAnnotationUsesAngleArgs)
{
    auto node = parse_prog("let x : Pair<Int, String> = value");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& stmts = node->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::LetDecl>());
    const auto& let = stmts[0]->get<ast::LetDecl>();
    ASSERT_TRUE(let.type_annot);
    ASSERT_TRUE(let.type_annot->is<ast::NamedTypeExpr>());
    const auto& named = let.type_annot->get<ast::NamedTypeExpr>();
    EXPECT_EQ(named.name, "Pair");
    ASSERT_EQ(named.args.size(), 2u);
    EXPECT_TRUE(named.args[0]->is<ast::NamedTypeExpr>());
    EXPECT_TRUE(named.args[1]->is<ast::NamedTypeExpr>());
}

TEST(Parser, UseTypeAliasParses)
{
    auto node = parse_prog("use PairOfInts = Pair<Int, Int>");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& stmts = node->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::UseDecl>());
    const auto& use = stmts[0]->get<ast::UseDecl>();
    EXPECT_EQ(use.name, "PairOfInts");
    ASSERT_TRUE(use.replacement);
    ASSERT_TRUE(use.replacement->is<ast::NamedTypeExpr>());
}

TEST(Parser, UseExpressionAliasParses)
{
    auto node = parse_prog("use max(x : Int, y : Int) = if x > y { x } else { y }");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& stmts = node->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::UseDecl>());
    const auto& use = stmts[0]->get<ast::UseDecl>();
    EXPECT_EQ(use.name, "max");
    EXPECT_TRUE(use.is_expression);
    ASSERT_EQ(use.params.size(), 2u);
    EXPECT_EQ(use.params[0].name, "x");
    EXPECT_EQ(use.params[1].name, "y");
    ASSERT_TRUE(use.replacement);
    EXPECT_TRUE(use.replacement->is<ast::IfExpr>());
}

TEST(Parser, IntrinsicLetMayOmitEquals)
{
    auto node = parse_prog("export intrinsic let pwd : () -> Path?IOError");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& stmts = node->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::LetDecl>());
    const auto& let = stmts[0]->get<ast::LetDecl>();
    EXPECT_TRUE(let.modifier.is_intrinsic);
    EXPECT_TRUE(let.modifier.is_export);
    EXPECT_EQ(let.name, "pwd");
    EXPECT_EQ(let.value, nullptr);
}

TEST(Parser, IntrinsicLetKeepsEmptyEqualsCompatibility)
{
    auto node = parse_prog("export intrinsic let pwd : () -> Path?IOError =");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& stmts = node->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::LetDecl>());
    const auto& let = stmts[0]->get<ast::LetDecl>();
    EXPECT_TRUE(let.modifier.is_intrinsic);
    EXPECT_EQ(let.value, nullptr);
}

TEST(Parser, StandardLibrarySourcesParse)
{
    const std::vector<std::filesystem::path> paths{
        "Source/stdlib/Core.ely",        "Source/stdlib/OS.ely",
        "Source/stdlib/OS/Shell.ely",    "Source/stdlib/Collections/Query.ely",
        "Source/stdlib/Concurrency.ely", "Source/stdlib/Std/Macros.ely",
    };
    for (const auto& path : paths)
    {
        parse_file_ok(path);
    }
}

TEST(Parser, PositionalTupleTypeAnnotation)
{
    auto node = parse_prog("let x : (ref Int, Int) = value");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& stmts = node->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::LetDecl>());
    const auto& let = stmts[0]->get<ast::LetDecl>();
    ASSERT_TRUE(let.type_annot);
    ASSERT_TRUE(let.type_annot->is<ast::PositionalTypeExpr>());
    const auto& tuple = let.type_annot->get<ast::PositionalTypeExpr>();
    ASSERT_EQ(tuple.elements.size(), 2u);
    EXPECT_TRUE(tuple.elements[0]->is<ast::RefTypeExpr>());
    EXPECT_TRUE(tuple.elements[1]->is<ast::NamedTypeExpr>());
}

TEST(Parser, RefCallArgument)
{
    auto node = parse_expr("bump(ref n)");
    ASSERT_TRUE(node->is<ast::CallExpr>());
    const auto& call = node->get<ast::CallExpr>();
    ASSERT_EQ(call.args.size(), 1u);
    EXPECT_TRUE(call.args[0].is_ref);
    ASSERT_TRUE(call.args[0].value);
    EXPECT_TRUE(call.args[0].value->is<ast::Ident>());
}

TEST(Parser, NumericFieldAccessStaysLValue)
{
    auto node = parse_expr("xs.0 = 9");
    ASSERT_TRUE(node->is<ast::AssignExpr>());
    const auto& assign = node->get<ast::AssignExpr>();
    ASSERT_TRUE(assign.target);
    ASSERT_TRUE(assign.target->is<ast::FieldAccess>());
    const auto& field = assign.target->get<ast::FieldAccess>();
    EXPECT_EQ(field.field, "0");
    EXPECT_TRUE(field.object->is<ast::Ident>());
}

// ── Binary expression ─────────────────────────────────────────────────────────
TEST(Parser, BinExpr)
{
    auto node = parse_expr("1 + 2");
    ASSERT_NE(node, nullptr);
    EXPECT_TRUE(node->is<ast::BinExpr>());
    const auto& b = node->get<ast::BinExpr>();
    EXPECT_EQ(b.op, "+");
    EXPECT_TRUE(b.left->is<ast::IntLit>());
    EXPECT_TRUE(b.right->is<ast::IntLit>());
}

// ── Precedence ────────────────────────────────────────────────────────────────
TEST(Parser, Precedence_MulOverAdd)
{
    // 1 + 2 * 3  should parse as  1 + (2 * 3)
    auto node = parse_expr("1 + 2 * 3");
    ASSERT_TRUE(node->is<ast::BinExpr>());
    const auto& outer = node->get<ast::BinExpr>();
    EXPECT_EQ(outer.op, "+");
    EXPECT_TRUE(outer.right->is<ast::BinExpr>());
    EXPECT_EQ(outer.right->get<ast::BinExpr>().op, "*");
}

TEST(Parser, Precedence_AndOverOr)
{
    // a or b and c  →  a or (b and c)
    auto node = parse_expr("a or b and c");
    ASSERT_TRUE(node->is<ast::BinExpr>());
    EXPECT_EQ(node->get<ast::BinExpr>().op, "or");
    EXPECT_TRUE(node->get<ast::BinExpr>().right->is<ast::BinExpr>());
    EXPECT_EQ(node->get<ast::BinExpr>().right->get<ast::BinExpr>().op, "and");
}

// ── Unary ─────────────────────────────────────────────────────────────────────
TEST(Parser, UnaryNeg)
{
    auto node = parse_expr("-42");
    ASSERT_TRUE(node->is<ast::UnExpr>());
    EXPECT_EQ(node->get<ast::UnExpr>().op, "-");
}

TEST(Parser, UnaryNot)
{
    auto node = parse_expr("not true");
    ASSERT_TRUE(node->is<ast::UnExpr>());
    EXPECT_EQ(node->get<ast::UnExpr>().op, "not");
}

TEST(Parser, UnaryBangOperatorName)
{
    auto node = parse_expr("!ready");
    ASSERT_TRUE(node->is<ast::UnExpr>());
    EXPECT_EQ(node->get<ast::UnExpr>().op, "!");
}

// ── Let declaration ───────────────────────────────────────────────────────────
TEST(Parser, LetDecl)
{
    auto node = parse_prog("let x = 42");
    ASSERT_NE(node, nullptr);
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& blk = node->get<ast::Block>();
    ASSERT_EQ(blk.stmts.size(), 1u);
    EXPECT_TRUE(blk.stmts[0]->is<ast::LetDecl>());
    EXPECT_EQ(blk.stmts[0]->get<ast::LetDecl>().name, "x");
}

TEST(Parser, InternalLetModifier)
{
    auto node = parse_prog("internal let x = 42");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& blk = node->get<ast::Block>();
    ASSERT_EQ(blk.stmts.size(), 1u);
    ASSERT_TRUE(blk.stmts[0]->is<ast::LetDecl>());
    const auto& let = blk.stmts[0]->get<ast::LetDecl>();
    EXPECT_TRUE(let.modifier.is_internal);
    EXPECT_FALSE(let.modifier.is_export);
}

TEST(Parser, RejectsMixedExportAndInternalVisibility)
{
    SourceManager sm{"export internal let x = 42"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    (void)p.parse_program();
    EXPECT_TRUE(diag.has_errors());
}

// ── If expression ─────────────────────────────────────────────────────────────
TEST(Parser, IfElse)
{
    auto node = parse_expr("if x > 0 { 1 } else { 0 }");
    ASSERT_TRUE(node->is<ast::IfExpr>());
}

TEST(Parser, IfConditionDoesNotConsumeThenBlockAsTrailingClosure)
{
    auto node = parse_expr("if flag { id(ref x) } else { id(ref x) }");
    ASSERT_TRUE(node->is<ast::IfExpr>());
    const auto& if_expr = node->get<ast::IfExpr>();
    ASSERT_TRUE(if_expr.then_);
    ASSERT_TRUE(if_expr.else_);
    EXPECT_TRUE(if_expr.then_->is<ast::Block>());
    EXPECT_TRUE(if_expr.else_->is<ast::Block>());
}

// ── Block ─────────────────────────────────────────────────────────────────────
TEST(Parser, Block)
{
    auto node = parse_expr("{ let x = 1; x + 1 }");
    ASSERT_TRUE(node->is<ast::Block>());
    EXPECT_EQ(node->get<ast::Block>().stmts.size(), 2u);
}

// ── Function expression ───────────────────────────────────────────────────────
TEST(Parser, FuncExpr)
{
    auto node = parse_prog("let f = func (.x Int) -> Int { x * 2 }");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& blk = node->get<ast::Block>();
    ASSERT_EQ(blk.stmts.size(), 1u);
    const auto& let = blk.stmts[0]->get<ast::LetDecl>();
    EXPECT_EQ(let.name, "f");
    EXPECT_TRUE(let.value->is<ast::FuncExpr>());
    EXPECT_EQ(let.value->get<ast::FuncExpr>().params.size(), 1u);
}

TEST(Parser, FuncExprRejectsMixedNamedAndPositionalParameters)
{
    SourceManager sm{"let f = func (.x Int, String) -> Int { 1 }"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    (void)p.parse_program();
    EXPECT_TRUE(diag.has_errors());
}

TEST(Parser, FuncExprRejectsMixedPositionalAndNamedParameters)
{
    SourceManager sm{"let f = func (Int, .y String) -> Int { 1 }"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    (void)p.parse_program();
    EXPECT_TRUE(diag.has_errors());
}

// ── Closure ───────────────────────────────────────────────────────────────────
TEST(Parser, Closure)
{
    auto node = parse_expr("{ x -> x + 1 }");
    EXPECT_TRUE(node->is<ast::ClosureExpr>());
}

TEST(Parser, ClosureRejectsNamedParameterSyntax)
{
    SourceManager sm{"{ x, .y -> x + y }"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    (void)p.parse_expr();
    EXPECT_TRUE(diag.has_errors());
}

TEST(Parser, DiagnosticQuotesKeywordsButNotNaturalTokenNames)
{
    SourceManager sm{"let"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    (void)p.parse_expr();
    ASSERT_TRUE(diag.has_errors());
    ASSERT_FALSE(diag.diagnostics().empty());
    EXPECT_EQ(diag.diagnostics().front().message, "unexpected token 'let'");
}

TEST(Parser, ThrowExpressionParsesTypedPayload)
{
    auto node = parse_expr("throw IOError message");
    ASSERT_TRUE(node->is<ast::ThrowExpr>());
    const auto& expr = node->get<ast::ThrowExpr>();
    ASSERT_TRUE(expr.type_);
    ASSERT_TRUE(expr.type_->is<ast::Ident>());
    EXPECT_EQ(expr.type_->get<ast::Ident>().name, "IOError");
    ASSERT_TRUE(expr.value);
    ASSERT_TRUE(expr.value->is<ast::Ident>());
    EXPECT_EQ(expr.value->get<ast::Ident>().name, "message");
}

TEST(Parser, ThrowExpressionParsesLowercaseIdentifierAsPayload)
{
    auto node = parse_expr("throw message");
    ASSERT_TRUE(node->is<ast::ThrowExpr>());
    const auto& expr = node->get<ast::ThrowExpr>();
    EXPECT_FALSE(expr.type_);
    ASSERT_TRUE(expr.value);
    ASSERT_TRUE(expr.value->is<ast::Ident>());
    EXPECT_EQ(expr.value->get<ast::Ident>().name, "message");
}

TEST(Parser, CatchAllHandlerBindingParses)
{
    auto node = parse_expr("read() catch { e -> e }");
    ASSERT_TRUE(node->is<ast::CatchExpr>());
    const auto& expr = node->get<ast::CatchExpr>();
    ASSERT_EQ(expr.arms.size(), 1u);
    EXPECT_FALSE(expr.arms[0].type_pat);
    EXPECT_EQ(expr.arms[0].binding, "e");
    ASSERT_TRUE(expr.arms[0].body);
    EXPECT_TRUE(expr.arms[0].body->is<ast::Ident>());
}

TEST(Parser, CatchDefaultParses)
{
    auto node = parse_expr("read() catch { 0 }");
    ASSERT_TRUE(node->is<ast::CatchExpr>());
    const auto& expr = node->get<ast::CatchExpr>();
    ASSERT_EQ(expr.arms.size(), 1u);
    EXPECT_FALSE(expr.arms[0].type_pat);
    EXPECT_TRUE(expr.arms[0].binding.empty());
    ASSERT_TRUE(expr.arms[0].body);
}

TEST(Parser, TypedCatchWithoutBindingParses)
{
    auto node = parse_expr("read() catch IOError { 0 }");
    ASSERT_TRUE(node->is<ast::CatchExpr>());
    const auto& expr = node->get<ast::CatchExpr>();
    ASSERT_EQ(expr.arms.size(), 1u);
    ASSERT_TRUE(expr.arms[0].type_pat);
    ASSERT_TRUE(expr.arms[0].type_pat->is<ast::NamedTypeExpr>());
    EXPECT_EQ(expr.arms[0].type_pat->get<ast::NamedTypeExpr>().name, "IOError");
    EXPECT_TRUE(expr.arms[0].binding.empty());
    ASSERT_TRUE(expr.arms[0].body);
}

// ── Call expression ───────────────────────────────────────────────────────────
TEST(Parser, CallExpr)
{
    auto node = parse_expr("f(42)");
    ASSERT_TRUE(node->is<ast::CallExpr>());
    EXPECT_EQ(node->get<ast::CallExpr>().args.size(), 1u);
}

// ── Field access ──────────────────────────────────────────────────────────────
TEST(Parser, FieldAccess)
{
    auto node = parse_expr("x.name");
    ASSERT_TRUE(node->is<ast::FieldAccess>());
    EXPECT_EQ(node->get<ast::FieldAccess>().field, "name");
    EXPECT_FALSE(node->get<ast::FieldAccess>().optional);
}

TEST(Parser, OptChain)
{
    auto node = parse_expr("x?.name");
    ASSERT_TRUE(node->is<ast::FieldAccess>());
    EXPECT_TRUE(node->get<ast::FieldAccess>().optional);
}

// ── Pipe expression ───────────────────────────────────────────────────────────
TEST(Parser, PipeExpr)
{
    auto node = parse_expr("x |> f");
    ASSERT_TRUE(node->is<ast::PipeExpr>());
}

TEST(Parser, MultilinePipeExpr)
{
    auto node = parse_prog("let y = x\n    |> f");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& stmts = node->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::LetDecl>());
    const auto& let = stmts[0]->get<ast::LetDecl>();
    ASSERT_TRUE(let.value);
    EXPECT_TRUE(let.value->is<ast::PipeExpr>());
}

TEST(Parser, PipeExprWithTrailingClosureCall)
{
    auto node = parse_expr("xs |> map { $0 }");
    ASSERT_TRUE(node->is<ast::PipeExpr>());
    const auto& pipe = node->get<ast::PipeExpr>();
    ASSERT_TRUE(pipe.right);
    EXPECT_TRUE(pipe.right->is<ast::CallExpr>());
}

TEST(Parser, ClosureLetBeforePipeExpr)
{
    auto node = parse_prog("let double = { $0 * 2 }\n21 |> double");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& stmts = node->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 2u);
    ASSERT_TRUE(stmts[0]->is<ast::LetDecl>());
    ASSERT_TRUE(stmts[1]->is<ast::PipeExpr>());
}

TEST(Parser, OpenRangePipeExpr)
{
    auto node = parse_prog("let r = 1..\n    |> take 5");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& stmts = node->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::LetDecl>());
    const auto& let = stmts[0]->get<ast::LetDecl>();
    ASSERT_TRUE(let.value);
    ASSERT_TRUE(let.value->is<ast::PipeExpr>());
    const auto& pipe = let.value->get<ast::PipeExpr>();
    ASSERT_TRUE(pipe.left);
    ASSERT_TRUE(pipe.left->is<ast::RangeExpr>());
    EXPECT_FALSE(pipe.left->get<ast::RangeExpr>().end);
}

TEST(Parser, DslBlockExpressionCapturesTokens)
{
    auto node = parse_expr("#query {: from x in users :}");
    ASSERT_TRUE(node->is<ast::DslBlock>());
    const auto& block = node->get<ast::DslBlock>();
    EXPECT_EQ(block.plugin, "query");
    EXPECT_EQ(block.context, ast::DslBlockContext::Expression);
    ASSERT_EQ(block.tokens.size(), 4u);
    EXPECT_EQ(block.tokens[0].kind, TokenKind::Identifier);
    EXPECT_EQ(block.tokens[0].text, "from");
    EXPECT_EQ(block.tokens[3].kind, TokenKind::Identifier);
    EXPECT_EQ(block.tokens[3].text, "users");
}

TEST(Parser, DslBlockExpressionAllowsOrdinaryBraces)
{
    auto node = parse_expr("#shell {: run { nested } :}");
    ASSERT_TRUE(node->is<ast::DslBlock>());
    const auto& block = node->get<ast::DslBlock>();
    ASSERT_EQ(block.tokens.size(), 4u);
    EXPECT_EQ(block.tokens[1].kind, TokenKind::LBrace);
    EXPECT_EQ(block.tokens[3].kind, TokenKind::RBrace);
}

TEST(Parser, DslBlockExpressionCapturesNestedDslBlock)
{
    auto node = parse_expr("#outer {: before #inner {: value :} after :}");
    ASSERT_TRUE(node->is<ast::DslBlock>());
    const auto& block = node->get<ast::DslBlock>();
    ASSERT_EQ(block.tokens.size(), 7u);
    EXPECT_EQ(block.tokens[0].text, "before");
    EXPECT_EQ(block.tokens[1].kind, TokenKind::Hash);
    EXPECT_EQ(block.tokens[2].text, "inner");
    EXPECT_EQ(block.tokens[3].kind, TokenKind::DslOpen);
    EXPECT_EQ(block.tokens[3].text, "{:");
    EXPECT_EQ(block.tokens[5].kind, TokenKind::DslClose);
    EXPECT_EQ(block.tokens[5].text, ":}");
    EXPECT_EQ(block.tokens[6].text, "after");
}

TEST(Parser, DslBlockExpressionReportsUnterminatedBlock)
{
    SourceManager sm{"#query {: from users"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto node = p.parse_expr();
    ASSERT_TRUE(node->is<ast::DslBlock>());
    EXPECT_TRUE(diag.has_errors());
}

TEST(Parser, DslBlockTypePositionCapturesTokens)
{
    SourceManager sm{"#type {: Optional Int :}"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto node = p.parse_type();
    ASSERT_TRUE(node->is<ast::DslBlock>());
    const auto& block = node->get<ast::DslBlock>();
    EXPECT_EQ(block.plugin, "type");
    EXPECT_EQ(block.context, ast::DslBlockContext::Type);
    ASSERT_EQ(block.tokens.size(), 2u);
    EXPECT_EQ(block.tokens[0].text, "Optional");
    EXPECT_EQ(block.tokens[1].text, "Int");
}

TEST(Parser, DslBlockPatternPositionCapturesTokens)
{
    SourceManager sm{"#pat {: head *tail :}"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto node = p.parse_pattern();
    ASSERT_TRUE(node->is<ast::DslBlock>());
    const auto& block = node->get<ast::DslBlock>();
    EXPECT_EQ(block.plugin, "pat");
    EXPECT_EQ(block.context, ast::DslBlockContext::Pattern);
    ASSERT_EQ(block.tokens.size(), 3u);
    EXPECT_EQ(block.tokens[0].text, "head");
    EXPECT_EQ(block.tokens[1].kind, TokenKind::Star);
    EXPECT_EQ(block.tokens[2].text, "tail");
}

TEST(Parser, DslBlockDeclarationPositionCapturesTokens)
{
    auto node = parse_prog("#decl {: let `x` = 001 :}");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& stmts = node->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::DslBlock>());
    const auto& block = stmts[0]->get<ast::DslBlock>();
    EXPECT_EQ(block.plugin, "decl");
    EXPECT_EQ(block.context, ast::DslBlockContext::Declaration);
    ASSERT_EQ(block.tokens.size(), 4u);
    EXPECT_EQ(block.tokens[0].kind, TokenKind::Let);
    EXPECT_EQ(block.tokens[0].text, "let");
    EXPECT_EQ(block.tokens[1].text, "`x`");
    EXPECT_EQ(block.tokens[2].kind, TokenKind::Eq);
    EXPECT_EQ(block.tokens[2].text, "=");
    EXPECT_EQ(block.tokens[3].text, "001");
}

TEST(Parser, QuoteExpressionParsesAsMetaNodePhase8)
{
    auto node = parse_expr("quote { let y = x + 1; y }");
    ASSERT_TRUE(node->is<ast::QuoteExpr>());
    const auto& quote = node->get<ast::QuoteExpr>();
    ASSERT_TRUE(quote.body);
    ASSERT_TRUE(quote.body->is<ast::Block>());
    const auto& stmts = quote.body->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 2u);
    EXPECT_TRUE(stmts[0]->is<ast::LetDecl>());
    EXPECT_TRUE(stmts[1]->is<ast::Ident>());
}

TEST(Parser, SpliceAndEmitCallsParseAsMetaNodesPhase8)
{
    auto splice = parse_expr("splice(original)");
    ASSERT_TRUE(splice->is<ast::SpliceExpr>());
    ASSERT_TRUE(splice->get<ast::SpliceExpr>().node);
    EXPECT_TRUE(splice->get<ast::SpliceExpr>().node->is<ast::Ident>());

    auto emit = parse_expr("emit(decl)");
    ASSERT_TRUE(emit->is<ast::EmitExpr>());
    ASSERT_TRUE(emit->get<ast::EmitExpr>().node);
    EXPECT_TRUE(emit->get<ast::EmitExpr>().node->is<ast::Ident>());
}

TEST(Parser, MacroDeclarationParsesPhase2)
{
    auto node = parse_prog("export macro query = parseDsl()");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& stmts = node->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::MacroDecl>());
    const auto& macro = stmts[0]->get<ast::MacroDecl>();
    EXPECT_EQ(macro.name, "query");
    EXPECT_TRUE(macro.modifier.is_macro);
    EXPECT_TRUE(macro.modifier.is_export);
    ASSERT_TRUE(macro.value);
    EXPECT_TRUE(macro.value->is<ast::CallExpr>());
}

TEST(Parser, QualifiedDecoratorAndDslNamesParsePhase2)
{
    auto decorated_prog = parse_prog("@CLI.command let grep = func () { 0 }");
    ASSERT_TRUE(decorated_prog->is<ast::Block>());
    const auto& decorated_stmts = decorated_prog->get<ast::Block>().stmts;
    ASSERT_EQ(decorated_stmts.size(), 1u);
    ASSERT_TRUE(decorated_stmts[0]->is<ast::Decorated>());
    EXPECT_EQ(decorated_stmts[0]->get<ast::Decorated>().decorator, "CLI.command");

    auto dsl = parse_expr("#Queries.query {: select x :}");
    ASSERT_TRUE(dsl->is<ast::DslBlock>());
    EXPECT_EQ(dsl->get<ast::DslBlock>().plugin, "Queries.query");
}

TEST(Parser, EmitDeclarationFormsParsePhase2)
{
    auto bare = parse_prog("emit");
    ASSERT_TRUE(bare->is<ast::Block>());
    const auto& bare_stmts = bare->get<ast::Block>().stmts;
    ASSERT_EQ(bare_stmts.size(), 1u);
    ASSERT_TRUE(bare_stmts[0]->is<ast::EmitDecl>());
    EXPECT_FALSE(bare_stmts[0]->get<ast::EmitDecl>().node);

    auto value = parse_prog("emit decl");
    ASSERT_TRUE(value->is<ast::Block>());
    const auto& value_stmts = value->get<ast::Block>().stmts;
    ASSERT_EQ(value_stmts.size(), 1u);
    ASSERT_TRUE(value_stmts[0]->is<ast::EmitDecl>());
    ASSERT_TRUE(value_stmts[0]->get<ast::EmitDecl>().node);
    EXPECT_TRUE(value_stmts[0]->get<ast::EmitDecl>().node->is<ast::Ident>());

    auto quoted = parse_prog("emit quote { let x = 1 }");
    ASSERT_TRUE(quoted->is<ast::Block>());
    const auto& quoted_stmts = quoted->get<ast::Block>().stmts;
    ASSERT_EQ(quoted_stmts.size(), 1u);
    ASSERT_TRUE(quoted_stmts[0]->is<ast::EmitDecl>());
    ASSERT_TRUE(quoted_stmts[0]->get<ast::EmitDecl>().node);
    EXPECT_TRUE(quoted_stmts[0]->get<ast::EmitDecl>().node->is<ast::QuoteExpr>());
}

// ── Range ─────────────────────────────────────────────────────────────────────
TEST(Parser, RangeExclusive)
{
    auto node = parse_expr("1..10");
    ASSERT_TRUE(node->is<ast::RangeExpr>());
    EXPECT_FALSE(node->get<ast::RangeExpr>().inclusive);
}

TEST(Parser, RangeInclusive)
{
    auto node = parse_expr("1...10");
    ASSERT_TRUE(node->is<ast::RangeExpr>());
    EXPECT_TRUE(node->get<ast::RangeExpr>().inclusive);
}

// ── Null coalescing ───────────────────────────────────────────────────────────
TEST(Parser, NullCoal)
{
    auto node = parse_expr("x ?? 0");
    ASSERT_TRUE(node->is<ast::NullCoalExpr>());
}

// ── Match expression ──────────────────────────────────────────────────────────
TEST(Parser, MatchExpr)
{
    auto node = parse_expr("match x { case _ -> 0 }");
    ASSERT_TRUE(node->is<ast::MatchExpr>());
    EXPECT_EQ(node->get<ast::MatchExpr>().arms.size(), 1u);
}

// ── Pattern: wildcard ─────────────────────────────────────────────────────────
TEST(Parser, WildcardPattern)
{
    SourceManager sm{"_"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto node = p.parse_pattern();
    EXPECT_TRUE(node->is<ast::WildcardPat>());
}

// ── Pattern: type predicate ───────────────────────────────────────────────────
TEST(Parser, TypePat)
{
    SourceManager sm{": Int"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto node = p.parse_pattern();
    ASSERT_TRUE(node->is<ast::TypePat>());
    ASSERT_TRUE(node->get<ast::TypePat>().type_expr->is<ast::NamedTypeExpr>());
    EXPECT_EQ(node->get<ast::TypePat>().type_expr->get<ast::NamedTypeExpr>().name, "Int");
}

TEST(Parser, StrictTypePat)
{
    SourceManager sm{"Int i"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto node = p.parse_pattern();
    ASSERT_TRUE(node->is<ast::TypePat>());
    EXPECT_TRUE(node->get<ast::TypePat>().strict);
    EXPECT_EQ(node->get<ast::TypePat>().binding, "i");
}

TEST(Parser, NestedTypePat)
{
    SourceManager sm{"x : Int"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto node = p.parse_pattern();
    ASSERT_TRUE(node->is<ast::TypePat>());
    ASSERT_TRUE(node->get<ast::TypePat>().pattern);
    EXPECT_TRUE(node->get<ast::TypePat>().pattern->is<ast::BindPat>());
}

TEST(Parser, NamedTupleFieldTypePat)
{
    SourceManager sm{"(.x : Int, .y : String)"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto node = p.parse_pattern();
    ASSERT_TRUE(node->is<ast::NamedTuplePat>());
    const auto& fields = node->get<ast::NamedTuplePat>().fields;
    ASSERT_EQ(fields.size(), 2u);
    ASSERT_TRUE(fields[0].value_pat);
    EXPECT_TRUE(fields[0].value_pat->is<ast::TypePat>());
}

TEST(Parser, NestedPercentPat)
{
    SourceManager sm{"v%(.x, .y)"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto node = p.parse_pattern();
    ASSERT_TRUE(node->is<ast::NestedPat>());
    EXPECT_TRUE(node->get<ast::NestedPat>().base->is<ast::BindPat>());
    EXPECT_TRUE(node->get<ast::NestedPat>().nested->is<ast::NamedTuplePat>());
}

TEST(Parser, NamedTupleFieldNestedPercentPat)
{
    SourceManager sm{"(.x%(a, b), .y)"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto node = p.parse_pattern();
    ASSERT_TRUE(node->is<ast::NamedTuplePat>());
    const auto& fields = node->get<ast::NamedTuplePat>().fields;
    ASSERT_EQ(fields.size(), 2u);
    ASSERT_TRUE(fields[0].value_pat);
    EXPECT_TRUE(fields[0].value_pat->is<ast::NestedPat>());
}

TEST(Parser, LetPatternBinding)
{
    auto node = parse_prog("let (u, v%(.x, .y)) = (42, (.x 0, .y \"abc\"))");
    ASSERT_TRUE(node->is<ast::Block>());
    const auto& stmts = node->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::LetDecl>());
    EXPECT_TRUE(stmts[0]->get<ast::LetDecl>().pattern);
    EXPECT_TRUE(stmts[0]->get<ast::LetDecl>().pattern->is<ast::ListPat>());
}

TEST(Parser, ListPatternRejectsMultiplePacks)
{
    SourceManager sm{"(head, *middle, *tail)"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    (void)p.parse_pattern();
    EXPECT_TRUE(diag.has_errors());
}

// ── AST dump smoke-test ───────────────────────────────────────────────────────
TEST(Parser, DumpDoesNotCrash)
{
    auto node = parse_prog(R"(
        let x = 42
        let y = x + 1
        print(y)
    )");
    EXPECT_NO_THROW({
        auto str = ast::dump(node);
        EXPECT_FALSE(str.empty());
    });
}
