#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "lang/lexer/lexer.hpp"

#include <array>
#include <gtest/gtest.h>
#include <meta>
#include <utility>

using namespace elysc;

namespace
{

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#endif

consteval auto all_token_kinds()
{
    static constexpr auto enumerators = std::define_static_array(enumerators_of(^^TokenKind));
    std::array<TokenKind, enumerators.size()> kinds{};
    template for (constexpr auto enumerator : enumerators)
    {
        constexpr auto kind = extract<TokenKind>(enumerator);
        kinds[std::to_underlying(kind)] = kind;
    }
    return kinds;
}

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

constexpr auto kAllTokenKinds = all_token_kinds();

} // namespace

static std::vector<Token> lex(std::string_view src)
{
    SourceManager sm{std::string{src}};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    return lex.tokenize_all();
}

static std::vector<TokenKind> kinds(std::string_view src)
{
    auto toks = lex(src);
    std::vector<TokenKind> ks;
    for (const auto& t : toks)
    {
        ks.push_back(t.kind);
    }
    return ks;
}

// ── Integer literals ──────────────────────────────────────────────────────────
TEST(Lexer, DecimalInt)
{
    auto toks = lex("42");
    ASSERT_EQ(toks.size(), 3u); // int, semicolon (ASI), eof
    EXPECT_EQ(toks[0].kind, TokenKind::Integral);
    EXPECT_EQ(toks[0].int_val, 42);
}

TEST(Lexer, HexInt)
{
    auto toks = lex("0xFF");
    EXPECT_EQ(toks[0].kind, TokenKind::Integral);
    EXPECT_EQ(toks[0].int_val, 255);
}

TEST(Lexer, BinaryInt)
{
    auto toks = lex("0b1010");
    EXPECT_EQ(toks[0].kind, TokenKind::Integral);
    EXPECT_EQ(toks[0].int_val, 10);
}

// ── Float literals ────────────────────────────────────────────────────────────
TEST(Lexer, FloatBasic)
{
    auto toks = lex("3.14");
    EXPECT_EQ(toks[0].kind, TokenKind::Decimal);
    EXPECT_DOUBLE_EQ(toks[0].float_val, 3.14);
}

TEST(Lexer, FloatExp)
{
    auto toks = lex("1.0e-9");
    EXPECT_EQ(toks[0].kind, TokenKind::Decimal);
    EXPECT_DOUBLE_EQ(toks[0].float_val, 1.0e-9);
}

// ── String literals ───────────────────────────────────────────────────────────
TEST(Lexer, PlainString)
{
    auto toks = lex("\"hello world\"");
    EXPECT_EQ(toks[0].kind, TokenKind::String);
    ASSERT_EQ(toks[0].segments.size(), 1u);
    EXPECT_EQ(toks[0].segments[0].text, "hello world");
    EXPECT_FALSE(toks[0].segments[0].is_interp);
}

TEST(Lexer, InterpolatedString)
{
    auto toks = lex("\"x = {x * 2}\"");
    EXPECT_EQ(toks[0].kind, TokenKind::String);
    ASSERT_GE(toks[0].segments.size(), 2u);
    EXPECT_EQ(toks[0].segments[0].text, "x = ");
    EXPECT_TRUE(toks[0].segments[1].is_interp);
    EXPECT_EQ(toks[0].segments[1].interp_src, "x * 2");
}

TEST(Lexer, ClosureInterpolatedString)
{
    auto toks = lex("\"result = {y -> y * y}\"");
    EXPECT_EQ(toks[0].kind, TokenKind::String);
    // Find the interp segment
    bool found = false;
    for (const auto& seg : toks[0].segments)
    {
        if (seg.is_interp && !seg.closure_param.empty())
        {
            EXPECT_EQ(seg.closure_param, "y");
            found = true;
        }
    }
    EXPECT_TRUE(found);
}

// ── Path literals ─────────────────────────────────────────────────────────────
TEST(Lexer, PathLit)
{
    auto toks = lex("'usr/local/bin'");
    EXPECT_EQ(toks[0].kind, TokenKind::Path);
    EXPECT_EQ(toks[0].string_val, "usr/local/bin");
}

