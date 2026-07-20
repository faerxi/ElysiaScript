#include "lexer.hpp"

#include "util/checked_integer.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <meta>
#include <ranges>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace elysc
{

// ── Keyword table ─────────────────────────────────────────────────────────────
static const std::unordered_map<std::string_view, TokenKind> KeywordTable{
    {"let", TokenKind::Let},
    {"func", TokenKind::Func},
    {"struct", TokenKind::Struct},
    {"enum", TokenKind::Enum},
    {"trait", TokenKind::Trait},
    {"associated", TokenKind::Associated},
    {"extend", TokenKind::Extend},
    {"module", TokenKind::Module},
    {"import", TokenKind::Import},
    {"use", TokenKind::Use},
    {"export", TokenKind::Export},
    {"internal", TokenKind::Internal},
    {"static", TokenKind::Static},
    {"macro", TokenKind::Macro},
    {"intrinsic", TokenKind::Intrinsic},
    {"if", TokenKind::If},
    {"else", TokenKind::Else},
    {"guard", TokenKind::Guard},
    {"match", TokenKind::Match},
    {"case", TokenKind::Case},
    {"return", TokenKind::Return},
    {"emit", TokenKind::Emit},
    {"throw", TokenKind::Throw},
    {"try", TokenKind::Try},
    {"catch", TokenKind::Catch},
    {"await", TokenKind::Await},
    {"async", TokenKind::Async},
    {"ref", TokenKind::Ref},
    {"lazy", TokenKind::Lazy},
    {"where", TokenKind::Where},
    {"and", TokenKind::And},
    {"or", TokenKind::Or},
    {"not", TokenKind::Not},
    {"is", TokenKind::Is},
    {"forall", TokenKind::Forall},
    {"any", TokenKind::Any},
    {"mut", TokenKind::Mut},
    {"owned", TokenKind::Owned},
    {"shared", TokenKind::Shared},
    {"weak", TokenKind::Weak},
    {"some", TokenKind::Some},
    {"as", TokenKind::As},
    {"in", TokenKind::In},
    {"self", TokenKind::Self},
    {"true", TokenKind::True},
    {"false", TokenKind::False},
    {"empty", TokenKind::Empty},
    {"nil", TokenKind::Nil},
};

// ── Token helpers ─────────────────────────────────────────────────────────────
namespace
{

consteval std::uint16_t flags_of(std::meta::info enumerator)
{
    std::uint16_t flags = 0;
    for (const auto& annotation : annotations_of_with_type(enumerator, ^^TokenKindAnnotation))
    {
        flags |= static_cast<std::uint16_t>(extract<TokenKindAnnotation>(annotation));
    }
    return flags;
}

consteval char lower_ascii(char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

consteval TokenKindPrint default_print_of(std::meta::info enumerator)
{
    auto print = TokenKindPrint{identifier_of(enumerator)};
    if (print.size != 0)
    {
        print.text[0] = lower_ascii(print.text[0]);
    }
    return print;
}

consteval TokenKindPrint print_of(std::meta::info enumerator)
{
    for (const auto& annotation : annotations_of_with_type(enumerator, ^^TokenKindPrint))
    {
        return extract<TokenKindPrint>(annotation);
    }
    return default_print_of(enumerator);
}

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#endif

consteval auto make_token_flag_table()
{
    static constexpr auto enumerators = std::define_static_array(enumerators_of(^^TokenKind));
    std::array<std::uint16_t, enumerators.size()> flags{};
    template for (constexpr auto enumerator : enumerators)
    {
        constexpr auto kind = extract<TokenKind>(enumerator);
        flags[std::to_underlying(kind)] = flags_of(enumerator);
    }
    return flags;
}

consteval auto make_token_name_table()
{
    static constexpr auto enumerators = std::define_static_array(enumerators_of(^^TokenKind));
    std::array<TokenKindPrint, enumerators.size()> names{};
    template for (constexpr auto enumerator : enumerators)
    {
        constexpr auto kind = extract<TokenKind>(enumerator);
        names[std::to_underlying(kind)] = print_of(enumerator);
    }
    return names;
}

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

constexpr auto TokenFlagTable = make_token_flag_table();
constexpr auto TokenNameTable = make_token_name_table();

} // namespace

std::uint16_t token_kind_flags(TokenKind k) noexcept
{
    auto const index = std::to_underlying(k);
    return index < TokenFlagTable.size() ? TokenFlagTable[index] : 0;
}

bool token_kind_has(TokenKind k, TokenKindAnnotation annotation) noexcept
{
    const auto flag = static_cast<std::uint16_t>(annotation);
    if (flag <= TKA_Special)
    {
        return (token_kind_flags(k) & static_cast<std::uint16_t>(TKA_Special)) == flag;
    }
    return (token_kind_flags(k) & flag) != 0;
}

std::string_view token_kind_name(TokenKind k) noexcept
{
    auto index = std::to_underlying(k);
    if (index >= TokenNameTable.size())
    {
        return "<unknown>";
    }
    auto const& name = TokenNameTable[index];
    return std::string_view{name.text.data(), name.size};
}

bool Token::triggers_semicolon() const noexcept
{
    return token_kind_has(kind, TKA_SemicolonTrigger);
}

std::string_view Lexer::source_text(SourceSpan span) const noexcept
{
    if (span.offset >= _src.size())
    {
        return {};
    }
    const size_t available = static_cast<size_t>(_src.size()) - span.offset;
    const size_t length = std::min<size_t>(span.length, available);
    return _src.substr(span.offset, length);
}

// ── Lexer implementation ──────────────────────────────────────────────────────
Lexer::Lexer(const SourceManager& sm, DiagnosticEngine& diag)
    : _sm(sm), _diag(diag), _src(sm.source())
{
}

char Lexer::current() const noexcept
{
    return at_end() ? '\0' : _src[_pos];
}

unsigned char Lexer::current_byte() const noexcept
{
    return static_cast<unsigned char>(current());
}

char Lexer::lookahead(size_t n) const noexcept
{
    size_t idx = _pos + n;
    return idx < static_cast<size_t>(_src.size()) ? _src[idx] : '\0';
}

bool Lexer::match(std::string_view target) const noexcept
{
    return std::ranges::all_of(target | std::views::enumerate,
                               [this](auto const& pair)
                               {
                                   auto const [idx, c] = pair;
                                   return this->lookahead(static_cast<size_t>(idx)) == c;
                               });
}

char Lexer::advance(size_t n) noexcept
{
    if (at_end())
    {
        return '\0';
    }
    auto const c = current();
    _pos += n;
    return c;
}

bool Lexer::at_end() const noexcept
{
    return _pos >= static_cast<size_t>(_src.size());
}

Token Lexer::make(TokenKind k, size_t start) const noexcept
{
    uint16_t len = static_cast<uint16_t>(std::min<size_t>(_pos - start, 0xFFFFu));
    Token t;
    t.kind = k;
    t.span = _sm.make_span(static_cast<uint32_t>(start), len);
    return t;
}

Token Lexer::make_str(TokenKind k, size_t start, std::string val) const noexcept
{
    Token t = make(k, start);
    t.string_val = std::move(val);
    return t;
}

Token Lexer::make_int(size_t start, int64_t v) const noexcept
{
    Token t = make(TokenKind::Integral, start);
    t.int_val = v;
    return t;
}

Token Lexer::make_float(size_t start, double v) const noexcept
{
    Token t = make(TokenKind::Decimal, start);
    t.float_val = v;
    return t;
}

Token Lexer::error_tok(size_t start, std::string msg)
{
    _diag.error(_sm.make_span(static_cast<uint32_t>(start), static_cast<uint16_t>(_pos - start)),
                msg);
    return make_str(TokenKind::Error, start, std::move(msg));
}

// ── Whitespace / comments ─────────────────────────────────────────────────────
void Lexer::skip_whitespace_and_comments()
{
    while (!at_end())
    {
        // Newline — possibly auto-insert semicolon
        if (match('\n'))
        {
            advance();
            // ASI handled in next() — skip newline in skip helper
            continue;
        }
        if (match_any('\r', '\t', ' '))
        {
            advance();
            continue;
        }
        // Line comment
        if (match("//"))
        {
            while (!at_end() && !match('\n'))
            {
                advance();
            }
            continue;
        }
        // Block comment (non-nested)
        if (match("/*"))
        {
            advance(2); // consume /*
            while (!at_end())
            {
                if (match("*/"))
                {
                    advance(2);
                    break;
                }
                advance();
            }
            continue;
        }
        break;
    }
}

// ── Number literals ───────────────────────────────────────────────────────────
Token Lexer::read_number()
{
    size_t start = _pos;

    // Hex: 0x / 0X
    if (match_any("0x", "0X"))
    {
        advance(2);
        if (!match(isxdigit))
        {
            return error_tok(start, "expected hex digits after '0x'");
        }
        int64_t value = 0;
        while (!at_end() && match(isxdigit))
        {
            char ch = advance();
            int digit = std::isdigit(ch) ? ch - '0' : std::tolower(ch) - 'a' + 10;
            auto multiplied = checked_multiply(value, 16);
            auto added = multiplied ? checked_add(*multiplied, digit) : std::nullopt;
            if (!added)
            {
                while (!at_end() && match(isxdigit))
                {
                    advance();
                }
                return error_tok(start, "integer literal overflow");
            }
            value = *added;
        }
        return make_int(start, value);
    }

    // Binary: 0b / 0B
    if (match_any("0b", "0B"))
    {
        advance(2);
        if (!match(isbdigit))
        {
            return error_tok(start, "expected binary digits after '0b'");
        }
        int64_t value = 0;
        while (!at_end() && match(isbdigit))
        {
            int digit = advance() - '0';
            auto multiplied = checked_multiply(value, 2);
            auto added = multiplied ? checked_add(*multiplied, digit) : std::nullopt;
            if (!added)
            {
                while (!at_end() && match(isbdigit))
                {
                    advance();
                }
                return error_tok(start, "integer literal overflow");
            }
            value = *added;
        }
        return make_int(start, value);
    }

    // Decimal integer or float
    while (!at_end() && match(isdigit))
    {
        advance();
    }

    bool is_float = false;
    // Check for fractional part: '.' followed by a digit (not '..' range)
    if (current() == '.' && match(isdigit, 1))
    {
        is_float = true;
        advance(); // consume '.'
        while (!at_end() && match(isdigit))
        {
            advance();
        }
    }
    // Exponent
    if (match_any('e', 'E'))
    {
        is_float = true;
        advance();
        if (match_any('+', '-'))
        {
            advance();
        }
        if (!match(isdigit))
        {
            return error_tok(start, "expected digits in exponent");
        }
        while (!at_end() && match(isdigit))
        {
            advance();
        }
    }

    std::string_view text = _src.substr(start, _pos - start);
    if (is_float)
    {
        double v = 0.0;
        // std::from_chars for float requires C++17; safe on GCC
        if (auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
            ec != std::errc{})
        {
            return error_tok(start, "malformed float literal");
        }
        return make_float(start, v);
    }
    int64_t v = 0;
    if (auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
        ec != std::errc{})
    {
        return error_tok(start, "integer literal overflow");
    }
    return make_int(start, v);
}

// ── String segments ───────────────────────────────────────────────────────────
std::vector<StringSegment> Lexer::parse_segments(std::string_view raw)
{
    std::vector<StringSegment> segs;
    std::string plain;
    size_t i = 0;
    while (i < raw.size())
    {
        if (raw[i] == '{')
        {
            // Handle escaped '{{' → literal '{'
            if (i + 1 < raw.size() && raw[i + 1] == '{')
            {
                plain += '{';
                i += 2;
                continue;
            }
            // Interpolation start — find matching closing '}'
            if (!plain.empty())
            {
                segs.push_back({std::move(plain), {}, {}, false});
                plain.clear();
            }
            ++i; // skip '{'
            int depth = 1;
            size_t expr_start = i;
            while (i < raw.size() && depth > 0)
            {
                if (raw[i] == '{')
                {
                    ++depth;
                }
                else if (raw[i] == '}')
                {
                    --depth;
                }
                ++i;
            }
            // raw[expr_start .. i-1) is the expression text (excluding outer braces)
            std::string_view expr_src = raw.substr(expr_start, i - expr_start - 1);
            // Check for `param -> body` closure form
            StringSegment seg;
            seg.is_interp = true;
            // Simple heuristic: if there's '->' not inside nested brackets, it's a closure
            size_t arrow = std::string_view::npos;
            int nest = 0;
            for (size_t j = 0; j < expr_src.size(); ++j)
            {
                if (expr_src[j] == '(' || expr_src[j] == '{')
                {
                    ++nest;
                }
                else if (expr_src[j] == ')' || expr_src[j] == '}')
                {
                    --nest;
                }
                else if (nest == 0 && j + 1 < expr_src.size() && expr_src[j] == '-' &&
                         expr_src[j + 1] == '>')
                {
                    arrow = j;
                    break;
                }
            }
            if (arrow != std::string_view::npos)
            {
                seg.closure_param = std::string{expr_src.substr(0, arrow)};
                // Trim whitespace from param
                while (!seg.closure_param.empty() && seg.closure_param.back() == ' ')
                {
                    seg.closure_param.pop_back();
                }
                seg.interp_src = std::string{expr_src.substr(arrow + 2)};
            }
            else
            {
                seg.interp_src = std::string{expr_src};
            }
            segs.push_back(std::move(seg));
        }
        else if (raw[i] == '}' && i + 1 < raw.size() && raw[i + 1] == '}')
        {
            plain += '}';
            i += 2;
        }
        else
        {
            // Handle escape sequences
            if (raw[i] == '\\' && i + 1 < raw.size())
            {
                switch (char esc = raw[++i])
                {
                    case 'n':
                        plain += '\n';
                        break;
                    case 't':
                        plain += '\t';
                        break;
                    case 'r':
                        plain += '\r';
                        break;
                    case '\\':
                        plain += '\\';
                        break;
                    case '"':
                        plain += '"';
                        break;
                    case '{':
                        plain += '{';
                        break;
                    case '}':
                        plain += '}';
                        break;
                    default:
                        plain += esc;
                        break;
                }
            }
            else
            {
                plain += raw[i];
            }
            ++i;
        }
    }
    if (!plain.empty())
    {
        segs.push_back({std::move(plain), {}, {}, false});
    }
    return segs;
}

// ── String literal ────────────────────────────────────────────────────────────
Token Lexer::read_string()
{
    size_t start = _pos;
    advance(); // consume opening '"'

    std::string raw;
    bool has_interp = false;
    while (!at_end() && !match('"'))
    {
        if (match('\n'))
        {
            return error_tok(start, "unterminated string literal");
        }
        if (match('{'))
        {
            has_interp = true;
        }
        // Escape handling done in parse_segments; here we capture raw text
        if (match("\\\""))
        {
            raw += '"';
            advance(2);
            continue;
        }
        raw += advance();
    }
    if (at_end())
    {
        return error_tok(start, "unterminated string literal");
    }
    advance(); // consume closing '"'

    Token t = make(TokenKind::String, start);
    if (has_interp)
    {
        t.segments = parse_segments(raw);
    }
    else
    {
        // Unescape for plain strings
        std::string unescaped;
        for (size_t i = 0; i < raw.size(); ++i)
        {
            if (raw[i] == '\\' && i + 1 < raw.size())
            {
                switch (char esc = raw[++i])
                {
                    case 'n':
                        unescaped += '\n';
                        break;
                    case 't':
                        unescaped += '\t';
                        break;
                    case 'r':
                        unescaped += '\r';
                        break;
                    case '\\':
                        unescaped += '\\';
                        break;
                    case '"':
                        unescaped += '"';
                        break;
                    default:
                        unescaped += esc;
                        break;
                }
            }
            else
            {
                unescaped += raw[i];
            }
        }
        t.string_val = std::move(unescaped);
        t.segments.emplace_back(t.string_val, "", "", false);
    }
    return t;
}

// ── Path literal ──────────────────────────────────────────────────────────────
Token Lexer::read_path()
{
    size_t start = _pos;
    advance(); // consume opening '\''

    std::string raw;
    while (!at_end() && current() != '\'')
    {
        if (current() == '\n')
        {
            return error_tok(start, "unterminated path literal");
        }
        raw += advance();
    }
    if (at_end())
    {
        return error_tok(start, "unterminated path literal");
    }
    advance(); // consume closing '\''
    return make_str(TokenKind::Path, start, std::move(raw));
}

// ── Identifier / keyword ──────────────────────────────────────────────────────
static bool is_ident_start(char c) noexcept
{
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}
static bool is_ident_cont(char c) noexcept
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

Token Lexer::read_ident_or_keyword()
{
    size_t start = _pos;

    // Backtick-escaped identifier: `keyword`
    if (match('`'))
    {
        advance();
        std::string name;
        while (!at_end() && current() != '`')
        {
            name += advance();
        }
        if (at_end())
        {
            return error_tok(start, "unterminated backtick identifier");
        }
        advance(); // closing '`'
        auto token = make_str(TokenKind::Identifier, start, std::move(name));
        token.escaped_identifier = true;
        return token;
    }

    while (!at_end() && match(is_ident_cont))
    {
        advance();
    }
    std::string_view text = _src.substr(start, _pos - start);

    // '_' alone is the wildcard/inference placeholder
    if (text == "_")
    {
        return make(TokenKind::Underscore, start);
    }

    if (auto it = KeywordTable.find(text); it != KeywordTable.end())
    {
        return make(it->second, start);
    }
    return make_str(TokenKind::Identifier, start, std::string{text});
}

// ── $ family ─────────────────────────────────────────────────────────────────
Token Lexer::read_dollar()
{
    size_t start = _pos;
    advance(); // consume '$'

    // $( — dynamic closure arg start
    if (match('('))
    {
        advance();
        return make(TokenKind::ClosureArgExpr, start);
    }

    // $0-$9 — positional closure arg
    if (match(isdigit))
    {
        int64_t idx = 0;
        while (!at_end() && match(isdigit))
        {
            idx = idx * 10 + (advance() - '0');
        }
        Token t = make(TokenKind::ClosureArg, start);
        t.int_val = idx;
        return t;
    }

    // $NAME — environment variable ($[letter...])
    if (match_any(isalpha, '_'))
    {
        std::string name;
        while (!at_end() && match(is_ident_cont))
        {
            name += advance();
        }
        return make_str(TokenKind::InjectedVar, start, std::move(name));
    }

    // $ alone — full arg list
    return make(TokenKind::ClosureArgList, start);
}

// ── Operator / punctuation ────────────────────────────────────────────────────
Token Lexer::read_operator()
{
    size_t start = _pos;

    switch (char c = advance())
    {
        case '+':
            return make(TokenKind::Plus, start);
        case '-':
            if (match('>'))
            {
                advance();
                return make(TokenKind::Arrow, start);
            }
            return make(TokenKind::Minus, start);
        case '*':
            return make(TokenKind::Star, start);
        case '/':
            return make(TokenKind::Slash, start);
        case '%':
            return make(TokenKind::Percent, start);
        case '=':
            return make(TokenKind::Eq, start);
        case '!':
            if (match('='))
            {
                advance();
                return make(TokenKind::NEq, start);
            }
            return make(TokenKind::Bang, start);
        case '<':
            if (match('='))
            {
                advance();
                return make(TokenKind::LEq, start);
            }
            return make(TokenKind::Lt, start);
        case '>':
            if (match('='))
            {
                advance();
                return make(TokenKind::GEq, start);
            }
            return make(TokenKind::Gt, start);
        case '&':
            return make(TokenKind::Amp, start);
        case '|':
            if (match('>'))
            {
                advance();
                return make(TokenKind::PipeArrow, start);
            }
            return make(TokenKind::Pipe, start);
        case '~':
            return make(TokenKind::Tilde, start);
        case '^':
            return make(TokenKind::Caret, start);
        case '@':
            return make(TokenKind::At, start);
        case '#':
            return make(TokenKind::Hash, start);
        case '?':
            if (match('?'))
            {
                advance();
                return make(TokenKind::NullCoal, start);
            }
            if (match('.'))
            {
                advance();
                return make(TokenKind::OptChain, start);
            }
            return make(TokenKind::Question, start);
        case '.':
            if (match(".."))
            {
                advance(2);
                return make(TokenKind::DotDotDot, start);
            }
            if (match('.'))
            {
                advance();
                return make(TokenKind::DotDot, start);
            }
            return make(TokenKind::Dot, start);
        case ':':
            if (match(':'))
            {
                advance();
                return make(TokenKind::PathSep, start);
            }
            if (match('}'))
            {
                advance();
                return make(TokenKind::DslClose, start);
            }
            return make(TokenKind::Colon, start);
        case '(':
            return make(TokenKind::LParen, start);
        case ')':
            return make(TokenKind::RParen, start);
        case '{':
            if (current() == ':')
            {
                advance();
                return make(TokenKind::DslOpen, start);
            }
            return make(TokenKind::LBrace, start);
        case '}':
            return make(TokenKind::RBrace, start);
        case '[':
            return make(TokenKind::LBracket, start);
        case ']':
            return make(TokenKind::RBracket, start);
        case ',':
            return make(TokenKind::Comma, start);
        case ';':
            return make(TokenKind::Semicolon, start);
        case '_':
            // Could be identifier starting with '_'
            if (!at_end() && is_ident_cont(current()))
            {
                // Back off and let read_ident_or_keyword handle it (including the _ we just
                // consumed)
                _pos = start;
                return read_ident_or_keyword();
            }
            return make(TokenKind::Underscore, start);
        default:
            return error_tok(start, std::string{"unexpected character '"} + c + '\'');
    }
}

// ── Main scanner ──────────────────────────────────────────────────────────────
Token Lexer::next()
{
    // Drain lookahead buffer first
    if (_buf_valid[0])
    {
        Token t = std::move(_buf[0]);
        _buf[0] = std::move(_buf[1]);
        _buf_valid[0] = _buf_valid[1];
        _buf_valid[1] = false;
        _prev_triggers_semi = t.triggers_semicolon();
        return t;
    }

    // Skip whitespace, handling ASI on newlines
    while (!at_end())
    {
        size_t ws_start = _pos;
        bool saw_newline = false;

        while (!at_end())
        {
            char c = current();
            if (c == '\n')
            {
                saw_newline = true;
                advance();
            }
            else if (c == '\r' || c == ' ' || c == '\t')
            {
                advance();
            }
            else if (c == '/' && lookahead() == '/')
            {
                while (!at_end() && current() != '\n')
                {
                    advance();
                }
            }
            else if (c == '/' && lookahead() == '*')
            {
                advance();
                advance();
                while (!at_end())
                {
                    if (current() == '*' && lookahead() == '/')
                    {
                        advance();
                        advance();
                        break;
                    }
                    advance();
                }
            }
            else
            {
                break;
            }
        }

        // If we saw a newline and the previous token triggers ASI, emit ';'.
        // Suppress before tokens that continue the left-hand expression.
        if (saw_newline && _prev_triggers_semi)
        {
            auto next_is_kw = [&](std::string_view kw) -> bool
            {
                auto const n = static_cast<size_t>(kw.size());
                if (_pos + n > static_cast<size_t>(_src.size()))
                {
                    return false;
                }
                if (_src.substr(_pos, n) != kw)
                {
                    return false;
                }
                size_t after = _pos + n;
                if (after < static_cast<size_t>(_src.size()))
                {
                    char ch = _src[after];
                    if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_')
                    {
                        return false;
                    }
                }
                return true;
            };
            auto next_token_has = [&](TokenKindAnnotation annotation) -> bool
            {
                if (at_end())
                {
                    return false;
                }
                auto is_operator_start = [](char ch) noexcept
                {
                    switch (ch)
                    {
                        case '+':
                        case '-':
                        case '*':
                        case '/':
                        case '%':
                        case '=':
                        case '!':
                        case '<':
                        case '>':
                        case '&':
                        case '|':
                        case '?':
                        case '.':
                        case '~':
                            return true;
                        default:
                            return false;
                    }
                };
                size_t saved_pos = _pos;
                Token token = make(TokenKind::Eof, _pos);
                char c = current();
                if (c == '*' && lookahead() == '(')
                {
                    return false;
                }
                if (c == '$')
                {
                    token = read_dollar();
                }
                else if (is_ident_start(c) || c == '`')
                {
                    token = read_ident_or_keyword();
                }
                else if (is_operator_start(c))
                {
                    token = read_operator();
                }
                else
                {
                    return false;
                }
                _pos = saved_pos;
                return token_kind_has(token.kind, annotation);
            };
            bool suppress = next_is_kw("else") || next_is_kw("catch") || next_token_has(TKA_Binary);
            _prev_triggers_semi = false;
            if (!suppress)
            {
                Token semi;
                semi.kind = TokenKind::Semicolon;
                semi.span = _sm.make_span(static_cast<uint32_t>(ws_start), 0);
                return semi;
            }
        }
        break;
    }

    if (at_end())
    {
        // Final ASI before EOF if needed
        if (_prev_triggers_semi)
        {
            _prev_triggers_semi = false;
            Token semi;
            semi.kind = TokenKind::Semicolon;
            semi.span = _sm.make_span(static_cast<uint32_t>(_pos), 0);
            return semi;
        }
        return make(TokenKind::Eof, _pos);
    }

    Token t;
    char c = current();

    if (c == '"')
    {
        t = read_string();
    }
    else if (c == '\'')
    {
        t = read_path();
    }
    else if (std::isdigit(static_cast<unsigned char>(c)))
    {
        t = read_number();
    }
    else if (is_ident_start(c) || c == '`')
    {
        t = read_ident_or_keyword();
    }
    else if (c == '$')
    {
        t = read_dollar();
    }
    else
    {
        t = read_operator();
    }

    _prev_triggers_semi = t.triggers_semicolon();
    return t;
}

const Token& Lexer::peek()
{
    if (!_buf_valid[0])
    {
        _buf[0] = next();
        _buf_valid[0] = true;
    }
    return _buf[0];
}

const Token& Lexer::peek2()
{
    (void)peek(); // ensure buf[0] is filled
    if (!_buf_valid[1])
    {
        // Temporarily defeat the buffer so next() scans fresh
        bool save0 = _buf_valid[0];
        Token t0 = std::move(_buf[0]);
        _buf_valid[0] = false;

        _buf[1] = next();
        _buf_valid[1] = true;

        _buf[0] = std::move(t0);
        _buf_valid[0] = save0;
    }
    return _buf[1];
}

std::vector<Token> Lexer::tokenize_all()
{
    std::vector<Token> tokens;
    while (true)
    {
        tokens.push_back(next());
        if (tokens.back().is_eof())
        {
            break;
        }
    }
    return tokens;
}

} // namespace elysc
