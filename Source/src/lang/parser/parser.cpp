#include "parser.hpp"

#include <cassert>
#include <cctype>

namespace elysc
{

// Forward-declared free function used in parse_param_list and parse_type.
static bool is_type_start_tok(const Token& t) noexcept
{
    switch (t.kind)
    {
        case TokenKind::Identifier:
        case TokenKind::Ref:
        case TokenKind::Mut:
        case TokenKind::Owned:
        case TokenKind::Shared:
        case TokenKind::Weak:
        case TokenKind::Async:
        case TokenKind::Any:
        case TokenKind::Some:
        case TokenKind::Star:
        case TokenKind::LParen:
        case TokenKind::LBracket:
        case TokenKind::Underscore:
        case TokenKind::Tilde:
        case TokenKind::Hash:
            return true;
        default:
            return false;
    }
}

static bool is_application_arg_start_tok(const Token& t) noexcept
{
    switch (t.kind)
    {
        case TokenKind::Integral:
        case TokenKind::Decimal:
        case TokenKind::String:
        case TokenKind::Path:
        case TokenKind::True:
        case TokenKind::False:
        case TokenKind::Empty:
        case TokenKind::Nil:
        case TokenKind::Identifier:
        case TokenKind::InjectedVar:
        case TokenKind::ClosureArg:
        case TokenKind::ClosureArgList:
        case TokenKind::ClosureArgExpr:
        case TokenKind::Self:
        case TokenKind::LParen:
        case TokenKind::LBracket:
        case TokenKind::Func:
        case TokenKind::Struct:
            return true;
        default:
            return false;
    }
}

static std::string diagnostic_token_name(TokenKind kind)
{
    std::string name{token_kind_name(kind)};
    if (token_kind_has(kind, TKA_Keyword))
    {
        return "'" + name + "'";
    }
    return name;
}

using namespace ast;

// ── Token management ──────────────────────────────────────────────────────────
Parser::Parser(Lexer& lexer, DiagnosticEngine& diag, SharedExecutionLimits limits)
    : Parser(lexer, diag, std::make_shared<ParseContext>(std::move(limits)))
{
}

Parser::Parser(Lexer& lexer, DiagnosticEngine& diag, std::shared_ptr<ParseContext> context)
    : _lexer(lexer), _diag(diag), _context(std::move(context)), _limits(_context->limits),
      _cur(lexer.next())
{
}

const Token& Parser::cur() const noexcept
{
    return _cur;
}

const Token& Parser::peek() noexcept
{
    return _lexer.peek();
}

Token Parser::consume()
{
    Token t = std::move(_cur);
    _cur = _lexer.next();
    if (_cur.is_eof())
    {
        _at_eof = true;
    }
    return t;
}

Token Parser::expect(TokenKind k)
{
    if (_cur.kind != k)
    {
        if (_context->recursion_limit_reported)
        {
            Token fake;
            fake.kind = k;
            fake.span = _cur.span;
            return fake;
        }
        _diag.error(_cur.span, "expected " + diagnostic_token_name(k) + ", got " +
                                   diagnostic_token_name(_cur.kind));
        // Return a synthetic token so callers can continue
        Token fake;
        fake.kind = k;
        fake.span = _cur.span;
        return fake;
    }
    return consume();
}

bool Parser::check(TokenKind k) const noexcept
{
    return _cur.kind == k;
}

bool Parser::match(TokenKind k)
{
    if (_cur.kind == k)
    {
        consume();
        return true;
    }
    return false;
}

SourceSpan Parser::cur_span() const noexcept
{
    return _cur.span;
}

std::string Parser::dsl_token_text(const Token& token) const
{
    std::string_view text = _lexer.source_text(token.span);
    if (!text.empty())
    {
        return std::string{text};
    }
    return std::string{token_kind_name(token.kind)};
}

void Parser::sync()
{
    while (!_at_eof && !check(TokenKind::Semicolon) && !check(TokenKind::RBrace))
    {
        consume();
    }
    if (check(TokenKind::Semicolon))
    {
        consume();
    }
}

// ── Binding powers ────────────────────────────────────────────────────────────
Parser::InfixBP Parser::infix_bp(const Token& t) noexcept
{
    switch (t.kind)
    {
        case TokenKind::PipeArrow:
            return {10, 11, true}; // |>  left-assoc
        case TokenKind::Catch:
            return {15, 16, true}; // catch
        case TokenKind::NullCoal:
            return {21, 20, true}; // ??  right-assoc
        case TokenKind::Or:
            return {30, 31, true}; // or
        case TokenKind::And:
            return {40, 41, true}; // and
        case TokenKind::Eq:
            return {50, 51, true}; // = (cmp or assign)
        case TokenKind::NEq:
            return {50, 51, true}; // !=
        case TokenKind::Lt:
            return {50, 51, true}; // <
        case TokenKind::Gt:
            return {50, 51, true}; // >
        case TokenKind::LEq:
            return {50, 51, true}; // <=
        case TokenKind::GEq:
            return {50, 51, true}; // >=
        case TokenKind::Is:
            return {52, 0, true}; // is (postfix-ish: right=0 to force rhs as type)
        case TokenKind::DotDot:
            return {55, 54, true}; // ..
        case TokenKind::DotDotDot:
            return {55, 54, true}; // ...
        case TokenKind::Plus:
            return {70, 71, true};
        case TokenKind::Minus:
            return {70, 71, true};
        case TokenKind::Star:
            return {80, 81, true};
        case TokenKind::Slash:
            return {80, 81, true};
        case TokenKind::Percent:
            return {80, 81, true};
        default:
            return {};
    }
}

int Parser::prefix_bp(const Token& t) noexcept
{
    switch (t.kind)
    {
        case TokenKind::Not:
            return 45;
        case TokenKind::Minus:
            return 85;
        case TokenKind::Try:
            return 85;
        case TokenKind::Await:
            return 85;
        case TokenKind::Ref:
            return 85;
        case TokenKind::Star:
            return 85; // pack broadcast / struct normalize
        case TokenKind::Bang:
            return 85;
        default:
            return 0;
    }
}

// ── Primary expressions ───────────────────────────────────────────────────────
NodePtr Parser::parse_primary()
{
    SourceSpan s = cur_span();

    // Literals
    if (check(TokenKind::Integral))
    {
        auto t = consume();
        return make_node(s, IntLit{t.int_val});
    }
    if (check(TokenKind::Decimal))
    {
        auto t = consume();
        return make_node(s, FloatLit{t.float_val});
    }
    if (check(TokenKind::True))
    {
        consume();
        return make_node(s, BoolLit{true});
    }
    if (check(TokenKind::False))
    {
        consume();
        return make_node(s, BoolLit{false});
    }
    if (check(TokenKind::Nil))
    {
        consume();
        return make_node(s, NilLit{});
    }
    if (check(TokenKind::Empty))
    {
        consume();
        return make_node(s, EmptyLit{});
    }
    if (check(TokenKind::String))
    {
        auto t = consume();
        StringLit lit;
        for (auto& seg : t.segments)
        {
            ast::StringSegment out;
            out.is_interp = seg.is_interp;
            out.text = seg.text;
            out.closure_param = seg.closure_param;
            if (seg.is_interp)
            {
                // Parse the interpolated source inline
                SourceManager sub_sm{seg.interp_src, "<interp>", _limits};
                DiagnosticEngine sub_diag{_limits};
                Lexer sub_lex{sub_sm, sub_diag};
                Parser sub_p{sub_lex, sub_diag, _context};
                out.expr = sub_p.parse_expr();
                // Propagate errors
                for (const auto& d : sub_diag.diagnostics())
                {
                    _diag.emit(d);
                }
            }
            lit.segments.push_back(std::move(out));
        }
        return make_node(s, std::move(lit));
    }
    if (check(TokenKind::Path))
    {
        auto t = consume();
        return make_node(s, PathLit{t.string_val});
    }
    if (check(TokenKind::InjectedVar))
    {
        auto t = consume();
        return make_node(s, EnvVar{t.string_val});
    }
    if (check(TokenKind::ClosureArg))
    {
        auto t = consume();
        return make_node(s, ClosureArgRef{t.int_val, false});
    }
    if (check(TokenKind::ClosureArgList))
    {
        consume();
        return make_node(s, ClosureArgRef{0, true});
    }
    if (check(TokenKind::ClosureArgExpr))
    {
        consume();
        auto idx = parse_expr();
        expect(TokenKind::RParen);
        return make_node(s, ClosureArgDynamic{std::move(idx)});
    }
    if (check(TokenKind::Underscore))
    {
        consume();
        // In expression position, '_' is a pipe placeholder — represented as WildcardPat
        return make_node(s, WildcardPat{});
    }

    if (check(TokenKind::Hash))
    {
        return parse_dsl_block(DslBlockContext::Expression);
    }

    if (check(TokenKind::Identifier) && cur().string_val == "quote" &&
        _lexer.peek().kind == TokenKind::LBrace)
    {
        consume();
        auto body = parse_block();
        SourceSpan end = body ? body->span : s;
        return make_node(SourceSpan::merge(s, end), QuoteExpr{std::move(body)});
    }

    if (check(TokenKind::Emit) && _lexer.peek().kind == TokenKind::LParen)
    {
        consume();
        return make_node(s, Ident{"emit"});
    }

    // Identifiers and keywords that work as identifiers in expression position
    if (check(TokenKind::Identifier) || check(TokenKind::Self))
    {
        auto t = consume();
        return make_node(s,
                         Ident{t.string_val.empty() ? "self" : t.string_val, t.escaped_identifier});
    }

    // '(' — grouped expression or tuple literal
    if (check(TokenKind::LParen))
    {
        return parse_tuple_or_grouped();
    }

    // '{' — block or closure or case closure
    if (check(TokenKind::LBrace))
    {
        return parse_closure();
    }

    // '[' — dictionary literal
    if (check(TokenKind::LBracket))
    {
        return parse_dict_lit();
    }

    // if / guard / match / lazy / return / throw
    if (check(TokenKind::If))
    {
        return parse_if_expr();
    }
    if (check(TokenKind::Guard))
    {
        return parse_guard_expr();
    }
    if (check(TokenKind::Match))
    {
        return parse_match_expr();
    }

    if (check(TokenKind::Lazy))
    {
        consume();
        auto body = parse_block();
        return make_node(SourceSpan::merge(s, body->span), LazyExpr{std::move(body)});
    }
    if (check(TokenKind::Return))
    {
        consume();
        NodePtr val;
        if (!check(TokenKind::Semicolon) && !check(TokenKind::RBrace) && !_at_eof)
        {
            val = parse_expr();
        }
        SourceSpan end = val ? val->span : s;
        return make_node(SourceSpan::merge(s, end), ReturnExpr{std::move(val)});
    }
    if (check(TokenKind::Throw))
    {
        consume();
        NodePtr type_node;
        // throw TypeName value  or  throw TypeName.  A bare identifier is a
        // type tag only when it follows the type-name convention.
        if (check(TokenKind::Identifier) && !cur().string_val.empty() &&
            std::isupper(static_cast<unsigned char>(cur().string_val.front())))
        {
            type_node = make_node(cur_span(), Ident{cur().string_val, cur().escaped_identifier});
            consume();
        }
        NodePtr val;
        if (!check(TokenKind::Semicolon) && !check(TokenKind::RBrace) && !_at_eof &&
            !check(TokenKind::Comma))
        {
            val = parse_expr(1); // low min_bp to avoid grabbing too much
        }
        SourceSpan end = val ? val->span : (type_node ? type_node->span : s);
        return make_node(SourceSpan::merge(s, end),
                         ThrowExpr{std::move(type_node), std::move(val)});
    }

    // func expression
    if (check(TokenKind::Func))
    {
        return parse_func_expr();
    }
    // struct expression
    if (check(TokenKind::Struct))
    {
        return parse_struct_expr();
    }
    if (check(TokenKind::Enum))
    {
        return parse_enum_expr();
    }

    _diag.error(s, "unexpected token " + diagnostic_token_name(_cur.kind));
    consume(); // skip the bad token
    return make_node(s, NilLit{});
}

// ── Prefix parsing ────────────────────────────────────────────────────────────
NodePtr Parser::parse_prefix()
{
    SourceSpan s = cur_span();
    int bp = prefix_bp(_cur);

    if (bp > 0)
    {
        // Handle special prefix operators
        if (check(TokenKind::Try))
        {
            consume();
            TryKind kind = TryKind::Plain;
            if (check(TokenKind::Question))
            {
                consume();
                kind = TryKind::Optional;
            }
            else if (check(TokenKind::Bang))
            {
                consume();
                kind = TryKind::Force;
            }
            auto operand = parse_expr(bp);
            SourceSpan end = operand ? operand->span : s;
            return make_node(SourceSpan::merge(s, end), TryExpr{std::move(operand), kind});
        }
        if (check(TokenKind::Await))
        {
            consume();
            auto operand = parse_expr(bp);
            SourceSpan end = operand ? operand->span : s;
            return make_node(SourceSpan::merge(s, end), AwaitExpr{std::move(operand)});
        }
        if (check(TokenKind::Ref))
        {
            consume();
            auto target = parse_expr(bp);
            SourceSpan end = target ? target->span : s;
            return make_node(SourceSpan::merge(s, end), RefExpr{std::move(target)});
        }
        if (check(TokenKind::Star))
        {
            consume();
            // '*(' is pack broadcast; '*ident' is normalize
            auto operand = parse_expr(bp);
            SourceSpan end = operand ? operand->span : s;
            return make_node(SourceSpan::merge(s, end), PackBroadcast{std::move(operand)});
        }
        // Regular prefix: not, -
        std::string op = std::string{token_kind_name(_cur.kind)};
        // Store as simple op string
        if (check(TokenKind::Not))
        {
            op = "not";
        }
        else if (check(TokenKind::Bang))
        {
            op = "!";
        }
        else if (check(TokenKind::Minus))
        {
            op = "-";
        }
        else
        {
            op =
                std::string{_cur.string_val.empty() ? token_kind_name(_cur.kind) : _cur.string_val};
        }
        consume();
        auto operand = parse_expr(bp);
        SourceSpan end = operand ? operand->span : s;
        return make_node(SourceSpan::merge(s, end), UnExpr{std::move(op), std::move(operand)});
    }

    return parse_primary();
}

// ── Infix / postfix continuation ──────────────────────────────────────────────
NodePtr Parser::parse_infix(NodePtr left, int min_bp)
{
    while (true)
    {
        auto bp = infix_bp(_cur);
        if (!bp.valid || bp.left < min_bp)
        {
            break;
        }

        SourceSpan op_span = cur_span();

        // catch — special: RHS is one or more catch arms
        if (check(TokenKind::Catch))
        {
            consume();
            std::vector<CatchArm> arms;
            // Either `catch { ... }` (catch-all) or `catch TypeName binding { ... }`
            while (true)
            {
                arms.push_back(parse_catch_arm());
                if (!check(TokenKind::Catch))
                {
                    break;
                }
                consume();
            }
            SourceSpan end = arms.back().body ? arms.back().body->span : op_span;
            left = make_node(SourceSpan::merge(left->span, end),
                             CatchExpr{std::move(left), std::move(arms)});
            continue;
        }

        // is — RHS must be a type expression
        if (check(TokenKind::Is))
        {
            consume();
            auto type_expr = parse_type();
            SourceSpan end = type_expr ? type_expr->span : op_span;
            left = make_node(SourceSpan::merge(left->span, end),
                             IsExpr{std::move(left), std::move(type_expr)});
            continue;
        }

        // .. / ...  — range
        if (check(TokenKind::DotDot) || check(TokenKind::DotDotDot))
        {
            bool inclusive = check(TokenKind::DotDotDot);
            consume();
            NodePtr end_expr;
            auto rhs_bp = infix_bp(_cur);
            // Check if there's an upper bound
            if (!check(TokenKind::Semicolon) && !check(TokenKind::RBrace) &&
                !check(TokenKind::RParen) && !check(TokenKind::Comma) && !_at_eof &&
                (!rhs_bp.valid || rhs_bp.left >= bp.right))
            {
                end_expr = parse_expr(bp.right);
            }
            SourceSpan end = end_expr ? end_expr->span : op_span;
            left = make_node(SourceSpan::merge(left->span, end),
                             RangeExpr{std::move(left), std::move(end_expr), inclusive});
            continue;
        }

        // |> pipe — RHS may contain _ placeholder
        if (check(TokenKind::PipeArrow))
        {
            consume();
            auto right = parse_expr(bp.right);
            SourceSpan end = right ? right->span : op_span;
            left = make_node(SourceSpan::merge(left->span, end),
                             PipeExpr{std::move(left), std::move(right)});
            continue;
        }

        // ?? null coalescing
        if (check(TokenKind::NullCoal))
        {
            consume();
            auto right = parse_expr(bp.right);
            SourceSpan end = right ? right->span : op_span;
            left = make_node(SourceSpan::merge(left->span, end),
                             NullCoalExpr{std::move(left), std::move(right)});
            continue;
        }

        // Regular binary operators
        std::string op;
        switch (_cur.kind)
        {
            case TokenKind::Plus:
                op = "+";
                break;
            case TokenKind::Minus:
                op = "-";
                break;
            case TokenKind::Star:
                op = "*";
                break;
            case TokenKind::Slash:
                op = "/";
                break;
            case TokenKind::Percent:
                op = "%";
                break;
            case TokenKind::Eq:
                op = "=";
                break;
            case TokenKind::NEq:
                op = "!=";
                break;
            case TokenKind::Lt:
                op = "<";
                break;
            case TokenKind::Gt:
                op = ">";
                break;
            case TokenKind::LEq:
                op = "<=";
                break;
            case TokenKind::GEq:
                op = ">=";
                break;
            case TokenKind::And:
                op = "and";
                break;
            case TokenKind::Or:
                op = "or";
                break;
            default:
                _diag.error(op_span, "internal parser error: missing operator mapping for " +
                                         diagnostic_token_name(_cur.kind));
                consume();
                return left;
        }
        consume();
        auto right = parse_expr(bp.right);
        SourceSpan end = right ? right->span : op_span;
        // '=' with an lvalue on the left is mutation assignment, not equality
        if (op == "=" && left && (left->is<Ident>() || left->is<FieldAccess>()))
        {
            left = make_node(SourceSpan::merge(left->span, end),
                             AssignExpr{std::move(left), std::move(right)});
        }
        else
        {
            left = make_node(SourceSpan::merge(left->span, end),
                             BinExpr{std::move(left), std::move(op), std::move(right)});
        }
    }
    return left;
}

// ── Postfix: call, field access, optional chain, index ────────────────────────
NodePtr Parser::parse_call_or_access(NodePtr node, bool allow_application)
{
    while (true)
    {
        // Field access: .field  or  ?.field
        if (check(TokenKind::Dot) || check(TokenKind::OptChain))
        {
            bool optional = check(TokenKind::OptChain);
            consume();
            if (check(TokenKind::Identifier) || token_kind_has(cur().kind, TKA_Keyword))
            {
                SourceSpan end = cur_span();
                std::string field = parse_member_name();
                node = make_node(SourceSpan::merge(node->span, end),
                                 FieldAccess{std::move(node), std::move(field), optional});
            }
            else if (check(TokenKind::Integral))
            {
                auto t = consume();
                node = make_node(SourceSpan::merge(node->span, t.span),
                                 FieldAccess{std::move(node), std::to_string(t.int_val), optional});
            }
            else
            {
                _diag.error(cur_span(), "expected field name after '.'");
            }
            continue;
        }

        // Call: callee(args)
        if (check(TokenKind::LParen))
        {
            consume(); // '('
            auto args = parse_arg_list();
            expect(TokenKind::RParen);
            SourceSpan end = cur_span();
            SourceSpan merged = SourceSpan::merge(node->span, end);
            if (node->is<Ident>() && args.size() == 1 && args[0].name.empty() && !args[0].is_ref)
            {
                const auto& callee = node->get<Ident>().name;
                if (callee == "splice")
                {
                    node = make_node(merged, SpliceExpr{std::move(args[0].value)});
                    continue;
                }
                if (callee == "emit")
                {
                    node = make_node(merged, EmitExpr{std::move(args[0].value)});
                    continue;
                }
            }
            node = make_node(merged, CallExpr{std::move(node), std::move(args)});
            continue;
        }

        // Trailing closure: callee { ... }  (single closure arg)
        // Only attach if node is potentially callable (Ident, CallExpr, FieldAccess).
        // Never attach to literals (BoolLit, IntLit, etc.) since they aren't callable.
        if (check(TokenKind::LBrace) && !_suppress_trailing_closure)
        {
            bool callable = node->is<Ident>() || node->is<CallExpr>() || node->is<FieldAccess>();
            if (!callable)
            {
                break;
            }
            SourceSpan s = cur_span();
            auto closure = parse_closure();
            std::vector<Arg> args;
            args.push_back({"", std::move(closure)});
            node = make_node(SourceSpan::merge(node->span, s),
                             CallExpr{std::move(node), std::move(args)});
            continue;
        }

        if (allow_application && is_application_arg_start_tok(_cur))
        {
            auto arg_value = parse_prefix();
            arg_value = parse_call_or_access(std::move(arg_value), false);
            SourceSpan end = arg_value ? arg_value->span : node->span;
            std::vector<Arg> args;
            args.push_back({"", std::move(arg_value)});
            node = make_node(SourceSpan::merge(node->span, end),
                             CallExpr{std::move(node), std::move(args)});
            continue;
        }

        // Postfix '?' — optional type suffix (handled in type parsing, not here)
        break;
    }
    return node;
}

// ── Top-level expression parser ────────────────────────────────────────────────
NodePtr Parser::parse_expr(int min_bp)
{
    RecursionGuard recursion{_context->recursion_depth, _limits->parser_recursion};
    if (!recursion)
    {
        if (!_context->recursion_limit_reported)
        {
            _context->recursion_limit_reported = true;
            _diag.error(cur_span(), "parser recursion limit exceeded");
        }
        return nullptr;
    }
    try
    {
        auto left = parse_prefix();
        if (!left)
        {
            return nullptr;
        }
        left = parse_call_or_access(std::move(left));
        if (!left)
        {
            return nullptr;
        }
        left = parse_infix(std::move(left), min_bp);
        return left;
    }
    catch (const AstLimitExceeded&)
    {
        if (_context->recursion_depth == 1)
        {
            return nullptr;
        }
        throw;
    }
}

NodePtr Parser::parse_dsl_block(DslBlockContext context)
{
    SourceSpan start = cur_span();
    expect(TokenKind::Hash);
    std::string name = parse_qualified_identifier();
    expect(TokenKind::DslOpen);

    DslBlock block;
    block.plugin = std::move(name);
    block.context = context;
    int depth = 1;
    SourceSpan end = start;

    while (!_at_eof && !check(TokenKind::Eof))
    {
        if (check(TokenKind::DslOpen))
        {
            ++depth;
            Token token = consume();
            block.tokens.push_back(DslToken{token.kind, dsl_token_text(token), token.span});
            end = token.span;
            continue;
        }
        if (check(TokenKind::DslClose))
        {
            Token token = consume();
            --depth;
            if (depth == 0)
            {
                end = token.span;
                return make_node(SourceSpan::merge(start, end), std::move(block));
            }
            block.tokens.push_back(DslToken{token.kind, dsl_token_text(token), token.span});
            end = token.span;
            continue;
        }

        Token token = consume();
        block.tokens.push_back(DslToken{token.kind, dsl_token_text(token), token.span});
        end = token.span;
    }

    _diag.error(start, "unterminated DSL block");
    return make_node(SourceSpan::merge(start, end), std::move(block));
}

// ── Tuple / grouped ───────────────────────────────────────────────────────────
NodePtr Parser::parse_tuple_or_grouped()
{
    SourceSpan s = cur_span();
    expect(TokenKind::LParen);

    if (check(TokenKind::RParen))
    {
        consume();
        // Unit ()
        return make_node(s, TupleLit{});
    }

    // Parse first element
    TupleLit result;

    while (!check(TokenKind::RParen) && !_at_eof)
    {
        TupleLit::Elem elem;
        if (match(TokenKind::Dot))
        {
            elem.name = parse_member_name();
            elem.value = parse_expr();
        }
        else
        {
            elem.value = parse_expr();
        }
        result.elements.push_back(std::move(elem));
        if (!match(TokenKind::Comma))
        {
            break;
        }
        // Allow trailing comma
        if (check(TokenKind::RParen))
        {
            break;
        }
    }
    expect(TokenKind::RParen);

    // If single positional element → grouped expression (unwrap)
    if (result.elements.size() == 1 && result.elements[0].name.empty())
    {
        return std::move(result.elements[0].value);
    }
    return make_node(s, std::move(result));
}

// ── Dictionary literal ───────────────────────────────────────────────────────
// `[key value, key value, ...]`  → DictLit
// Per spec §8.9: `["abc" 42, "def" 123]` — space-separated key-value pairs
NodePtr Parser::parse_dict_lit()
{
    SourceSpan s = cur_span();
    expect(TokenKind::LBracket);

    // Empty dict []
    if (check(TokenKind::RBracket))
    {
        consume();
        return make_node(s, DictLit{});
    }

    DictLit result;
    while (!check(TokenKind::RBracket) && !_at_eof)
    {
        auto key = parse_prefix();
        key = parse_call_or_access(std::move(key), false);
        key = parse_infix(std::move(key), 0);
        auto val = parse_expr();
        result.entries.push_back({std::move(key), std::move(val)});
        if (!match(TokenKind::Comma))
        {
            break;
        }
        if (check(TokenKind::RBracket))
        {
            break;
        }
    }
    expect(TokenKind::RBracket);
    return make_node(s, std::move(result));
}

// ── Block ─────────────────────────────────────────────────────────────────────
NodePtr Parser::parse_block()
{
    SourceSpan s = cur_span();
    expect(TokenKind::LBrace);

    Block blk;
    while (!check(TokenKind::RBrace) && !_at_eof)
    {
        auto stmt = parse_decl();
        if (stmt)
        {
            blk.stmts.push_back(std::move(stmt));
        }
        // consume optional semicolons
        while (match(TokenKind::Semicolon))
        {
        }
    }
    expect(TokenKind::RBrace);
    return make_node(s, std::move(blk));
}

NodePtr Parser::parse_block_or_expr()
{
    if (check(TokenKind::LBrace))
    {
        return parse_block();
    }
    return parse_expr();
}

// ── if expression ─────────────────────────────────────────────────────────────
NodePtr Parser::parse_if_expr()
{
    RecursionGuard recursion{_context->recursion_depth, _limits->parser_recursion};
    if (!recursion)
    {
        if (!_context->recursion_limit_reported)
        {
            _context->recursion_limit_reported = true;
            _diag.error(cur_span(), "parser recursion limit exceeded");
        }
        return nullptr;
    }
    SourceSpan s = cur_span();
    expect(TokenKind::If);
    auto saved_suppress_trailing_closure = _suppress_trailing_closure;
    _suppress_trailing_closure = true;
    auto cond = parse_expr();
    _suppress_trailing_closure = saved_suppress_trailing_closure;
    if (!cond)
    {
        return nullptr;
    }
    auto then_ = parse_block();
    if (!then_)
    {
        return nullptr;
    }
    NodePtr else_;
    if (match(TokenKind::Else))
    {
        if (check(TokenKind::If))
        {
            else_ = parse_if_expr(); // else if chaining
        }
        else
        {
            else_ = parse_block();
        }
        if (!else_)
        {
            return nullptr;
        }
    }
    SourceSpan end = else_ ? else_->span : then_->span;
    return make_node(SourceSpan::merge(s, end),
                     IfExpr{std::move(cond), std::move(then_), std::move(else_)});
}

// ── guard expression ──────────────────────────────────────────────────────────
NodePtr Parser::parse_guard_expr()
{
    SourceSpan s = cur_span();
    expect(TokenKind::Guard);

    // guard let name = value else { ... }
    if (check(TokenKind::Let))
    {
        consume();
        auto name_tok = expect(TokenKind::Identifier);
        std::string name = name_tok.string_val;
        NodePtr type_annot;
        if (match(TokenKind::Colon))
        {
            type_annot = parse_type();
        }
        expect(TokenKind::Eq);
        auto value = parse_expr();
        expect(TokenKind::Else);
        auto else_blk = parse_block();
        SourceSpan end = else_blk->span;
        return make_node(SourceSpan::merge(s, end),
                         GuardLetExpr{std::move(name), std::move(type_annot), std::move(value),
                                      std::move(else_blk)});
    }

    auto cond = parse_expr();
    expect(TokenKind::Else);
    auto else_blk = parse_block();
    SourceSpan end = else_blk->span;
    return make_node(SourceSpan::merge(s, end), GuardExpr{std::move(cond), std::move(else_blk)});
}

// ── match expression ──────────────────────────────────────────────────────────
NodePtr Parser::parse_match_expr()
{
    SourceSpan s = cur_span();
    expect(TokenKind::Match);
    auto saved_suppress_trailing_closure = _suppress_trailing_closure;
    _suppress_trailing_closure = true;
    auto subject = parse_expr();
    _suppress_trailing_closure = saved_suppress_trailing_closure;
    expect(TokenKind::LBrace);

    std::vector<CaseArm> arms;
    while (!check(TokenKind::RBrace) && !_at_eof)
    {
        arms.push_back(parse_case_arm());
        while (match(TokenKind::Semicolon))
        {
        }
    }
    expect(TokenKind::RBrace);
    return make_node(s, MatchExpr{std::move(subject), std::move(arms)});
}

// ── Closure / block / case closure ───────────────────────────────────────────
NodePtr Parser::parse_closure()
{
    SourceSpan s = cur_span();
    expect(TokenKind::LBrace);

    // Case closure: `{ case P -> body; ... }`
    if (check(TokenKind::Case))
    {
        std::vector<CaseArm> arms;
        while (!check(TokenKind::RBrace) && !_at_eof)
        {
            arms.push_back(parse_case_arm());
            while (match(TokenKind::Semicolon))
            {
            }
        }
        expect(TokenKind::RBrace);
        return make_node(s, CaseClosure{std::move(arms)});
    }

    // Closure shorthand using $0, $1, $, etc. — `{ $0 * 2 }` or `{ $ }`
    if (check(TokenKind::ClosureArg) || check(TokenKind::ClosureArgList))
    {
        Block blk;
        while (!check(TokenKind::RBrace) && !_at_eof)
        {
            auto stmt = parse_decl();
            if (stmt)
            {
                blk.stmts.push_back(std::move(stmt));
            }
            while (match(TokenKind::Semicolon))
            {
            }
        }
        expect(TokenKind::RBrace);
        return make_node(s, ClosureExpr{{}, make_node(s, std::move(blk))});
    }

    // Check if this is a closure with explicit params: `{ x, y -> body }`
    // Heuristic: if we see an identifier followed by ',' or '->', it's a closure.
    {
        bool is_closure = false;
        if (check(TokenKind::Identifier))
        {
            const auto& next = _lexer.peek();
            if (next.kind == TokenKind::Arrow || next.kind == TokenKind::Comma)
            {
                is_closure = true;
            }
        }

        if (is_closure)
        {
            std::vector<std::string> params;
            while (check(TokenKind::Identifier))
            {
                params.push_back(consume().string_val);
                if (!match(TokenKind::Comma))
                {
                    break;
                }
            }
            expect(TokenKind::Arrow);
            auto body = parse_expr();
            // allow semicolons and trailing content as multi-statement body
            if (check(TokenKind::Semicolon) || check(TokenKind::Let))
            {
                Block blk;
                blk.stmts.push_back(std::move(body));
                while (match(TokenKind::Semicolon))
                {
                }
                while (!check(TokenKind::RBrace) && !_at_eof)
                {
                    auto stmt = parse_decl();
                    if (stmt)
                    {
                        blk.stmts.push_back(std::move(stmt));
                    }
                    while (match(TokenKind::Semicolon))
                    {
                    }
                }
                body = make_node(s, std::move(blk));
            }
            expect(TokenKind::RBrace);
            return make_node(s, ClosureExpr{std::move(params), std::move(body)});
        }
    }

    // Plain block
    Block blk;
    while (!check(TokenKind::RBrace) && !_at_eof)
    {
        auto stmt = parse_decl();
        if (stmt)
        {
            blk.stmts.push_back(std::move(stmt));
        }
        while (match(TokenKind::Semicolon))
        {
        }
    }
    expect(TokenKind::RBrace);
    return make_node(s, std::move(blk));
}

// ── Case / catch arms ──────────────────────────────────────────────────────────
CaseArm Parser::parse_case_arm()
{
    expect(TokenKind::Case);
    auto pat = parse_pattern();
    NodePtr guard;
    if (match(TokenKind::Where))
    {
        guard = parse_expr();
    }
    expect(TokenKind::Arrow);
    auto body = parse_expr();
    return CaseArm{std::move(pat), std::move(guard), std::move(body)};
}

CatchArm Parser::parse_catch_arm()
{
    CatchArm arm;
    // `catch TypeName binding { ... }`, `catch { ... }`, or `catch { e -> ... }`
    if (check(TokenKind::LBrace))
    {
        SourceSpan s = cur_span();
        consume();
        if (check(TokenKind::Identifier) && _lexer.peek().kind == TokenKind::Arrow)
        {
            arm.binding = consume().string_val;
            expect(TokenKind::Arrow);
            auto body = parse_expr();
            if (check(TokenKind::Semicolon) || check(TokenKind::Let))
            {
                Block blk;
                blk.stmts.push_back(std::move(body));
                while (match(TokenKind::Semicolon))
                {
                }
                while (!check(TokenKind::RBrace) && !_at_eof)
                {
                    auto stmt = parse_decl();
                    if (stmt)
                    {
                        blk.stmts.push_back(std::move(stmt));
                    }
                    while (match(TokenKind::Semicolon))
                    {
                    }
                }
                body = make_node(s, std::move(blk));
            }
            expect(TokenKind::RBrace);
            arm.body = std::move(body);
        }
        else
        {
            Block blk;
            while (!check(TokenKind::RBrace) && !_at_eof)
            {
                auto stmt = parse_decl();
                if (stmt)
                {
                    blk.stmts.push_back(std::move(stmt));
                }
                while (match(TokenKind::Semicolon))
                {
                }
            }
            expect(TokenKind::RBrace);
            arm.body = make_node(s, std::move(blk));
        }
        return arm;
    }
    // Named type catch
    arm.type_pat = parse_type_primary();
    if (check(TokenKind::Identifier))
    {
        arm.binding = consume().string_val;
    }
    arm.body = parse_block();
    return arm;
}

// ── Argument list ─────────────────────────────────────────────────────────────
std::vector<Arg> Parser::parse_arg_list()
{
    std::vector<Arg> args;
    if (check(TokenKind::RParen))
    {
        return args;
    }

    bool named = check(TokenKind::Dot);

    while (!check(TokenKind::RParen) && !_at_eof)
    {
        Arg arg;
        if (named && match(TokenKind::Dot))
        {
            arg.name = parse_member_name();
            if (check(TokenKind::Ref))
            {
                consume();
                arg.is_ref = true;
            }
            arg.value = parse_expr();
        }
        else
        {
            // Positional, or ref: ref expr
            if (check(TokenKind::Ref))
            {
                consume(); // consume 'ref' for ref marker — treat as positional
                arg.is_ref = true;
            }
            arg.value = parse_expr();
        }
        args.push_back(std::move(arg));
        if (!match(TokenKind::Comma))
        {
            break;
        }
        if (check(TokenKind::RParen))
        {
            break;
        }
    }
    return args;
}

// ── Parameter list ─────────────────────────────────────────────────────────────
std::vector<Param> Parser::parse_param_list(bool& named_out)
{
    std::vector<Param> params;
    named_out = false;
    if (check(TokenKind::RParen))
    {
        return params;
    }

    // Heuristic: if first looks like `ident TypeExpr`, it's named params.
    // If it looks like just `TypeExpr`, it's positional.
    // We use: if we see `ident TypeExpr` (ident followed by a type-start), named.
    // If we just see a type, positional.

    // Determine named vs positional by peeking
    // Named: `name Type` or `name Type = default`
    // Positional: `Type` or `*Type`
    bool first = true;

    while (!check(TokenKind::RParen) && !_at_eof)
    {
        Param p;

        // Named parameter: `.name Type`.
        bool this_named = false;
        if (check(TokenKind::Dot))
        {
            this_named = true;
        }

        if (first)
        {
            named_out = this_named;
            first = false;
        }
        else if (this_named != named_out)
        {
            _diag.error(cur_span(),
                        "function parameters must be either all named or all positional");
        }

        if (this_named)
        {
            consume();
            p.name = parse_member_name();
        }
        p.type_annot = parse_type();
        p.is_ref = p.type_annot && p.type_annot->is<RefTypeExpr>();
        if (match(TokenKind::Eq))
        {
            p.default_val = parse_expr();
        }
        params.push_back(std::move(p));
        if (!match(TokenKind::Comma))
        {
            break;
        }
        if (check(TokenKind::RParen))
        {
            break;
        }
    }
    return params;
}

// ── func expression ──────────────────────────────────────────────────────────
NodePtr Parser::parse_func_expr()
{
    SourceSpan s = cur_span();
    expect(TokenKind::Func);

    NodePtr type_params;
    if (check(TokenKind::Lt))
    {
        type_params = parse_generic_params();
    }

    expect(TokenKind::LParen);
    bool named;
    auto params = parse_param_list(named);
    expect(TokenKind::RParen);

    NodePtr return_type;
    if (match(TokenKind::Arrow))
    {
        return_type = parse_type();
    }

    auto body = parse_block();
    SourceSpan end = body->span;
    return make_node(SourceSpan::merge(s, end),
                     FuncExpr{std::move(type_params), std::move(params), std::move(return_type),
                              std::move(body), named});
}

// ── struct expression ─────────────────────────────────────────────────────────
NodePtr Parser::parse_struct_expr()
{
    SourceSpan s = cur_span();
    expect(TokenKind::Struct);

    NodePtr type_params;
    if (check(TokenKind::Lt))
    {
        type_params = parse_generic_params();
    }

    expect(TokenKind::LParen);
    std::vector<StructField> fields;
    while (!check(TokenKind::RParen) && !_at_eof)
    {
        StructField f;
        expect(TokenKind::Dot);
        f.name = expect(TokenKind::Identifier).string_val;
        f.type_annot = parse_type();
        fields.push_back(std::move(f));
        if (!match(TokenKind::Comma))
        {
            break;
        }
        if (check(TokenKind::RParen))
        {
            break;
        }
    }
    expect(TokenKind::RParen);
    return make_node(s, StructExpr{std::move(type_params), std::move(fields)});
}

NodePtr Parser::parse_enum_expr()
{
    SourceSpan s = cur_span();
    expect(TokenKind::Enum);
    expect(TokenKind::LBrace);

    std::vector<EnumCase> cases;
    while (!check(TokenKind::RBrace) && !_at_eof)
    {
        EnumCase enum_case;
        enum_case.name = expect(TokenKind::Identifier).string_val;
        if (match(TokenKind::LParen))
        {
            while (!check(TokenKind::RParen) && !_at_eof)
            {
                StructField field;
                expect(TokenKind::Dot);
                field.name = expect(TokenKind::Identifier).string_val;
                field.type_annot = parse_type();
                enum_case.fields.push_back(std::move(field));
                if (!match(TokenKind::Comma)) break;
            }
            expect(TokenKind::RParen);
        }
        cases.push_back(std::move(enum_case));
        while (match(TokenKind::Semicolon))
        {
        }
    }
    expect(TokenKind::RBrace);
    return make_node(s, EnumExpr{std::move(cases)});
}

// ── Generic type parameters ───────────────────────────────────────────────────
NodePtr Parser::parse_generic_params()
{
    SourceSpan s = cur_span();
    expect(TokenKind::Lt);

    GenericTypeParams gtp;
    // Every parameter must carry an explicit introducer (Docs/LANGUAGE.md §11.1):
    //   forall Name              — unconstrained universal
    //   any TraitExpr Name       — trait-constrained (the `any` is required)
    // A single `where` clause may follow all parameters.
    while (!check(TokenKind::Gt) && !_at_eof)
    {
        if (check(TokenKind::Where))
        {
            break;
        } // `where` terminates the param list

        TypeParam tp;
        if (match(TokenKind::Forall))
        {
            // forall Name — unconstrained universal quantification.
            tp.name = expect(TokenKind::Identifier).string_val;
            tp.is_any = false;
        }
        else if (match(TokenKind::Any))
        {
            // any TraitExpr Name — the `any` introducer is mandatory for any
            // trait or trait-expression constraint.
            if (check(TokenKind::Identifier) && _lexer.peek().kind == TokenKind::Identifier)
            {
                // Fast path: `any Trait Name` (two bare identifiers).
                auto trait_tok = consume();
                tp.constraint = make_node(trait_tok.span, NamedTypeExpr{trait_tok.string_val, {}});
            }
            else
            {
                // Combinator constraint: `any (A & B) Name`, `any ~Float Name`, …
                tp.constraint = parse_type();
            }
            tp.name = expect(TokenKind::Identifier).string_val;
            tp.is_any = true;
        }
        else
        {
            _diag.error(cur_span(), "generic parameter must be introduced by 'forall' or 'any'");
            if (check(TokenKind::Identifier))
            {
                tp.name = consume().string_val;
            }
        }
        gtp.params.push_back(std::move(tp));
        if (!match(TokenKind::Comma))
        {
            break;
        }
    }

    // A single `where` clause may follow all parameters (Docs/LANGUAGE_TYPE.md §8.4).
    if (match(TokenKind::Where))
    {
        gtp.where_clause = parse_where_clause();
    }

    expect(TokenKind::Gt);

    return make_node(s, std::move(gtp));
}

// ── parse_where_clause ───────────────────────────────────────────────────────
// A restricted boolean-constraint parser that stops at the closing '>' (it does
// NOT treat '>' as a comparison operator).  Grammar:
//   where_or   := where_and ( 'or'  where_and )*
//   where_and  := where_not ( 'and' where_not )*
//   where_not  := 'not'? where_atom
//   where_atom := '(' where_or ')'
//              |  Ident 'is' type_primary          // trait / type test
//              |  Ident ( '!=' | '=' ) Ident       // type (in)equality
NodePtr Parser::parse_where_clause()
{
    // where_atom
    auto parse_atom = [&]() -> NodePtr
    {
        SourceSpan s = cur_span();
        if (match(TokenKind::LParen))
        {
            auto inner = parse_where_clause();
            expect(TokenKind::RParen);
            return inner;
        }
        auto subject = parse_prefix(); // typically `Ident`
        if (match(TokenKind::Is))
        {
            auto ty = parse_type_primary();
            return make_node(SourceSpan::merge(s, ty->span),
                             IsExpr{std::move(subject), std::move(ty)});
        }
        if (check(TokenKind::NEq) || check(TokenKind::Eq))
        {
            std::string op = check(TokenKind::NEq) ? "!=" : "=";
            consume();
            auto rhs = parse_prefix(); // another type parameter
            return make_node(SourceSpan::merge(s, rhs->span),
                             BinExpr{std::move(subject), std::move(op), std::move(rhs)});
        }
        return subject;
    };
    // where_not
    auto parse_not = [&]() -> NodePtr
    {
        SourceSpan s = cur_span();
        if (match(TokenKind::Not))
        {
            auto operand = parse_atom();
            return make_node(SourceSpan::merge(s, operand->span),
                             UnExpr{"not", std::move(operand)});
        }
        return parse_atom();
    };
    // where_and
    auto parse_and = [&]() -> NodePtr
    {
        auto left = parse_not();
        while (check(TokenKind::And))
        {
            consume();
            auto right = parse_not();
            left = make_node(SourceSpan::merge(left->span, right->span),
                             BinExpr{std::move(left), "and", std::move(right)});
        }
        return left;
    };
    // where_or
    auto left = parse_and();
    while (check(TokenKind::Or))
    {
        consume();
        auto right = parse_and();
        left = make_node(SourceSpan::merge(left->span, right->span),
                         BinExpr{std::move(left), "or", std::move(right)});
    }
    return left;
}

// ── Declarations ─────────────────────────────────────────────────────────────
NodePtr Parser::parse_let_decl(ast::LetModifier mod)
{
    SourceSpan s = cur_span();
    expect(TokenKind::Let);

    bool is_mut = match(TokenKind::Mut);

    std::string name;
    bool name_escaped = false;
    SourceSpan binding_span = cur_span();
    NodePtr pattern;
    if (check(TokenKind::Identifier) && _lexer.peek().kind != TokenKind::Percent)
    {
        auto name_tok = consume();
        name = name_tok.string_val;
        name_escaped = name_tok.escaped_identifier;
        binding_span = name_tok.span;
    }
    else
    {
        pattern = parse_pattern();
        binding_span = pattern ? pattern->span : binding_span;
    }

    NodePtr type_annot;
    if (match(TokenKind::Colon))
    {
        type_annot = parse_type();
    }

    NodePtr value;
    if (mod.is_intrinsic)
    {
        if (match(TokenKind::Eq))
        {
            // Compatibility with the original signature-only intrinsic form:
            // `intrinsic let name : T =`.
        }
    }
    else
    {
        expect(TokenKind::Eq);
        value = parse_expr();
    }

    SourceSpan end = value ? value->span : binding_span;
    return make_node(SourceSpan::merge(s, end),
                     LetDecl{std::move(name), std::move(pattern), std::move(type_annot),
                             std::move(value), mod, is_mut, name_escaped});
}

NodePtr Parser::parse_macro_decl(ast::LetModifier mod)
{
    SourceSpan s = cur_span();
    expect(TokenKind::Macro);
    mod.is_macro = true;

    if (mod.is_static)
    {
        _diag.error(s, "macro declarations cannot be marked 'static'");
    }
    if (mod.is_intrinsic)
    {
        _diag.error(s, "macro declarations cannot be marked 'intrinsic'");
    }

    std::string name = expect(TokenKind::Identifier).string_val;
    expect(TokenKind::Eq);
    NodePtr value = parse_expr();

    SourceSpan end = value ? value->span : s;
    return make_node(SourceSpan::merge(s, end), MacroDecl{std::move(name), std::move(value), mod});
}

NodePtr Parser::parse_use_decl(ast::LetModifier mod)
{
    SourceSpan s = cur_span();
    expect(TokenKind::Use);

    if (mod.is_static)
    {
        _diag.error(s, "use declarations cannot be marked 'static'");
    }
    if (mod.is_intrinsic)
    {
        _diag.error(s, "use declarations cannot be marked 'intrinsic'");
    }

    std::string name = expect(TokenKind::Identifier).string_val;
    std::vector<Param> params;
    bool is_expression = false;
    if (match(TokenKind::LParen))
    {
        is_expression = true;
        while (!check(TokenKind::RParen) && !_at_eof)
        {
            Param param;
            param.name = expect(TokenKind::Identifier).string_val;
            expect(TokenKind::Colon);
            param.type_annot = parse_type();
            params.push_back(std::move(param));
            if (!match(TokenKind::Comma))
            {
                break;
            }
        }
        expect(TokenKind::RParen);
    }
    expect(TokenKind::Eq);
    NodePtr replacement = is_expression ? parse_expr() : parse_type();

    SourceSpan end = replacement ? replacement->span : s;
    return make_node(
        SourceSpan::merge(s, end),
        UseDecl{std::move(name), std::move(params), std::move(replacement), mod, is_expression});
}

NodePtr Parser::parse_emit_decl()
{
    SourceSpan s = cur_span();
    expect(TokenKind::Emit);

    if (check(TokenKind::LParen))
    {
        consume();
        auto args = parse_arg_list();
        expect(TokenKind::RParen);
        if (args.size() == 1 && args[0].name.empty() && !args[0].is_ref)
        {
            SourceSpan end = args[0].value ? args[0].value->span : s;
            return make_node(SourceSpan::merge(s, end), EmitExpr{std::move(args[0].value)});
        }
        _diag.error(s, "emit expression expects exactly one positional argument");
        return make_node(s, EmitExpr{nullptr});
    }

    NodePtr value;
    if (!check(TokenKind::Semicolon) && !check(TokenKind::RBrace) && !check(TokenKind::Eof))
    {
        value = parse_expr();
    }

    SourceSpan end = value ? value->span : s;
    return make_node(SourceSpan::merge(s, end), EmitDecl{std::move(value)});
}

NodePtr Parser::parse_trait_decl()
{
    SourceSpan s = cur_span();
    expect(TokenKind::Trait);

    NodePtr type_params;
    if (check(TokenKind::Lt))
    {
        type_params = parse_generic_params();
    }

    std::string name = expect(TokenKind::Identifier).string_val;

    // Named trait combination: `trait Name = TraitExpr` (Docs/LANGUAGE_TYPE.md §6.4).
    if (check(TokenKind::Eq))
    {
        if (type_params)
        {
            _diag.error(s, "trait alias may not declare type parameters");
        }
        expect(TokenKind::Eq);
        auto type = parse_type();
        return make_node(s, TraitAliasDecl{std::move(name), std::move(type)});
    }

    expect(TokenKind::LBrace);

    NodeList members;
    while (!check(TokenKind::RBrace) && !_at_eof)
    {
        NodePtr m;
        if (check(TokenKind::Associated))
        {
            m = parse_associated_type_decl();
        }
        else if (check(TokenKind::Identifier) &&
                 (_lexer.peek().kind == TokenKind::LParen || _lexer.peek().kind == TokenKind::Lt))
        {
            // Bare method declaration: `name(params) -> Ret` (Docs/LANGUAGE.md §10.1).
            m = parse_method_decl();
        }
        else
        {
            m = parse_decl();
        }
        if (m)
        {
            members.push_back(std::move(m));
        }
        while (match(TokenKind::Semicolon))
        {
        }
    }
    expect(TokenKind::RBrace);
    return make_node(s, TraitDecl{std::move(name), std::move(type_params), std::move(members)});
}

// ── method declaration (trait / extend body) ──────────────────────────────────
// Parses `name(params) -> Ret` (trait: signature only) or
// `name(params) -> Ret { body }` (extend: with body).  Normalized to a
// `LetDecl` binding a `FuncExpr` so the checker / evaluator reuse existing
// machinery; a signature-only method has a null FuncExpr body.
NodePtr Parser::parse_method_decl()
{
    SourceSpan s = cur_span();
    std::string name = expect(TokenKind::Identifier).string_val;

    NodePtr type_params;
    if (check(TokenKind::Lt))
    {
        type_params = parse_generic_params();
    }

    expect(TokenKind::LParen);
    bool named;
    auto params = parse_param_list(named);
    expect(TokenKind::RParen);

    NodePtr return_type;
    if (match(TokenKind::Arrow))
    {
        return_type = parse_type();
    }

    NodePtr body;
    if (check(TokenKind::LBrace))
    {
        body = parse_block();
    }

    SourceSpan end = body ? body->span : return_type ? return_type->span : s;
    auto fn = make_node(SourceSpan::merge(s, end),
                        FuncExpr{std::move(type_params), std::move(params), std::move(return_type),
                                 std::move(body), named});

    LetDecl ld;
    ld.name = name;
    ld.value = std::move(fn);
    return make_node(SourceSpan::merge(s, end), std::move(ld));
}

NodeList Parser::parse_property_decls(const ast::Node* target_type)
{
    SourceSpan s = cur_span();
    std::string name = expect(TokenKind::Identifier).string_val;
    expect(TokenKind::LBrace);

    NodePtr getter_body;
    std::vector<Param> setter_params;
    NodePtr setter_body;
    bool setter_named = false;
    while (!check(TokenKind::RBrace) && !_at_eof)
    {
        if (check(TokenKind::Identifier) && cur().string_val == "get")
        {
            consume();
            getter_body = parse_block();
        }
        else if (check(TokenKind::Identifier) && cur().string_val == "set")
        {
            consume();
            if (check(TokenKind::LParen))
            {
                expect(TokenKind::LParen);
                setter_params = parse_param_list(setter_named);
                expect(TokenKind::RParen);
            }
            if (check(TokenKind::LBrace)) setter_body = parse_block();
        }
        else
        {
            _diag.error(cur_span(), "expected property accessor 'get' or 'set'");
            sync();
        }
    }
    expect(TokenKind::RBrace);

    NodeList decls;
    std::vector<Param> params;
    params.push_back(Param{"self", clone_node(target_type), nullptr, false});
    SourceSpan end = getter_body ? getter_body->span : s;
    auto fn = make_node(SourceSpan::merge(s, end), FuncExpr{nullptr, std::move(params), nullptr,
                                                            std::move(getter_body), false});

    LetDecl ld;
    ld.name = name;
    ld.value = std::move(fn);
    decls.push_back(make_node(SourceSpan::merge(s, end), std::move(ld)));

    if (setter_body)
    {
        SourceSpan self_span = target_type ? target_type->span : s;
        auto mut_self = make_node(self_span, MutTypeExpr{clone_node(target_type)});
        auto ref_mut_self = make_node(self_span, RefTypeExpr{std::move(mut_self)});
        std::vector<Param> setter_all_params;
        setter_all_params.push_back(Param{"self", std::move(ref_mut_self), nullptr, true});
        setter_all_params.insert(setter_all_params.end(),
                                 std::make_move_iterator(setter_params.begin()),
                                 std::make_move_iterator(setter_params.end()));
        SourceSpan setter_end = setter_body->span;
        auto setter_fn = make_node(SourceSpan::merge(s, setter_end),
                                   FuncExpr{nullptr, std::move(setter_all_params), nullptr,
                                            std::move(setter_body), setter_named});
        LetDecl setter_ld;
        setter_ld.name = "__set_" + name;
        setter_ld.value = std::move(setter_fn);
        decls.push_back(make_node(SourceSpan::merge(s, setter_end), std::move(setter_ld)));
    }

    return decls;
}

NodePtr Parser::parse_associated_type_decl()
{
    SourceSpan s = cur_span();
    expect(TokenKind::Associated);
    std::string name = expect(TokenKind::Identifier).string_val;
    expect(TokenKind::Eq);
    auto type = parse_type();
    return make_node(SourceSpan::merge(s, type->span),
                     AssociatedTypeDecl{std::move(name), std::move(type)});
}

NodePtr Parser::parse_extend_decl()
{
    SourceSpan s = cur_span();
    expect(TokenKind::Extend);

    NodePtr type_params;
    if (check(TokenKind::Lt))
    {
        type_params = parse_generic_params();
    }

    auto target_type = parse_type();
    NodePtr constraint;
    // optional where / constraint after type
    if (match(TokenKind::Where))
    {
        constraint = parse_expr();
    }

    expect(TokenKind::LBrace);
    NodeList members;
    while (!check(TokenKind::RBrace) && !_at_eof)
    {
        NodePtr m;
        if (check(TokenKind::Associated))
        {
            m = parse_associated_type_decl();
        }
        else if (check(TokenKind::Identifier) &&
                 (_lexer.peek().kind == TokenKind::LParen || _lexer.peek().kind == TokenKind::Lt))
        {
            m = parse_method_decl();
        }
        else if (check(TokenKind::Identifier) && _lexer.peek().kind == TokenKind::LBrace)
        {
            auto property_decls = parse_property_decls(target_type.get());
            for (auto& property_decl : property_decls)
            {
                if (property_decl) members.push_back(std::move(property_decl));
            }
        }
        else
        {
            m = parse_decl();
        }
        if (m)
        {
            members.push_back(std::move(m));
        }
        while (match(TokenKind::Semicolon))
        {
        }
    }
    expect(TokenKind::RBrace);
    return make_node(s, ExtendDecl{std::move(type_params), std::move(target_type),
                                   std::move(constraint), std::move(members)});
}

NodePtr Parser::parse_module_decl()
{
    SourceSpan s = cur_span();
    expect(TokenKind::Module);
    std::string path;
    path += expect(TokenKind::Identifier).string_val;
    while (match(TokenKind::Dot))
    {
        path += '.';
        path += expect(TokenKind::Identifier).string_val;
    }
    return make_node(s, ModuleDecl{std::move(path)});
}

NodePtr Parser::parse_import_decl()
{
    SourceSpan s = cur_span();
    expect(TokenKind::Import);

    ImportDecl imp;
    // Parse path (possibly A.B.C)
    imp.path = expect(TokenKind::Identifier).string_val;
    while (check(TokenKind::Dot) || check(TokenKind::PathSep))
    {
        consume();
        if (check(TokenKind::Star))
        {
            consume();
            imp.is_wildcard = true;
            break;
        }
        std::string seg = expect(TokenKind::Identifier).string_val;
        imp.path += '.';
        imp.path += seg;
    }

    // `import A.B.symbol` — last segment may be a symbol
    // We store the full path; semantic analysis splits it.

    // `as Alias`
    if (match(TokenKind::As))
    {
        imp.alias = expect(TokenKind::Identifier).string_val;
    }

    return make_node(s, std::move(imp));
}

// ── Top-level dispatcher ──────────────────────────────────────────────────────
NodePtr Parser::parse_decl()
{
    SourceSpan s = cur_span();

    // Skip leading semicolons
    while (match(TokenKind::Semicolon))
    {
    }
    if (_at_eof || check(TokenKind::RBrace)) return nullptr;

    if (check(TokenKind::Hash)) return parse_dsl_block(DslBlockContext::Declaration);

    // Decorators: @name(args) decl
    if (check(TokenKind::At))
    {
        consume();
        std::string dec_name = parse_qualified_identifier();
        std::vector<NodePtr> dec_args;
        if (match(TokenKind::LParen))
        {
            while (!check(TokenKind::RParen) && !_at_eof)
            {
                dec_args.push_back(parse_expr());
                if (!match(TokenKind::Comma)) break;
            }
            expect(TokenKind::RParen);
        }
        auto inner = parse_decl();
        SourceSpan end = inner ? inner->span : s;
        return make_node(SourceSpan::merge(s, end),
                         Decorated{std::move(dec_name), std::move(dec_args), std::move(inner)});
    }

    LetModifier mod;

    // Visibility modifiers
    if (check(TokenKind::Export))
    {
        mod.is_export = true;
        consume();
    }
    if (check(TokenKind::Internal))
    {
        if (mod.is_export)
        {
            _diag.error(cur_span(),
                        "declaration visibility cannot be both 'export' and 'internal'");
        }
        mod.is_internal = true;
        consume();
    }

    // static / intrinsic modifiers
    if (check(TokenKind::Static))
    {
        mod.is_static = true;
        consume();
    }
    if (check(TokenKind::Intrinsic))
    {
        mod.is_intrinsic = true;
        consume();
    }

    if (check(TokenKind::Macro)) return parse_macro_decl(mod);
    if (check(TokenKind::Use)) return parse_use_decl(mod);
    if (check(TokenKind::Emit)) return parse_emit_decl();
    if (check(TokenKind::Let)) return parse_let_decl(mod);
    if (check(TokenKind::Trait)) return parse_trait_decl();
    if (check(TokenKind::Extend)) return parse_extend_decl();
    if (check(TokenKind::Module)) return parse_module_decl();
    if (check(TokenKind::Import)) return parse_import_decl();

    // Otherwise: expression statement
    auto expr = parse_expr();
    return expr;
}

std::string Parser::parse_qualified_identifier()
{
    std::string name = expect(TokenKind::Identifier).string_val;
    while (check(TokenKind::Dot) || check(TokenKind::PathSep))
    {
        consume();
        name += '.';
        name += expect(TokenKind::Identifier).string_val;
    }
    return name;
}

std::string Parser::parse_member_name()
{
    if (check(TokenKind::Identifier) || check(TokenKind::Self))
    {
        auto token = consume();
        return token.string_val.empty() ? "self" : token.string_val;
    }
    if (token_kind_has(cur().kind, TKA_Keyword))
    {
        auto token = consume();
        return std::string{token_kind_name(token.kind)};
    }
    _diag.error(cur_span(), "expected member name");
    consume();
    return {};
}

// ── Pattern parser ────────────────────────────────────────────────────────────
NodePtr Parser::parse_pattern()
{
    RecursionGuard recursion{_context->recursion_depth, _limits->parser_recursion};
    if (!recursion)
    {
        if (!_context->recursion_limit_reported)
        {
            _context->recursion_limit_reported = true;
            _diag.error(cur_span(), "parser recursion limit exceeded");
        }
        return nullptr;
    }
    try
    {
        SourceSpan s = cur_span();
        NodePtr pat;

        // Wildcard: _
        if (check(TokenKind::Underscore))
        {
            consume();
            pat = make_node(s, WildcardPat{});
        }
        else if (check(TokenKind::Hash))
        {
            pat = parse_dsl_block(DslBlockContext::Pattern);
        }
        // Value pattern: =expr
        else if (check(TokenKind::Eq))
        {
            consume();
            auto expr = parse_expr(51); // above comparison so we don't grab too much
            pat = make_node(SourceSpan::merge(s, expr->span), ValuePat{std::move(expr)});
        }
        // Non-strict type pattern: :T
        else if (check(TokenKind::Colon))
        {
            consume();
            auto type_expr = parse_type();
            return make_node(SourceSpan::merge(s, type_expr->span),
                             TypePat{nullptr, std::move(type_expr), false, {}});
        }
        // Named tuple pattern: (.x, .y)
        else if (check(TokenKind::LParen) && _lexer.peek().kind == TokenKind::Dot)
        {
            consume(); // '('
            NamedTuplePat tuple_pat;
            while (!check(TokenKind::RParen) && !_at_eof)
            {
                expect(TokenKind::Dot);
                std::string fname = expect(TokenKind::Identifier).string_val;
                NodePtr vpat;
                SourceSpan field_span = cur_span();
                if (match(TokenKind::Eq))
                {
                    vpat = parse_pattern();
                }
                else if (match(TokenKind::Colon))
                {
                    auto type_expr = parse_type();
                    auto bind = make_node(field_span, BindPat{fname});
                    vpat = make_node(SourceSpan::merge(field_span, type_expr->span),
                                     TypePat{std::move(bind), std::move(type_expr), false, {}});
                }
                else if (match(TokenKind::Percent))
                {
                    auto nested = parse_pattern();
                    auto bind = make_node(field_span, BindPat{fname});
                    vpat = make_node(SourceSpan::merge(field_span, nested->span),
                                     NestedPat{std::move(bind), std::move(nested)});
                }
                tuple_pat.fields.push_back({std::move(fname), std::move(vpat)});
                if (!match(TokenKind::Comma))
                {
                    break;
                }
            }
            expect(TokenKind::RParen);
            pat = make_node(s, std::move(tuple_pat));
        }
        // List pattern: (a, *rest, b)
        else if (check(TokenKind::LParen))
        {
            consume();
            ListPat list_pat;
            bool saw_pack = false;
            while (!check(TokenKind::RParen) && !_at_eof)
            {
                bool is_pack = match(TokenKind::Star);
                if (is_pack)
                {
                    if (saw_pack)
                    {
                        _diag.error(cur_span(), "list pattern may contain at most one pack");
                    }
                    saw_pack = true;
                }
                auto elem_pat = parse_pattern();
                list_pat.elements.push_back({std::move(elem_pat), is_pack});
                if (!match(TokenKind::Comma))
                {
                    break;
                }
            }
            expect(TokenKind::RParen);
            pat = make_node(s, std::move(list_pat));
        }
        // Strict type pattern: TypeName binding  or  binding pattern
        else if (check(TokenKind::Identifier))
        {
            std::string first_name = consume().string_val;
            bool looks_like_type =
                !first_name.empty() && std::isupper(static_cast<unsigned char>(first_name[0]));
            if (looks_like_type && check(TokenKind::LParen))
            {
                auto case_expr = make_node(s, Ident{first_name});
                auto case_pat = make_node(s, ValuePat{std::move(case_expr)});
                auto payload_pat = parse_pattern();
                pat = make_node(SourceSpan::merge(s, payload_pat->span),
                                NestedPat{std::move(case_pat), std::move(payload_pat)});
            }
            else if (looks_like_type && check(TokenKind::Identifier))
            {
                std::string binding = consume().string_val;
                auto type_expr = make_node(s, NamedTypeExpr{first_name, {}});
                pat =
                    make_node(s, TypePat{nullptr, std::move(type_expr), true, std::move(binding)});
            }
            else if (looks_like_type)
            {
                auto case_expr = make_node(s, Ident{first_name});
                pat = make_node(s, ValuePat{std::move(case_expr)});
            }
            else
            {
                pat = make_node(s, BindPat{std::move(first_name)});
            }
        }
        // Literal pattern → ValuePat with the literal
        else
        {
            auto lit = parse_primary();
            pat = make_node(SourceSpan::merge(s, lit->span), ValuePat{std::move(lit)});
        }

        while (true)
        {
            if (match(TokenKind::Colon))
            {
                auto type_expr = parse_type();
                pat = make_node(SourceSpan::merge(pat->span, type_expr->span),
                                TypePat{std::move(pat), std::move(type_expr), false, {}});
                continue;
            }
            if (match(TokenKind::Percent))
            {
                auto nested = parse_pattern();
                pat = make_node(SourceSpan::merge(pat->span, nested->span),
                                NestedPat{std::move(pat), std::move(nested)});
                continue;
            }
            break;
        }
        return pat;
    }
    catch (const AstLimitExceeded&)
    {
        if (_context->recursion_depth == 1)
        {
            return nullptr;
        }
        throw;
    }
}

// ── Type parser ───────────────────────────────────────────────────────────────
bool Parser::is_type_start() const noexcept
{
    return is_type_start_tok(_cur);
}

NodePtr Parser::parse_type_primary()
{
    SourceSpan s = cur_span();

    if (check(TokenKind::Underscore))
    {
        consume();
        return make_node(s, InferTypeExpr{});
    }
    if (check(TokenKind::Hash))
    {
        return parse_dsl_block(DslBlockContext::Type);
    }
    if (check(TokenKind::Mut))
    {
        consume();
        auto inner = parse_type_primary();
        return make_node(SourceSpan::merge(s, inner->span), MutTypeExpr{std::move(inner)});
    }
    if (check(TokenKind::Ref))
    {
        consume();
        auto inner = parse_type_primary();
        return make_node(SourceSpan::merge(s, inner->span), RefTypeExpr{std::move(inner)});
    }
    if (check(TokenKind::Owned))
    {
        consume();
        auto inner = parse_type_primary();
        return make_node(SourceSpan::merge(s, inner->span), OwnedTypeExpr{std::move(inner)});
    }
    if (check(TokenKind::Shared))
    {
        consume();
        auto inner = parse_type_primary();
        return make_node(SourceSpan::merge(s, inner->span), SharedTypeExpr{std::move(inner)});
    }
    if (check(TokenKind::Weak))
    {
        consume();
        auto inner = parse_type_primary();
        return make_node(SourceSpan::merge(s, inner->span), WeakTypeExpr{std::move(inner)});
    }
    if (check(TokenKind::Async))
    {
        consume();
        auto inner = parse_type_primary();
        inner = parse_type_postfix(std::move(inner));
        return make_node(SourceSpan::merge(s, inner->span), AsyncTypeExpr{std::move(inner)});
    }
    if (check(TokenKind::Any))
    {
        consume();
        // any Trait  (predicate type) — trait may be a combinator like (A & B)
        auto trait = parse_type_primary();
        trait = parse_type_postfix(std::move(trait));
        return make_node(SourceSpan::merge(s, trait->span), AnyTypeExpr{std::move(trait)});
    }
    if (check(TokenKind::Some))
    {
        consume();
        // some Trait  (dynamic dispatch) — trait may be a combinator
        auto trait = parse_type_primary();
        trait = parse_type_postfix(std::move(trait));
        return make_node(SourceSpan::merge(s, trait->span), SomeTypeExpr{std::move(trait)});
    }
    if (check(TokenKind::Star))
    {
        consume();
        auto inner = parse_type_primary();
        return make_node(SourceSpan::merge(s, inner->span), PackTypeExpr{std::move(inner)});
    }
    if (check(TokenKind::Tilde))
    {
        consume();
        auto inner = parse_type_primary();
        return make_node(SourceSpan::merge(s, inner->span), TraitNotExpr{std::move(inner)});
    }
    // Dictionary type: [K V]
    if (check(TokenKind::LBracket))
    {
        consume();
        auto key = parse_type();
        auto val = parse_type();
        expect(TokenKind::RBracket);
        return make_node(s, DictTypeExpr{std::move(key), std::move(val)});
    }
    // Function type: (T, U) -> R   — or parenthesized grouping: (A & B)
    if (check(TokenKind::LParen))
    {
        consume();
        std::vector<NodePtr> param_types;
        std::vector<StructField> named_fields;
        bool any_named = false;
        while (!check(TokenKind::RParen) && !_at_eof)
        {
            if (match(TokenKind::Dot))
            {
                StructField field;
                field.name = parse_member_name();
                field.type_annot = parse_type();
                named_fields.push_back(std::move(field));
                any_named = true;
            }
            else
            {
                param_types.push_back(parse_type());
            }
            if (!match(TokenKind::Comma))
            {
                break;
            }
        }
        expect(TokenKind::RParen);
        if (check(TokenKind::Arrow))
        {
            consume();
            if (any_named)
            {
                param_types.reserve(param_types.size() + named_fields.size());
                for (auto& field : named_fields)
                {
                    param_types.push_back(std::move(field.type_annot));
                }
            }
            auto ret = parse_type();
            return make_node(s, FuncTypeExpr{std::move(param_types), std::move(ret)});
        }
        if (any_named)
        {
            return make_node(s, NamedTupleTypeExpr{std::move(named_fields)});
        }
        // Empty parens with no arrow: the unit type `()` (e.g. `-> ()`).
        if (param_types.empty())
        {
            return make_node(s, NamedTypeExpr{"()", {}});
        }
        // No arrow: a single parenthesized type is a grouping, e.g. the trait
        // combinator `any (Comparable & Hashable)` (Docs/LANGUAGE_TYPE.md §5.2/§6.1).
        if (param_types.size() == 1 && !any_named)
        {
            return std::move(param_types[0]);
        }
        return make_node(s, PositionalTypeExpr{std::move(param_types)});
    }
    // Named type: Ident (possibly generic Ident(T))
    if (check(TokenKind::Identifier))
    {
        std::string name = consume().string_val;
        // Dotted type path: `Q.ElementType`, `module.Type` (associated types §8.5).
        while (check(TokenKind::Dot) && _lexer.peek().kind == TokenKind::Identifier)
        {
            consume(); // '.'
            name += '.';
            name += consume().string_val;
        }
        // Generic args are only parsed in type-expression context: Type<T, U>.
        std::vector<NodePtr> args;
        if (check(TokenKind::Lt))
        {
            consume();
            while (!check(TokenKind::Gt) && !_at_eof)
            {
                args.push_back(parse_type());
                if (!match(TokenKind::Comma))
                {
                    break;
                }
            }
            expect(TokenKind::Gt);
        }
        return make_node(s, NamedTypeExpr{std::move(name), std::move(args)});
    }

    _diag.error(s, "expected type expression");
    consume();
    return make_node(s, InferTypeExpr{});
}

NodePtr Parser::parse_type_postfix(NodePtr t)
{
    while (true)
    {
        SourceSpan s = t->span;
        // T?  — optional
        if (check(TokenKind::Question))
        {
            consume(); // consume '?'
            if (is_type_start_tok(_cur))
            {
                // T?E — but we already consumed '?' — parse E
                auto err_type = parse_type_primary();
                t = make_node(SourceSpan::merge(s, err_type->span),
                              ThrowTypeExpr{std::move(t), std::move(err_type)});
            }
            else
            {
                t = make_node(s, OptTypeExpr{std::move(t)});
            }
            continue;
        }
        // T | U — union
        if (check(TokenKind::Pipe))
        {
            consume();
            auto right = parse_type_primary();
            right = parse_type_postfix(std::move(right));
            t = make_node(SourceSpan::merge(s, right->span),
                          UnionTypeExpr{std::move(t), std::move(right)});
            continue;
        }
        // T & U — trait conjunction
        if (check(TokenKind::Amp))
        {
            consume();
            auto right = parse_type_primary();
            right = parse_type_postfix(std::move(right));
            t = make_node(SourceSpan::merge(s, right->span),
                          TraitAndExpr{std::move(t), std::move(right)});
            continue;
        }
        break;
    }
    return t;
}

NodePtr Parser::parse_type()
{
    RecursionGuard recursion{_context->recursion_depth, _limits->parser_recursion};
    if (!recursion)
    {
        if (!_context->recursion_limit_reported)
        {
            _context->recursion_limit_reported = true;
            _diag.error(cur_span(), "parser recursion limit exceeded");
        }
        return nullptr;
    }
    try
    {
        auto t = parse_type_primary();
        return parse_type_postfix(std::move(t));
    }
    catch (const AstLimitExceeded&)
    {
        if (_context->recursion_depth == 1)
        {
            return nullptr;
        }
        throw;
    }
}

// ── Program ───────────────────────────────────────────────────────────────────
NodePtr Parser::parse_program()
{
    try
    {
        SourceSpan s = cur_span();
        Block program;
        while (!_at_eof)
        {
            while (match(TokenKind::Semicolon))
            {
            }
            if (_at_eof) break;
            if (auto decl = parse_decl())
            {
                program.stmts.push_back(std::move(decl));
            }
            else
            {
                sync();
            }
            while (match(TokenKind::Semicolon))
            {
            }
        }
        return make_node(s, std::move(program));
    }
    catch (const AstLimitExceeded&)
    {
        return nullptr;
    }
}

} // namespace elysc