// ── Bool / reserved ───────────────────────────────────────────────────────────
TEST(Lexer, BoolTrue)
{
    EXPECT_EQ(kinds("true")[0], TokenKind::True);
}
TEST(Lexer, BoolFalse)
{
    EXPECT_EQ(kinds("false")[0], TokenKind::False);
}
TEST(Lexer, Empty)
{
    EXPECT_EQ(kinds("empty")[0], TokenKind::Empty);
}
TEST(Lexer, Nil)
{
    EXPECT_EQ(kinds("nil")[0], TokenKind::Nil);
}

// ── Keywords ──────────────────────────────────────────────────────────────────
TEST(Lexer, Keywords)
{
    EXPECT_EQ(kinds("let")[0], TokenKind::Let);
    EXPECT_EQ(kinds("func")[0], TokenKind::Func);
    EXPECT_EQ(kinds("struct")[0], TokenKind::Struct);
    EXPECT_EQ(kinds("if")[0], TokenKind::If);
    EXPECT_EQ(kinds("match")[0], TokenKind::Match);
    EXPECT_EQ(kinds("throw")[0], TokenKind::Throw);
    EXPECT_EQ(kinds("try")[0], TokenKind::Try);
    EXPECT_EQ(kinds("catch")[0], TokenKind::Catch);
    EXPECT_EQ(kinds("macro")[0], TokenKind::Macro);
    EXPECT_EQ(kinds("emit")[0], TokenKind::Emit);
    EXPECT_EQ(kinds("ref")[0], TokenKind::Ref);
    EXPECT_EQ(kinds("self")[0], TokenKind::Self);
}

TEST(Lexer, TokenKindAnnotations)
{
    EXPECT_TRUE(token_kind_has(TokenKind::Integral, TKA_Literal));
    EXPECT_TRUE(token_kind_has(TokenKind::Integral, TKA_SemicolonTrigger));
    EXPECT_TRUE(token_kind_has(TokenKind::Plus, TKA_Symbol));
    EXPECT_TRUE(token_kind_has(TokenKind::Plus, TKA_Binary));
    EXPECT_FALSE(token_kind_has(TokenKind::Plus, TKA_Keyword));
    EXPECT_TRUE(token_kind_has(TokenKind::Let, TKA_Keyword));
    EXPECT_FALSE(token_kind_has(TokenKind::Let, TKA_SemicolonTrigger));
    EXPECT_EQ(token_kind_name(TokenKind::Integral), "integer literal");
    EXPECT_EQ(token_kind_name(TokenKind::Let), "let");
    EXPECT_EQ(token_kind_name(TokenKind::True), "true");
    EXPECT_EQ(token_kind_name(TokenKind::Throw), "throw");
    EXPECT_EQ(token_kind_name(TokenKind::Macro), "macro");
    EXPECT_EQ(token_kind_name(TokenKind::Emit), "emit");
    EXPECT_EQ(token_kind_name(TokenKind::Plus), "'+'");
    EXPECT_EQ(token_kind_name(TokenKind::DslOpen), "'{:'");
    EXPECT_EQ(token_kind_name(TokenKind::DslClose), "':}'");
    EXPECT_EQ(token_kind_name(TokenKind::NullCoal), "'?"
                                                    "?'");

    Token value_token;
    value_token.kind = TokenKind::Integral;
    EXPECT_TRUE(value_token.triggers_semicolon());

    Token keyword_token;
    keyword_token.kind = TokenKind::Let;
    EXPECT_FALSE(keyword_token.triggers_semicolon());
}

TEST(Lexer, EveryTokenKindHasExactlyOneCategory)
{
    for (TokenKind kind : kAllTokenKinds)
    {
        int categories = 0;
        categories += token_kind_has(kind, TKA_Literal) ? 1 : 0;
        categories += token_kind_has(kind, TKA_Symbol) ? 1 : 0;
        categories += token_kind_has(kind, TKA_Keyword) ? 1 : 0;
        categories += token_kind_has(kind, TKA_Special) ? 1 : 0;

        EXPECT_EQ(categories, 1) << token_kind_name(kind);
    }
}

