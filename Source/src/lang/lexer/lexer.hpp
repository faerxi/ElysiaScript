#pragma once

#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "token.hpp"

#include <string_view>
#include <vector>

namespace elysc
{

/// Single-pass lexer: converts source text into a flat token stream.
///
/// Automatic semicolon insertion: a `Semicolon` token is emitted before a
/// newline when the previous non-whitespace token was a "statement-ending"
/// token (literal, identifier, `)`/`}`/`]`, `?`, `!`).
class Lexer
{
public:
    explicit Lexer(SourceManager const& sm, DiagnosticEngine& diag);

    /// Consume and return the next token.
    [[nodiscard]] Token next();

    /// Peek at the next token without consuming it.
    [[nodiscard]] Token const& peek();

    /// Peek two tokens ahead.
    [[nodiscard]] Token const& peek2();

    /// Tokenise the entire source up-front and return the full stream.
    [[nodiscard]] std::vector<Token> tokenize_all();

    /// Original source text covered by a token/span.
    [[nodiscard]] std::string_view source_text(SourceSpan span) const noexcept;

private:
    // ── Internal scanning helpers ────────────────────────────────────────────
    [[nodiscard]] char current() const noexcept;

    [[nodiscard]] unsigned char current_byte() const noexcept;

    [[nodiscard]] char lookahead(size_t n = 1) const noexcept;

    [[nodiscard]] bool match(char target, size_t ahead = 0) const noexcept
    {
        auto const ch = lookahead(ahead);
        return ch == target;
    }

    [[nodiscard]] bool match(std::string_view target) const noexcept;

    [[nodiscard]] bool match_any(auto... targets) const noexcept
    {
        return (match(targets) || ...);
    }

    [[nodiscard]] bool match(int (*f)(int), size_t ahead = 0) const noexcept
    {
        auto const c = lookahead(ahead);
        return f(c);
    }

    [[nodiscard]] bool match(bool (*f)(char), size_t ahead = 0) const noexcept
    {
        auto const c = lookahead(ahead);
        return f(c);
    }

    char advance(size_t n = 1) noexcept;

    [[nodiscard]] bool at_end() const noexcept;

    void skip_whitespace_and_comments();

    [[nodiscard]] Token read_number();

    [[nodiscard]] Token read_string();

    [[nodiscard]] Token read_path();

    [[nodiscard]] Token read_ident_or_keyword();

    [[nodiscard]] Token read_dollar();   ///< $NAME / $0 / $( / $
    [[nodiscard]] Token read_operator(); ///< multi-char and single-char ops

    [[nodiscard]] Token make(TokenKind k, size_t start) const noexcept;

    [[nodiscard]] Token make_str(TokenKind k, size_t start, std::string val) const noexcept;

    [[nodiscard]] Token make_int(size_t start, int64_t v) const noexcept;

    [[nodiscard]] Token make_float(size_t start, double v) const noexcept;

    [[nodiscard]] Token error_tok(size_t start, std::string msg);

    /// Parse interpolation segments out of a raw string literal body (no outer quotes).
    static std::vector<StringSegment> parse_segments(std::string_view raw);

    static int isbdigit(int c) noexcept
    {
        return c == '0' || c == '1';
    }

    SourceManager const& _sm;
    DiagnosticEngine& _diag;
    std::string_view _src;
    size_t _pos{0};

    // Two-token lookahead buffer
    bool _buf_valid[2]{false, false};
    Token _buf[2];

    bool _prev_triggers_semi{false}; ///< did the last emitted token allow ASI?
};

} // namespace elysc