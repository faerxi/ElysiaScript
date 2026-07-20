#pragma once

#include "lang/ast/node.hpp"

#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace elysc
{

class DiagnosticEngine;
class ModuleRegistry;

enum class MacroContext
{
    Expression,
    Declaration,
    Type,
    Pattern,
};

struct ParserDslMacro
{
    std::string name;
    MacroContext context{MacroContext::Expression};
    std::string capture;
    std::string grammar;
    std::string emit_input_template;
    std::string emit_steps;
    std::string emit_template;
    std::string emit_without_capture;
    std::string emit_fallback_template;
    std::vector<ast::NodePtr> definition_helpers;
    std::unordered_map<std::string, std::string> definition_helper_names;
};

struct DecoratorMacro
{
    std::string name;
    std::string emit_template;
};

struct FunctionDecoratorMacro
{
    std::string name;
    ast::NodePtr function;
    std::vector<ast::NodePtr> definition_helpers;
    std::unordered_map<std::string, std::string> definition_helper_names;
};

struct FunctionParserDslMacro
{
    std::string name;
    MacroContext context{MacroContext::Expression};
    ast::NodePtr function;
    std::vector<ast::NodePtr> definition_helpers;
    std::unordered_map<std::string, std::string> definition_helper_names;
};

class MacroRegistry
{
  public:
    void register_parser_dsl(ParserDslMacro macro);
    void register_decorator(DecoratorMacro macro);
    void register_function_decorator(FunctionDecoratorMacro macro);
    void register_function_parser_dsl(FunctionParserDslMacro macro);
    void merge_from(const MacroRegistry& source);

    [[nodiscard]] const ParserDslMacro* find_parser_dsl(std::string_view name) const;
    [[nodiscard]] const DecoratorMacro* find_decorator(std::string_view name) const;
    [[nodiscard]] const FunctionDecoratorMacro*
    find_function_decorator(std::string_view name) const;
    [[nodiscard]] const FunctionParserDslMacro*
    find_function_parser_dsl(std::string_view name) const;

  private:
    std::unordered_map<std::string, ParserDslMacro> _parser_dsls;
    std::unordered_map<std::string, DecoratorMacro> _decorators;
    std::unordered_map<std::string, FunctionDecoratorMacro> _function_decorators;
    std::unordered_map<std::string, FunctionParserDslMacro> _function_parser_dsls;
};

struct ExpandedProgram
{
    ast::NodePtr program;
    MacroRegistry exported_macros;
};

struct TokenCheckpoint
{
    std::size_t position{0};
};

class TokenStream
{
  public:
    explicit TokenStream(std::span<const ast::DslToken> tokens);

    [[nodiscard]] std::optional<ast::DslToken> peek() const;
    [[nodiscard]] std::optional<ast::DslToken> next();
    [[nodiscard]] std::optional<ast::DslToken> expect(TokenKind kind);
    [[nodiscard]] std::optional<ast::DslToken> match(TokenKind kind);
    [[nodiscard]] TokenCheckpoint checkpoint() const noexcept;
    void restore(TokenCheckpoint checkpoint) noexcept;

    [[nodiscard]] bool match_text(std::string_view text);
    [[nodiscard]] bool at_end() const noexcept;
    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] std::size_t position() const noexcept;
    void set_position(std::size_t position) noexcept;
    [[nodiscard]] std::span<const ast::DslToken> tokens_from(std::size_t start,
                                                             std::size_t end) const noexcept;
    [[nodiscard]] std::optional<std::size_t> find_text(std::string_view text,
                                                       std::size_t start) const;

  private:
    std::span<const ast::DslToken> _tokens;
    std::size_t _position{0};
};

[[nodiscard]] MacroRegistry load_standard_macro_registry(DiagnosticEngine& diag);

[[nodiscard]] bool is_expr_node(const ast::Node& node) noexcept;
[[nodiscard]] bool is_decl_node(const ast::Node& node) noexcept;
[[nodiscard]] bool is_type_node(const ast::Node& node) noexcept;
[[nodiscard]] bool is_pattern_node(const ast::Node& node) noexcept;
[[nodiscard]] bool is_node_valid_for_context(const ast::Node& node, MacroContext context) noexcept;

[[nodiscard]] inline bool isExprNode(const ast::Node& node) noexcept
{
    return is_expr_node(node);
}
[[nodiscard]] inline bool isDeclNode(const ast::Node& node) noexcept
{
    return is_decl_node(node);
}
[[nodiscard]] inline bool isTypeNode(const ast::Node& node) noexcept
{
    return is_type_node(node);
}
[[nodiscard]] inline bool isPatternNode(const ast::Node& node) noexcept
{
    return is_pattern_node(node);
}

/// Materialize a parsed `quote { ... }` into a cloned AST node for built-in macro expanders.
/// Splice requires the later static execution model and is diagnosed for now.
[[nodiscard]] ast::NodePtr materialize_quote_ast(const ast::QuoteExpr& quote,
                                                 DiagnosticEngine& diag,
                                                 MacroContext context = MacroContext::Expression);

/// Expand DSL blocks and decorators using the supplied macro registry.
/// Unknown or malformed macros are intentionally left in place so the existing
/// checker/evaluator safety diagnostics still apply.
void expand_macros(ast::Node& node, DiagnosticEngine& diag, const MacroRegistry& registry);

/// Expand built-in parser DSL blocks into ordinary AST nodes.
/// Unknown or malformed DSL blocks are intentionally left in place so the
/// existing checker/evaluator safety diagnostics still apply.
void expand_standard_dsl_blocks(ast::Node& node, DiagnosticEngine& diag);

/// Expand standard macros plus user-defined static macro declarations in the current program.
/// Source macro definitions are collected before expansion and removed from top-level execution.
void expand_program_macros(ast::Node& node, DiagnosticEngine& diag,
                           ModuleRegistry* module_registry = nullptr);

[[nodiscard]] ExpandedProgram expand_program_macros_once(ast::NodePtr program,
                                                         DiagnosticEngine& diag,
                                                         const MacroRegistry& imported,
                                                         std::string_view module_path);

} // namespace elysc