TEST(Lexer, TokenKindCategoryBoundaries)
{
    EXPECT_TRUE(token_kind_has(TokenKind::Identifier, TKA_Symbol));
    EXPECT_TRUE(token_kind_has(TokenKind::Plus, TKA_Symbol));
    EXPECT_TRUE(token_kind_has(TokenKind::PipeArrow, TKA_Symbol));
    EXPECT_TRUE(token_kind_has(TokenKind::DotDot, TKA_Symbol));
    EXPECT_FALSE(token_kind_has(TokenKind::Plus, TKA_Special));

    EXPECT_TRUE(token_kind_has(TokenKind::LParen, TKA_Special));
    EXPECT_TRUE(token_kind_has(TokenKind::Arrow, TKA_Special));
    EXPECT_TRUE(token_kind_has(TokenKind::PathSep, TKA_Special));
    EXPECT_TRUE(token_kind_has(TokenKind::DslOpen, TKA_Special));
    EXPECT_TRUE(token_kind_has(TokenKind::DslClose, TKA_Special));
    EXPECT_TRUE(token_kind_has(TokenKind::Eof, TKA_Special));
    EXPECT_FALSE(token_kind_has(TokenKind::LParen, TKA_Symbol));
}

TEST(Lexer, QueryDslWordsAreIdentifiers)
{
    for (std::string_view word :
         {"from", "select", "order", "group", "join", "on", "into", "take", "by"})
    {
        auto toks = lex(word);
        ASSERT_GE(toks.size(), 1u) << word;
        EXPECT_EQ(toks[0].kind, TokenKind::Identifier) << word;
        EXPECT_EQ(toks[0].string_val, word) << word;
    }
}

// ── Operators ─────────────────────────────────────────────────────────────────
TEST(Lexer, Arrow)
{
    EXPECT_EQ(kinds("->")[0], TokenKind::Arrow);
}
TEST(Lexer, PipeArrow)
{
    EXPECT_EQ(kinds("|>")[0], TokenKind::PipeArrow);
}

TEST(Lexer, BinaryOperatorsSuppressAsi)
{
    auto ks = kinds("x\n    |> f");
    ASSERT_GE(ks.size(), 4u);
    EXPECT_EQ(ks[0], TokenKind::Identifier);
    EXPECT_EQ(ks[1], TokenKind::PipeArrow);
    EXPECT_EQ(ks[2], TokenKind::Identifier);

    ks = kinds("x\n    + y");
    ASSERT_GE(ks.size(), 4u);
    EXPECT_EQ(ks[0], TokenKind::Identifier);
    EXPECT_EQ(ks[1], TokenKind::Plus);
    EXPECT_EQ(ks[2], TokenKind::Identifier);

    ks = kinds("x\n    and y");
    ASSERT_GE(ks.size(), 4u);
    EXPECT_EQ(ks[0], TokenKind::Identifier);
    EXPECT_EQ(ks[1], TokenKind::And);
    EXPECT_EQ(ks[2], TokenKind::Identifier);
}

