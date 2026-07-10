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
    explicit Lexer(const SourceManager& sm, DiagnosticEngine& diag);

    /// Consume and return the next token.
    [[nodiscard]] Token next();

    /// Peek at the next token without consuming it.
    [[nodiscard]] const Token& peek();

    /// Peek two tokens ahead.
    [[nodiscard]] const Token& peek2();

    /// Tokenise the entire source up-front and return the full stream.
    [[nodiscard]] std::vector<Token> tokenize_all();

    /// Original source text covered by a token/span.
    [[nodiscard]] std::string_view source_text(SourceSpan span) const noexcept;

private:
    // ── Internal scanning helpers ────────────────────────────────────────────
    [[nodiscard]] char current() const noexcept;

    [[nodiscard]] char lookahead(uint32_t n = 1) const noexcept;

    char advance() noexcept;

    [[nodiscard]] bool at_end() const noexcept;

    void skip_whitespace_and_comments();

    [[nodiscard]] Token read_number();

    [[nodiscard]] Token read_string();

    [[nodiscard]] Token read_path();

    [[nodiscard]] Token read_ident_or_keyword();

    [[nodiscard]] Token read_dollar();   ///< $NAME / $0 / $( / $
    [[nodiscard]] Token read_operator(); ///< multi-char and single-char ops

    [[nodiscard]] Token make(TokenKind k, uint32_t start) const noexcept;

    [[nodiscard]] Token make_str(TokenKind k, uint32_t start, std::string val) const noexcept;

    [[nodiscard]] Token make_int(uint32_t start, int64_t v) const noexcept;

    [[nodiscard]] Token make_float(uint32_t start, double v) const noexcept;

    [[nodiscard]] Token error_tok(uint32_t start, std::string msg);

    /// Parse interpolation segments out of a raw string literal body (no outer quotes).
    static std::vector<StringSegment> parse_segments(std::string_view raw);

    const SourceManager& _sm;
    DiagnosticEngine& _diag;
    std::string_view _src;
    uint32_t _pos{0};

    // Two-token lookahead buffer
    bool _buf_valid[2]{false, false};
    Token _buf[2];

    bool _prev_triggers_semi{false}; ///< did the last emitted token allow ASI?
};

} // namespace elysc