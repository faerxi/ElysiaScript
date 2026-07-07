#pragma once

#include "diag/span.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace elysc
{

enum TokenKindAnnotation : std::uint16_t
{
    // ── Token Kind Classes ──────────────────────────────────────────────────
    // Literal: concrete literal tokens produced directly by the core lexer.
    // Symbol: identifiers and symbolic operator spellings that occupy the user
    //         symbol/operator namespace. Built-in operator spellings live here;
    //         structural punctuation such as '(' or ',' does not.
    // Keyword: reserved core-language words. DSL-local words such as #query
    //          `from`/`select` stay identifiers and are interpreted by the DSL.
    // Special: punctuation, delimiters, sentinels, and lexer-internal tokens.

    TKA_Literal, ///< Literals
    TKA_Symbol,  ///< Identifiers or operators
    TKA_Keyword, ///< Keywords
    TKA_Special, ///< Special tokens

    // ── Flags

    TKA_Statement = 1 << 2,  ///< Statement introducer
    TKA_Expression = 1 << 3, ///< Expression introducer
    TKA_Clause = 1 << 4,     ///< Clause introducer

    TKA_Qualifier = 1 << 5, ///< Type qualifiers
    TKA_Binary = 1 << 6,    ///< Binary operators
    TKA_Unary = 1 << 7,     ///< Unary operators
    TKA_Delimiter = 1 << 8,
    TKA_Contextual = 1 << 9, ///< Contextual keywords
    TKA_Modifier = 1 << 10,  ///< Statement modifiers
    TKA_TopLevel = 1 << 11,  ///< Top-level qualifiers
    TKA_SemicolonTrigger = 1 << 12,

    TKA_Unused = 1 << 14,
    TKA_Deprecated = 1 << 15
};

constexpr TokenKindAnnotation operator|(TokenKindAnnotation lhs, TokenKindAnnotation rhs) noexcept
{
    return static_cast<TokenKindAnnotation>(static_cast<std::uint16_t>(lhs) |
                                            static_cast<std::uint16_t>(rhs));
}

struct TokenKindPrint
{
    static constexpr std::size_t capacity = 48;

    std::array<char, capacity> text{};
    std::uint8_t size{};

    consteval TokenKindPrint() = default;

    template <std::size_t N>
    consteval TokenKindPrint(const char (&value)[N]) : size{static_cast<std::uint8_t>(N - 1)}
    {
        static_assert(N <= capacity + 1);
        for (std::size_t i = 0; i < N; ++i)
        {
            text[i] = value[i];
        }
    }

    consteval explicit TokenKindPrint(std::string_view value)
        : size{static_cast<std::uint8_t>(value.size())}
    {
        for (std::size_t i = 0; i < value.size(); ++i)
        {
            text[i] = value[i];
        }
    }
};

// ── Token kinds ──────────────────────────────────────────────────────────────
// clang-format off
enum class TokenKind : uint8_t
{
    // ── Literals ──────────────────────────────────────────────────────────────
    Integral        [[= TKA_Literal | TKA_SemicolonTrigger]]                 [[= TokenKindPrint{"integer literal"}]], ///< 42  0xFF  0b1010
    Decimal         [[= TKA_Literal | TKA_SemicolonTrigger]]                 [[= TokenKindPrint{"float literal"}]],   ///< 3.14  1.0e-9
    String          [[= TKA_Literal | TKA_SemicolonTrigger]]                 [[= TokenKindPrint{"string literal"}]],  ///< "hello"  (may contain interpolation segments)
    Path            [[= TKA_Literal | TKA_SemicolonTrigger]]                 [[= TokenKindPrint{"path literal"}]],    ///< 'usr/local/bin'
    True            [[= TKA_Literal | TKA_Deprecated | TKA_SemicolonTrigger]], ///< true
    False           [[= TKA_Literal | TKA_Deprecated | TKA_SemicolonTrigger]], ///< false
    Empty           [[= TKA_Literal | TKA_SemicolonTrigger]],                  ///< ()  (context-typed empty collection)
    Nil             [[= TKA_Literal | TKA_SemicolonTrigger]],                  ///< nil  (optional absence)

    // ── Identifier / special names ────────────────────────────────────────────
    Identifier      [[= TKA_Symbol | TKA_SemicolonTrigger]],                 ///< regular identifier
    InjectedVar     [[= TKA_Symbol | TKA_SemicolonTrigger]]                 [[= TokenKindPrint{"env-var"}]],      ///< $NAME  → string stored without '$'
    ClosureArg      [[= TKA_Symbol | TKA_SemicolonTrigger]]                 [[= TokenKindPrint{"closure-arg"}]],  ///< $0  $1  …  (int_val holds index)
    ClosureArgList  [[= TKA_Symbol | TKA_SemicolonTrigger]]                 [[= TokenKindPrint{"'$'"}]],          ///< $  (full arg pack)
    ClosureArgExpr  [[= TKA_Symbol]]                                        [[= TokenKindPrint{"'$('"}]],         ///< $(  (dynamic index — the '(' is consumed)

    // ── Keywords ──────────────────────────────────────────────────────────────
    Let             [[= TKA_Keyword | TKA_Statement]],
    Func            [[= TKA_Keyword | TKA_Expression]],
    Struct          [[= TKA_Keyword | TKA_Expression]],
    Enum            [[= TKA_Keyword | TKA_Expression]],
    Trait           [[= TKA_Keyword | TKA_Statement]],
    Associated      [[= TKA_Keyword | TKA_Statement | TKA_Contextual]],
    Extend          [[= TKA_Keyword | TKA_Statement]],
    Module          [[= TKA_Keyword | TKA_Statement | TKA_Contextual]],
    Import          [[= TKA_Keyword | TKA_Statement]],
    Use             [[= TKA_Keyword | TKA_Statement]],
    Export          [[= TKA_Keyword | TKA_Statement]],
    Internal        [[= TKA_Keyword | TKA_Modifier]],
    Static          [[= TKA_Keyword | TKA_Modifier]],
    Macro           [[= TKA_Keyword | TKA_Statement]],
    Intrinsic       [[= TKA_Keyword | TKA_Modifier]],
    If              [[= TKA_Keyword | TKA_Expression]],
    Else            [[= TKA_Keyword | TKA_Clause]],
    Guard           [[= TKA_Keyword | TKA_Modifier]],
    Match           [[= TKA_Keyword | TKA_Expression]],
    Case            [[= TKA_Keyword | TKA_Clause]],
    Return          [[= TKA_Keyword | TKA_Statement | TKA_SemicolonTrigger]],
    Emit            [[= TKA_Keyword | TKA_Statement | TKA_SemicolonTrigger]],
    Throw           [[= TKA_Keyword | TKA_Expression]],                        ///< throw expression: constructs/raises a throwable error branch
    Try             [[= TKA_Keyword | TKA_Expression]],
    TryBang         [[= TKA_Keyword | TKA_Expression]]                         [[= TokenKindPrint{"try!"}]],
    TryQuestion     [[= TKA_Keyword | TKA_Expression]]                         [[= TokenKindPrint{"try?"}]],
    Catch           [[= TKA_Keyword | TKA_Clause]],
    Await           [[= TKA_Keyword | TKA_Unary]],
    Async           [[= TKA_Keyword | TKA_Qualifier]],
    Ref             [[= TKA_Keyword | TKA_Qualifier]]                          [[= TokenKindPrint{"ref"}]],
    Lazy            [[= TKA_Keyword | TKA_Expression]],
    Where           [[= TKA_Keyword | TKA_Clause]],
    And             [[= TKA_Keyword | TKA_Binary]],
    Or              [[= TKA_Keyword | TKA_Binary]],
    Not             [[= TKA_Keyword | TKA_Unary]],
    Is              [[= TKA_Keyword | TKA_Binary]],
    Forall          [[= TKA_Keyword | TKA_Clause | TKA_Contextual]],
    Any             [[= TKA_Keyword | TKA_Qualifier | TKA_TopLevel]],
    Mut             [[= TKA_Keyword | TKA_Qualifier]],
    Owned           [[= TKA_Keyword | TKA_Qualifier]],
    Shared          [[= TKA_Keyword | TKA_Qualifier]],
    Weak            [[= TKA_Keyword | TKA_Qualifier]],
    Some            [[= TKA_Keyword | TKA_Qualifier]],                         ///< some Trait — dynamic dispatch
    As              [[= TKA_Keyword | TKA_Clause]],                            ///< import alias
    In              [[= TKA_Keyword | TKA_Clause]],
    Self            [[= TKA_Keyword | TKA_Contextual | TKA_SemicolonTrigger]], ///< self  (method receiver — treated as ident in most contexts)

    // ── Arithmetic / comparison ───────────────────────────────────────────────
    Plus            [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'+'"}]],  ///< +
    Minus           [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'-'"}]],  ///< -
    Star            [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'*'"}]],  ///< *
    Slash           [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'/'"}]],  ///< /
    Percent         [[= TKA_Symbol | TKA_Binary | TKA_Deprecated]]             [[= TokenKindPrint{"'%'"}]],  ///< %

    Eq              [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'='"}]],  ///< =   (equality comparison AND mutation assignment)
    NEq             [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'!='"}]], ///< !=
    Lt              [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'<'"}]],  ///< <
    Gt              [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'>'"}]],  ///< >
    LEq             [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'<='"}]], ///< <=
    GEq             [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'>='"}]], ///< >=

    // ── Type / trait algebra ──────────────────────────────────────────────────
    Amp             [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'&'"}]], ///< &   (trait conjunction)
    Pipe            [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'|'"}]], ///< |   (union type, trait disjunction)
    Tilde           [[= TKA_Symbol | TKA_Unary]]                               [[= TokenKindPrint{"'~'"}]], ///< ~   (trait complement)

    // ── Other operators ───────────────────────────────────────────────────────
    Bang            [[= TKA_Symbol | TKA_Unary | TKA_Deprecated | TKA_SemicolonTrigger]] [[= TokenKindPrint{"'!'"}]], ///< !   (try!)
    Question        [[= TKA_Symbol | TKA_Unary | TKA_SemicolonTrigger]]        [[= TokenKindPrint{"'?'"}]], ///< ?   (optional qualifier, try?, optional chain start)
    At              [[= TKA_Special | TKA_Delimiter]]                          [[= TokenKindPrint{"'@'"}]], ///< @   (decorator)
    Hash            [[= TKA_Special | TKA_Delimiter]]                          [[= TokenKindPrint{"'#'"}]], ///< #   (DSL block)
    Backslash       [[= TKA_Special | TKA_Delimiter | TKA_Unused]]             [[= TokenKindPrint{"'\\'"}]], ///< \   (not in spec, reserved)
    Caret           [[= TKA_Special | TKA_Delimiter | TKA_Unused]]             [[= TokenKindPrint{"'^'"}]], ///< ^

    // ── Multi-char operators ──────────────────────────────────────────────────
    Arrow           [[= TKA_Special | TKA_Delimiter]]                          [[= TokenKindPrint{"'->'"}]], ///< ->
    PipeArrow       [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'|>'"}]], ///< |>
    NullCoal        [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'?" "?'"}]], ///< ??
    OptChain        [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'?.'"}]], ///< ?.
    DotDot          [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'..'"}]], ///< ..  (range exclusive upper)
    DotDotDot       [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'...'"}]], ///< ... (range inclusive upper)
    DotDotGt        [[= TKA_Symbol | TKA_Binary]]                              [[= TokenKindPrint{"'..>'"}]], ///< ..  (alias — same token, inclusive check is done by parser)
    PathSep         [[= TKA_Special | TKA_Delimiter]]                          [[= TokenKindPrint{"'::'"}]], ///< ::  (module path separator in imports)
    DslOpen         [[= TKA_Special | TKA_Delimiter]]                          [[= TokenKindPrint{"'{:'"}]], ///< {:  (DSL block open)
    DslClose        [[= TKA_Special | TKA_Delimiter]]                          [[= TokenKindPrint{"':}'"}]], ///< :}  (DSL block close)

    // ── Punctuation ───────────────────────────────────────────────────────────
    LParen          [[= TKA_Special | TKA_Delimiter]]                          [[= TokenKindPrint{"'('"}]], ///< (
    RParen          [[= TKA_Special | TKA_Delimiter | TKA_SemicolonTrigger]]   [[= TokenKindPrint{"')'"}]], ///< )
    LBrace          [[= TKA_Special | TKA_Delimiter]]                          [[= TokenKindPrint{"'{'"}]], ///< {
    RBrace          [[= TKA_Special | TKA_Delimiter | TKA_SemicolonTrigger]]   [[= TokenKindPrint{"'}'"}]], ///< }
    LBracket        [[= TKA_Special | TKA_Delimiter]]                          [[= TokenKindPrint{"'['"}]], ///< [
    RBracket        [[= TKA_Special | TKA_Delimiter | TKA_SemicolonTrigger]]   [[= TokenKindPrint{"']'"}]], ///< ]
    Comma           [[= TKA_Special | TKA_Delimiter]]                          [[= TokenKindPrint{"','"}]], ///< ,
    Semicolon       [[= TKA_Special | TKA_Delimiter]]                          [[= TokenKindPrint{"';'"}]], ///< ;  (real or auto-inserted)
    Colon           [[= TKA_Special | TKA_Delimiter]]                          [[= TokenKindPrint{"':'"}]], ///< :
    Dot             [[= TKA_Special | TKA_Delimiter]]                          [[= TokenKindPrint{"'.'"}]], ///< .
    Underscore      [[= TKA_Symbol]]                                           [[= TokenKindPrint{"'_'"}]], ///< _  (wildcard / type infer placeholder)

    // ── Sentinels ─────────────────────────────────────────────────────────────
    Eof             [[= TKA_Special]]                                           [[= TokenKindPrint{"<eof>"}]],
    Error           [[= TKA_Special]]                                           [[= TokenKindPrint{"<error>"}]], ///< lexer error; string_val holds the message
};
// clang-format on

[[nodiscard]] std::uint16_t token_kind_flags(TokenKind k) noexcept;
[[nodiscard]] bool token_kind_has(TokenKind k, TokenKindAnnotation annotation) noexcept;
[[nodiscard]] std::string_view token_kind_name(TokenKind k) noexcept;

// ── String interpolation segment ──────────────────────────────────────────────
/// Represents one piece of a string literal that may contain `{expr}` or
/// `{param -> expr}` interpolations.
struct StringSegment
{
    std::string text;          ///< Plain text content (empty if interp)
    std::string interp_src;    ///< Raw source text inside `{...}` (empty if plain)
    std::string closure_param; ///< Param name before `->` in `{x -> body}` (may be empty)
    bool is_interp{false};
};

class Id : public std::string
{
  public:
    using std::string::string;
};

using IdRef = Id const&;

// ── Token ─────────────────────────────────────────────────────────────────────
struct Token
{
    TokenKind kind{TokenKind::Error};
    SourceSpan span;

    // Payload (at most one is meaningful per token kind)
    std::string string_val;         ///< Ident name, EnvVar name, string/path text, error message
    int64_t int_val{0};             ///< IntLit value; ClosureArg index
    double float_val{0.0};          ///< FloatLit value
    bool escaped_identifier{false}; ///< True for backtick-escaped identifiers.

    /// For StringLit: pre-parsed interpolation segments.
    std::vector<StringSegment> segments;

    [[nodiscard]] bool is(TokenKind k) const noexcept { return kind == k; }
    [[nodiscard]] bool is_eof() const noexcept { return kind == TokenKind::Eof; }
    [[nodiscard]] bool is_error() const noexcept { return kind == TokenKind::Error; }

    /// True for tokens that trigger automatic semicolon insertion before a newline.
    [[nodiscard]] bool triggers_semicolon() const noexcept;
};

} // namespace elysc