TEST(Lexer, AsiLookaheadDoesNotDiagnoseExpressionStarts)
{
    SourceManager sm{"let double = { $0 * 2 }\n21 |> double"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    auto toks = lexer.tokenize_all();
    EXPECT_FALSE(diag.has_errors());
    bool saw_integer_expr = false;
    for (const auto& tok : toks)
    {
        saw_integer_expr = saw_integer_expr ||
                           (tok.kind == TokenKind::Integral && tok.int_val == 21);
    }
    EXPECT_TRUE(saw_integer_expr);
}

TEST(Lexer, NullCoal)
{
    EXPECT_EQ(kinds("??")[0], TokenKind::NullCoal);
}
TEST(Lexer, OptChain)
{
    EXPECT_EQ(kinds("?.")[0], TokenKind::OptChain);
}
TEST(Lexer, DotDot)
{
    EXPECT_EQ(kinds("..")[0], TokenKind::DotDot);
}
TEST(Lexer, DotDotDot)
{
    EXPECT_EQ(kinds("...")[0], TokenKind::DotDotDot);
}
TEST(Lexer, NEq)
{
    EXPECT_EQ(kinds("!=")[0], TokenKind::NEq);
}
TEST(Lexer, LEq)
{
    EXPECT_EQ(kinds("<=")[0], TokenKind::LEq);
}
TEST(Lexer, GEq)
{
    EXPECT_EQ(kinds(">=")[0], TokenKind::GEq);
}

TEST(Lexer, DslDelimiters)
{
    auto toks = lex("#query {: from x :}");
    ASSERT_GE(toks.size(), 7u);
    EXPECT_EQ(toks[0].kind, TokenKind::Hash);
    EXPECT_EQ(toks[1].kind, TokenKind::Identifier);
    EXPECT_EQ(toks[1].string_val, "query");
    EXPECT_EQ(toks[2].kind, TokenKind::DslOpen);
    EXPECT_EQ(toks[3].kind, TokenKind::Identifier);
    EXPECT_EQ(toks[4].kind, TokenKind::Identifier);
    EXPECT_EQ(toks[5].kind, TokenKind::DslClose);
}

TEST(Lexer, DslDelimitersDoNotConsumeOrdinaryBraces)
{
    auto toks = lex("{: { value } :}");
    ASSERT_GE(toks.size(), 6u);
    EXPECT_EQ(toks[0].kind, TokenKind::DslOpen);
    EXPECT_EQ(toks[1].kind, TokenKind::LBrace);
    EXPECT_EQ(toks[2].kind, TokenKind::Identifier);
    EXPECT_EQ(toks[3].kind, TokenKind::RBrace);
    EXPECT_EQ(toks[4].kind, TokenKind::DslClose);
}

// ── $ family ─────────────────────────────────────────────────────────────────
TEST(Lexer, ClosureArgN)
{
    auto toks = lex("$0");
    EXPECT_EQ(toks[0].kind, TokenKind::ClosureArg);
    EXPECT_EQ(toks[0].int_val, 0);
}

TEST(Lexer, EnvVar)
{
    auto toks = lex("$HOME");
    EXPECT_EQ(toks[0].kind, TokenKind::InjectedVar);
    EXPECT_EQ(toks[0].string_val, "HOME");
}

TEST(Lexer, ClosureArgAll)
{
    auto toks = lex("$");
    EXPECT_EQ(toks[0].kind, TokenKind::ClosureArgList);
}

// ── Backtick identifier ───────────────────────────────────────────────────────
TEST(Lexer, BacktickIdent)
{
    auto toks = lex("`func`");
    EXPECT_EQ(toks[0].kind, TokenKind::Identifier);
    EXPECT_EQ(toks[0].string_val, "func");
}

// ── Auto semicolon insertion ──────────────────────────────────────────────────
TEST(Lexer, AutoSemicolon)
{
    // "42\nlet" should produce: IntLit, Semicolon, KwLet
    auto toks = lex("42\nlet");
    ASSERT_GE(toks.size(), 3u);
    EXPECT_EQ(toks[0].kind, TokenKind::Integral);
    EXPECT_EQ(toks[1].kind, TokenKind::Semicolon);
    EXPECT_EQ(toks[2].kind, TokenKind::Let);
}

// ── Comments ──────────────────────────────────────────────────────────────────
TEST(Lexer, LineComment)
{
    auto toks = lex("42 // this is a comment\n43");
    EXPECT_EQ(toks[0].kind, TokenKind::Integral);
    EXPECT_EQ(toks[0].int_val, 42);
    // After ASI from 42
    auto it = std::find_if(toks.begin(), toks.end(), [](const Token& t)
                           { return t.kind == TokenKind::Integral && t.int_val == 43; });
    EXPECT_NE(it, toks.end());
}

TEST(Lexer, BlockComment)
{
    auto toks = lex("/* comment */ 42");
    EXPECT_EQ(toks[0].kind, TokenKind::Integral);
    EXPECT_EQ(toks[0].int_val, 42);
}

// ── Error tokens ──────────────────────────────────────────────────────────────
TEST(Lexer, UnterminatedString)
{
    SourceManager sm{"\"unterminated"};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    auto toks = lex.tokenize_all();
    EXPECT_TRUE(diag.has_errors());
}
