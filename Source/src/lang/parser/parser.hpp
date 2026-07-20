#pragma once

#include "diag/diagnostic.hpp"
#include "lang/ast/node.hpp"
#include "lang/lexer/lexer.hpp"
#include "runtime/execution_limits.hpp"

#include <memory>
#include <vector>

namespace elysc
{

/// Recursive-descent + Pratt parser.
///
/// Converts a `Lexer` token stream into an AST.  The top-level entry is
/// `parse_program()` which returns a `Block` node containing all top-level
/// declarations.  Errors are accumulated in the `DiagnosticEngine`; the
/// parser performs basic error recovery and continues when possible.
class Parser
{
  public:
    Parser(Lexer& lexer, DiagnosticEngine& diag,
           SharedExecutionLimits limits = default_execution_limits());

    /// Parse a complete program (all top-level declarations).
    [[nodiscard]] ast::NodePtr parse_program();

    /// Parse a single expression (useful for REPL / tests).
    [[nodiscard]] ast::NodePtr parse_expr(int min_bp = 0);

    /// Parse a type expression.
    [[nodiscard]] ast::NodePtr parse_type();

    /// Parse a pattern node.
    [[nodiscard]] ast::NodePtr parse_pattern();

  private:
    struct AstLimitExceeded
    {
    };
    struct ParseContext
    {
        explicit ParseContext(SharedExecutionLimits requested_limits)
            : limits(requested_limits ? std::move(requested_limits) : default_execution_limits())
        {
        }

        SharedExecutionLimits limits;
        std::size_t ast_nodes{0};
        std::size_t recursion_depth{0};
        bool ast_limit_reported{false};
        bool recursion_limit_reported{false};
    };

    Parser(Lexer& lexer, DiagnosticEngine& diag, std::shared_ptr<ParseContext> context);

    // ── Token management ─────────────────────────────────────────────────────
    const Token& cur() const noexcept;
    const Token& peek() noexcept; ///< one ahead
    Token consume();
    Token expect(TokenKind k); ///< consume + diag if not k
    bool check(TokenKind k) const noexcept;
    bool match(TokenKind k); ///< consume if matches, false otherwise
    void sync();             ///< error-recovery: skip to next ';' or '}'

    SourceSpan cur_span() const noexcept;

    // ── Declarations ─────────────────────────────────────────────────────────
    [[nodiscard]] ast::NodePtr parse_decl();

    [[nodiscard]] ast::NodePtr parse_let_decl(ast::LetModifier mod);
    [[nodiscard]] ast::NodePtr parse_macro_decl(ast::LetModifier mod);
    [[nodiscard]] ast::NodePtr parse_use_decl(ast::LetModifier mod);
    [[nodiscard]] ast::NodePtr parse_emit_decl();
    [[nodiscard]] ast::NodePtr parse_func_expr();
    [[nodiscard]] ast::NodePtr parse_struct_expr();
    [[nodiscard]] ast::NodePtr parse_enum_expr();
    [[nodiscard]] ast::NodePtr parse_trait_decl();
    [[nodiscard]] ast::NodePtr parse_associated_type_decl();
    [[nodiscard]] ast::NodePtr parse_method_decl();
    [[nodiscard]] ast::NodeList parse_property_decls(const ast::Node* target_type);
    [[nodiscard]] ast::NodePtr parse_extend_decl();
    [[nodiscard]] ast::NodePtr parse_module_decl();
    [[nodiscard]] ast::NodePtr parse_import_decl();

    // ── Blocks ────────────────────────────────────────────────────────────────
    [[nodiscard]] ast::NodePtr parse_block();         ///< '{' stmts '}'
    [[nodiscard]] ast::NodePtr parse_block_or_expr(); ///< block or single expression

    // ── Generic type params ───────────────────────────────────────────────────
    [[nodiscard]] ast::NodePtr parse_generic_params(); ///< '<' ... '>'
    [[nodiscard]] ast::NodePtr parse_where_clause();   ///< boolean constraint expr inside '<>'

    // ── Expressions (Pratt) ───────────────────────────────────────────────────
    [[nodiscard]] ast::NodePtr parse_prefix();
    [[nodiscard]] ast::NodePtr parse_infix(ast::NodePtr left, int min_bp);

    [[nodiscard]] ast::NodePtr parse_primary();
    [[nodiscard]] ast::NodePtr parse_call_or_access(ast::NodePtr callee,
                                                    bool allow_application = true);
    [[nodiscard]] ast::NodePtr parse_closure();
    [[nodiscard]] ast::NodePtr parse_case_closure_body();
    [[nodiscard]] ast::NodePtr parse_match_expr();
    [[nodiscard]] ast::NodePtr parse_if_expr();
    [[nodiscard]] ast::NodePtr parse_guard_expr();
    [[nodiscard]] ast::NodePtr parse_dict_lit();
    [[nodiscard]] ast::NodePtr parse_tuple_or_grouped();
    [[nodiscard]] ast::NodePtr parse_range_suffix(ast::NodePtr start, SourceSpan span);
    [[nodiscard]] ast::NodePtr parse_dsl_block(ast::DslBlockContext context);

    // ── Argument lists ────────────────────────────────────────────────────────
    [[nodiscard]] std::vector<ast::Arg> parse_arg_list();
    [[nodiscard]] std::vector<ast::Param> parse_param_list(bool& named_out);

    // ── Type expressions ──────────────────────────────────────────────────────
    [[nodiscard]] ast::NodePtr parse_type_primary();
    [[nodiscard]] ast::NodePtr parse_type_postfix(ast::NodePtr t);
    [[nodiscard]] ast::NodePtr parse_type_infix(ast::NodePtr t, int min_bp);

    // ── Patterns ─────────────────────────────────────────────────────────────
    [[nodiscard]] ast::CaseArm parse_case_arm();
    [[nodiscard]] ast::CatchArm parse_catch_arm();

    // ── Binding powers ───────────────────────────────────────────────────────
    struct InfixBP
    {
        int left{0};
        int right{0};
        bool valid{false};
    };
    [[nodiscard]] static InfixBP infix_bp(const Token& t) noexcept;
    [[nodiscard]] static int prefix_bp(const Token& t) noexcept;

    // ── Helpers ───────────────────────────────────────────────────────────────
    [[nodiscard]] bool is_type_start() const noexcept;
    [[nodiscard]] std::string parse_member_name();
    [[nodiscard]] std::string parse_qualified_identifier();
    [[nodiscard]] std::string dsl_token_text(const Token& token) const;
    template <typename T> [[nodiscard]] ast::NodePtr make_node(SourceSpan span, T data)
    {
        if (_context->ast_nodes >= _limits->ast_nodes)
        {
            if (!_context->ast_limit_reported)
            {
                _context->ast_limit_reported = true;
                _diag.error(span, "AST node limit exceeded");
            }
            throw AstLimitExceeded{};
        }
        ++_context->ast_nodes;
        return ast::make_node(span, std::move(data));
    }

    Lexer& _lexer;
    DiagnosticEngine& _diag;
    std::shared_ptr<ParseContext> _context;
    SharedExecutionLimits _limits;
    Token _cur;
    bool _at_eof{false};
    bool _suppress_trailing_closure{false};
};

} // namespace elysc
