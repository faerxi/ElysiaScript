#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "lang/lexer/lexer.hpp"

#include <array>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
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

static std::vector<Token> lex_integer_overflow(std::string_view src)
{
    SourceManager sm{std::string{src}};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    auto tokens = lexer.tokenize_all();
    EXPECT_TRUE(diag.has_errors());
    if (diag.diagnostics().empty())
    {
        ADD_FAILURE() << "expected integer literal overflow diagnostic";
        return tokens;
    }
    EXPECT_EQ(diag.diagnostics().front().message, "integer literal overflow");
    return tokens;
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
TEST(Lexer, DecimalIntMax)
{
    auto tokens = lex("9223372036854775807");
    EXPECT_EQ(tokens[0].kind, TokenKind::Integral);
    EXPECT_EQ(tokens[0].int_val, std::numeric_limits<int64_t>::max());
}
TEST(Lexer, DecimalIntOverflow)
{
    EXPECT_EQ(lex_integer_overflow("9223372036854775808")[0].kind, TokenKind::Error);
}
TEST(Lexer, HexIntMax)
{
    auto token = lex("0x7FFFFFFFFFFFFFFF")[0];
    EXPECT_EQ(token.kind, TokenKind::Integral);
    EXPECT_EQ(token.int_val, std::numeric_limits<int64_t>::max());
}
TEST(Lexer, HexIntOverflow)
{
    EXPECT_EQ(lex_integer_overflow("0x8000000000000000")[0].kind, TokenKind::Error);
}
TEST(Lexer, BinaryIntMax)
{
    auto text = std::string{"0b"} + std::string(63, '1');
    auto token = lex(text)[0];
    EXPECT_EQ(token.kind, TokenKind::Integral);
    EXPECT_EQ(token.int_val, std::numeric_limits<int64_t>::max());
}
TEST(Lexer, BinaryIntOverflow)
{
    auto text = std::string{"0b1"} + std::string(63, '0');
    EXPECT_EQ(lex_integer_overflow(text)[0].kind, TokenKind::Error);
}
TEST(Lexer, IntegerLiteralTenThousandDigits)
{
    EXPECT_EQ(lex_integer_overflow(std::string(10'000, '9'))[0].kind, TokenKind::Error);
}
TEST(Lexer, HexIntegerLiteralTenThousandDigits)
{
    auto text = std::string{"0x"} + std::string(10'000, 'F');
    EXPECT_EQ(lex_integer_overflow(text)[0].kind, TokenKind::Error);
}
TEST(Lexer, BinaryIntegerLiteralTenThousandDigits)
{
    auto text = std::string{"0b"} + std::string(10'000, '1');
    EXPECT_EQ(lex_integer_overflow(text)[0].kind, TokenKind::Error);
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
        saw_integer_expr =
            saw_integer_expr || (tok.kind == TokenKind::Integral && tok.int_val == 21);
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

TEST(ExecutionLimits, DefaultsMatchDocumentedBudgets)
{
    const ExecutionLimits limits;
    EXPECT_EQ(limits.source_bytes, 64U * 1024U * 1024U);
    EXPECT_EQ(limits.line_bytes, 1U * 1024U * 1024U);
    EXPECT_EQ(limits.diagnostics, 200U);
    EXPECT_EQ(limits.parser_recursion, 256U);
    EXPECT_EQ(limits.checker_recursion, 256U);
    EXPECT_EQ(limits.evaluator_recursion, 256U);
    EXPECT_EQ(limits.ast_nodes, 1'000'000U);
    EXPECT_EQ(limits.import_depth, 64U);
    EXPECT_EQ(limits.modules_per_run, 1'024U);
    EXPECT_EQ(limits.collection_elements, 1'000'000U);
    EXPECT_EQ(limits.directory_entries, 100'000U);
    EXPECT_EQ(limits.content_bytes, 64U * 1024U * 1024U);
    EXPECT_EQ(limits.process_stdout_bytes, 16U * 1024U * 1024U);
    EXPECT_EQ(limits.process_stderr_bytes, 16U * 1024U * 1024U);
}

TEST(ExecutionLimits, RecursionGuardDecrementsOnEarlyReturn)
{
    std::size_t depth = 0;
    const auto return_early = [&]
    {
        RecursionGuard guard{depth, 1};
        ASSERT_TRUE(guard);
        EXPECT_EQ(depth, 1U);
        return;
    };

    return_early();

    EXPECT_EQ(depth, 0U);
}

TEST(SourceManagerLimits, AcceptsAtLimitAndRejectsOverLimit)
{
    auto limits = std::make_shared<ExecutionLimits>();
    limits->source_bytes = 4;
    limits->line_bytes = 4;

    SourceManager accepted{"1234", "<accepted>", limits};
    EXPECT_TRUE(accepted.valid());

    SourceManager rejected{"12345", "<rejected>", limits};
    EXPECT_FALSE(rejected.valid());
    EXPECT_EQ(rejected.error(), "source exceeds 4 byte limit");
}

TEST(SourceManagerLimits, RejectsOverlongLine)
{
    auto limits = std::make_shared<ExecutionLimits>();
    limits->source_bytes = 16;
    limits->line_bytes = 3;

    SourceManager accepted{"123\n12", "<accepted>", limits};
    EXPECT_TRUE(accepted.valid());

    SourceManager rejected{"1234\n", "<rejected>", limits};
    EXPECT_FALSE(rejected.valid());
    EXPECT_EQ(rejected.error(), "line exceeds 3 byte limit");
}

TEST(SourceManagerLimits, FileReadChecksSizeBeforeReading)
{
    const auto path = std::filesystem::temp_directory_path() / "elysc_source_limit_test.ely";
    {
        std::ofstream output{path, std::ios::binary};
        output << "12345";
    }
    auto limits = std::make_shared<ExecutionLimits>();
    limits->source_bytes = 4;
    std::string error;

    auto source = SourceManager::from_file(path.string(), &error, limits);

    std::filesystem::remove(path);
    EXPECT_FALSE(source.valid());
    EXPECT_EQ(error, "source exceeds 4 byte limit");
}

TEST(DiagnosticLimits, StoresLimitThenSingleTerminalDiagnostic)
{
    auto limits = std::make_shared<ExecutionLimits>();
    limits->diagnostics = 2;
    DiagnosticEngine diag{limits};

    diag.error({}, "one");
    diag.warning({}, "two");
    diag.error({}, "three");
    diag.error({}, "four");

    ASSERT_EQ(diag.diagnostics().size(), 3U);
    EXPECT_EQ(diag.diagnostics()[0].message, "one");
    EXPECT_EQ(diag.diagnostics()[1].message, "two");
    EXPECT_EQ(diag.diagnostics()[2].message, "too many diagnostics");
    EXPECT_EQ(diag.error_count(), 2U);
}

TEST(SourceSpan, SupportsWideColumnsAndLengths)
{
    static_assert(sizeof(SourceSpan) == 16);
    SourceManager source{std::string(70'000, 'x')};
    const auto span = source.make_span(69'999U, 69'000U);
    EXPECT_EQ(span.column, 70'000U);
    EXPECT_EQ(span.length, 69'000U);
}

TEST(SourceSpan, CheckedSourceIndexRejectsNarrowingOverflow)
{
    const auto max = static_cast<std::size_t>(std::numeric_limits<uint32_t>::max());
    ASSERT_TRUE(checked_source_index(max).has_value());
    EXPECT_EQ(*checked_source_index(max), std::numeric_limits<uint32_t>::max());
    EXPECT_FALSE(checked_source_index(max + 1U).has_value());
}
