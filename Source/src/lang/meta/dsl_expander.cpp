#include "dsl_expander.hpp"

#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "lang/ast/printer.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/meta/standard_macros_source.hpp"
#include "lang/module/module_registry.hpp"
#include "lang/parser/parser.hpp"

#include <algorithm>
#include <cctype>
#include <deque>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace elysc
{
namespace
{

using namespace ast;

struct Capture
{
    std::string text;
    bool present{false};
};

using Captures = std::unordered_map<std::string, Capture>;
using StaticAstBindings = std::unordered_map<std::string, ast::NodePtr*>;
using UseExpressionAliases = std::unordered_map<std::string, const ast::UseDecl*>;

template <typename Visitor> void visit_child_nodes(Node& node, Visitor&& visit);

std::vector<NodePtr> clone_node_vector(const std::vector<NodePtr>& nodes)
{
    std::vector<NodePtr> out;
    out.reserve(nodes.size());
    for (const auto& node : nodes)
    {
        out.push_back(ast::clone_node(node));
    }
    return out;
}

std::vector<Param> clone_use_params(const std::vector<Param>& params)
{
    std::vector<Param> out;
    out.reserve(params.size());
    for (const auto& param : params)
    {
        out.push_back(Param{param.name, ast::clone_node(param.type_annot),
                            ast::clone_node(param.default_val), param.is_ref});
    }
    return out;
}

void collect_use_expression_aliases(const Node& node, UseExpressionAliases& aliases)
{
    if (node.is<UseDecl>())
    {
        const auto& use = node.get<UseDecl>();
        if (use.is_expression) aliases[use.name] = &use;
        return;
    }
    visit_child_nodes(const_cast<Node&>(node),
                      [&](NodePtr& child)
                      {
                          if (child) collect_use_expression_aliases(*child, aliases);
                      });
}

void expand_use_expression_aliases(NodePtr& node, DiagnosticEngine& diag,
                                   const UseExpressionAliases& aliases)
{
    if (!node) return;
    visit_child_nodes(*node,
                      [&](NodePtr& child) { expand_use_expression_aliases(child, diag, aliases); });

    auto* call = node->get_if<CallExpr>();
    if (!call || !call->callee || !call->callee->is<Ident>()) return;

    const auto& callee_ident = call->callee->get<Ident>();
    if (callee_ident.escaped) return;
    auto found = aliases.find(callee_ident.name);
    if (found == aliases.end()) return;

    const auto& use = *found->second;
    if (call->args.size() != use.params.size())
    {
        diag.error(node->span, "use alias '" + use.name + "' expects " +
                                   std::to_string(use.params.size()) + " arguments, got " +
                                   std::to_string(call->args.size()));
        return;
    }

    for (std::size_t i = 0; i < use.params.size(); ++i)
    {
        if (!call->args[i].name.empty())
        {
            diag.error(node->span, "use alias '" + use.name + "' does not support named arguments");
            return;
        }
    }

    NodePtr func = make_node(use.replacement ? use.replacement->span : node->span,
                             FuncExpr{nullptr, clone_use_params(use.params), nullptr,
                                      ast::clone_node(use.replacement), false});
    node = make_node(node->span, CallExpr{std::move(func), std::move(call->args)});
}

void expand_use_expression_aliases(Node& node, DiagnosticEngine& diag)
{
    UseExpressionAliases aliases;
    collect_use_expression_aliases(node, aliases);
    if (aliases.empty()) return;

    if (auto* block = node.get_if<Block>())
    {
        for (auto& stmt : block->stmts) expand_use_expression_aliases(stmt, diag, aliases);
        block->stmts.erase(
            std::remove_if(
                block->stmts.begin(), block->stmts.end(), [](const NodePtr& stmt)
                { return stmt && stmt->is<UseDecl>() && stmt->get<UseDecl>().is_expression; }),
            block->stmts.end());
        return;
    }

    visit_child_nodes(node,
                      [&](NodePtr& child) { expand_use_expression_aliases(child, diag, aliases); });
}

struct GrammarTerm
{
    enum class Kind
    {
        Literal,
        Capture,
        Optional,
    };

    Kind kind{Kind::Literal};
    std::string value;
    std::string capture_kind;
    std::vector<GrammarTerm> terms;
};

struct ExpansionResult
{
    NodePtr node;
    std::vector<NodePtr> emitted_nodes;
    std::string error;
};

struct ExpansionState
{
    std::vector<std::string> stack;
};

NodePtr materialize_quote_body(NodePtr body, DiagnosticEngine& diag);
void apply_quote_hygiene(NodePtr& node);
NodePtr materialize_quote_ast_with_bindings(const QuoteExpr& quote, DiagnosticEngine& diag,
                                            MacroContext context,
                                            const StaticAstBindings* bindings);
void append_decl_nodes(NodePtr node, std::vector<NodePtr>& out);
void apply_definition_helpers_to_expansion(ExpansionResult& result,
                                           const std::vector<NodePtr>& helpers,
                                           MacroContext context);

constexpr std::size_t kMaxMacroExpansionDepth = 32;

std::string join_macro_stack(const std::vector<std::string>& stack, std::string_view next)
{
    std::string out;
    for (const auto& frame : stack)
    {
        if (!out.empty()) out += " -> ";
        out += frame;
    }
    if (!next.empty())
    {
        if (!out.empty()) out += " -> ";
        out += next;
    }
    return out;
}

std::uint64_t next_hygiene_scope_id()
{
    static std::uint64_t next = 0;
    return ++next;
}

std::string join_tokens(std::span<const DslToken> tokens)
{
    std::string out;
    for (std::size_t i = 0; i < tokens.size(); ++i)
    {
        if (i) out += ' ';
        out += tokens[i].text;
    }
    return out;
}

std::string escape_string_literal(std::string_view text)
{
    std::string out = "\"";
    for (char ch : text)
    {
        switch (ch)
        {
            case '\\':
                out += "\\\\";
                break;
            case '"':
                out += "\\\"";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                out += ch;
                break;
        }
    }
    out += '"';
    return out;
}

NodePtr parse_expr_source(std::string source)
{
    SourceManager sm{std::move(source), "<macro-expansion>"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto expr = parser.parse_expr();
    return diag.has_errors() ? nullptr : std::move(expr);
}

NodePtr parse_type_source(std::string source)
{
    SourceManager sm{std::move(source), "<macro-expansion>"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto type = parser.parse_type();
    return diag.has_errors() ? nullptr : std::move(type);
}

NodePtr parse_pattern_source(std::string source)
{
    SourceManager sm{std::move(source), "<macro-expansion>"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto pattern = parser.parse_pattern();
    return diag.has_errors() ? nullptr : std::move(pattern);
}

NodePtr parse_declaration_source(std::string source)
{
    SourceManager sm{std::move(source), "<macro-expansion>"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto program = parser.parse_program();
    if (diag.has_errors() || !program || !program->is<Block>()) return nullptr;
    auto& stmts = program->get<Block>().stmts;
    if (stmts.size() != 1) return nullptr;
    return std::move(stmts.front());
}

NodePtr parse_macro_source(std::string source, MacroContext context)
{
    switch (context)
    {
        case MacroContext::Expression:
            return parse_expr_source(std::move(source));
        case MacroContext::Declaration:
            return parse_declaration_source(std::move(source));
        case MacroContext::Type:
            return parse_type_source(std::move(source));
        case MacroContext::Pattern:
            return parse_pattern_source(std::move(source));
    }
    return nullptr;
}

const char* macro_context_name(MacroContext context) noexcept
{
    switch (context)
    {
        case MacroContext::Expression:
            return "expression";
        case MacroContext::Declaration:
            return "declaration";
        case MacroContext::Type:
            return "type";
        case MacroContext::Pattern:
            return "pattern";
    }
    return "unknown";
}

std::optional<std::string> plain_string(const NodePtr& node)
{
    if (!node || !node->is<StringLit>()) return std::nullopt;
    const auto& lit = node->get<StringLit>();
    if (lit.has_interp()) return std::nullopt;
    std::string out;
    for (const auto& segment : lit.segments)
    {
        for (std::size_t i = 0; i < segment.text.size(); ++i)
        {
            if (segment.text[i] == '\\' && i + 1 < segment.text.size() &&
                (segment.text[i + 1] == '{' || segment.text[i + 1] == '}'))
            {
                out += segment.text[++i];
                continue;
            }
            out += segment.text[i];
        }
    }
    return out;
}

MacroContext macro_context_from_string(std::string_view text)
{
    if (text == "declaration") return MacroContext::Declaration;
    if (text == "type") return MacroContext::Type;
    if (text == "pattern") return MacroContext::Pattern;
    return MacroContext::Expression;
}

MacroContext macro_context_from_dsl(ast::DslBlockContext context)
{
    switch (context)
    {
        case ast::DslBlockContext::Declaration:
            return MacroContext::Declaration;
        case ast::DslBlockContext::Type:
            return MacroContext::Type;
        case ast::DslBlockContext::Pattern:
            return MacroContext::Pattern;
        case ast::DslBlockContext::Expression:
            return MacroContext::Expression;
    }
    return MacroContext::Expression;
}

struct SourceMacroDefinition
{
    std::string_view name;
    const CallExpr* call{nullptr};
};

bool is_parser_dsl_constructor(std::string_view callee) noexcept
{
    return callee == "parseDsl" || callee == "parserDsl";
}

bool is_decorator_constructor(std::string_view callee) noexcept
{
    return callee == "decorator";
}

bool type_name_is(const NodePtr& node, std::string_view name) noexcept
{
    return node && node->is<NamedTypeExpr>() && node->get<NamedTypeExpr>().name == name;
}

MacroContext function_macro_context_from_return_type(const NodePtr& node) noexcept
{
    if (type_name_is(node, "DeclNode")) return MacroContext::Declaration;
    if (node && node->is<PackTypeExpr>() &&
        type_name_is(node->get<PackTypeExpr>().inner, "DeclNode"))
        return MacroContext::Declaration;
    if (type_name_is(node, "TypeNode")) return MacroContext::Type;
    if (type_name_is(node, "PatternNode")) return MacroContext::Pattern;
    return MacroContext::Expression;
}

bool is_function_decorator_macro(const FuncExpr& function) noexcept
{
    return !function.params.empty() && function.params[0].name == "decl" &&
           type_name_is(function.params[0].type_annot, "DeclNode");
}

bool is_function_parser_dsl_macro(const FuncExpr& function) noexcept
{
    return !function.params.empty() && function.params[0].name == "tokens" &&
           type_name_is(function.params[0].type_annot, "TokenStream");
}

void rewrite_helper_refs(Node& node, const std::unordered_map<std::string, std::string>& names)
{
    if (auto* ident = node.get_if<Ident>(); ident && !ident->escaped)
    {
        if (auto found = names.find(ident->name); found != names.end()) ident->name = found->second;
    }
    if (auto* let = node.get_if<LetDecl>(); let && !let->name.empty())
    {
        if (auto found = names.find(let->name); found != names.end()) let->name = found->second;
    }
    visit_child_nodes(node,
                      [&](NodePtr& child)
                      {
                          if (child) rewrite_helper_refs(*child, names);
                      });
}

void rewrite_helper_refs(NodePtr& node, const std::unordered_map<std::string, std::string>& names)
{
    if (node) rewrite_helper_refs(*node, names);
}

std::string sanitize_helper_prefix(std::string text)
{
    for (char& ch : text)
    {
        if (!std::isalnum(static_cast<unsigned char>(ch))) ch = '_';
    }
    return text;
}

struct DefinitionHelpers
{
    std::vector<NodePtr> declarations;
    std::unordered_map<std::string, std::string> names;
};

DefinitionHelpers collect_definition_helpers(const Node& program, std::string_view module_path)
{
    DefinitionHelpers helpers;
    if (!program.is<Block>()) return helpers;
    const auto prefix =
        "__elysia_defsite_" + sanitize_helper_prefix(std::string{module_path}) + "_";
    for (const auto& stmt : program.get<Block>().stmts)
    {
        if (!stmt || !stmt->is<LetDecl>()) continue;
        const auto& let = stmt->get<LetDecl>();
        if (let.name.empty() || let.modifier.is_export || let.modifier.is_macro ||
            let.modifier.is_intrinsic)
            continue;
        helpers.names.emplace(let.name, prefix + let.name);
        helpers.declarations.push_back(ast::clone_node(stmt));
    }
    for (auto& helper : helpers.declarations) rewrite_helper_refs(helper, helpers.names);
    return helpers;
}

std::optional<SourceMacroDefinition> source_macro_definition(const Node& node)
{
    if (node.is<MacroDecl>())
    {
        const auto& macro = node.get<MacroDecl>();
        if (macro.value && macro.value->is<FuncExpr>()) return std::nullopt;
        if (!macro.value || !macro.value->is<CallExpr>()) return std::nullopt;
        const auto& call = macro.value->get<CallExpr>();
        if (!call.callee || !call.callee->is<Ident>()) return std::nullopt;
        const auto& callee = call.callee->get<Ident>().name;
        if (!is_parser_dsl_constructor(callee) && !is_decorator_constructor(callee))
        {
            return std::nullopt;
        }
        return SourceMacroDefinition{macro.name, &call};
    }

    if (!node.is<LetDecl>()) return std::nullopt;

    const auto& let = node.get<LetDecl>();
    if (!let.modifier.is_static || !let.value || !let.value->is<CallExpr>()) return std::nullopt;

    const auto& call = let.value->get<CallExpr>();
    if (!call.callee || !call.callee->is<Ident>()) return std::nullopt;
    const auto& callee = call.callee->get<Ident>().name;
    if (!is_parser_dsl_constructor(callee) && !is_decorator_constructor(callee))
    {
        return std::nullopt;
    }
    return SourceMacroDefinition{let.name, &call};
}

void collect_source_macros(const Node& node, MacroRegistry& registry,
                           const DefinitionHelpers* definition_helpers = nullptr)
{
    if (node.is<Block>())
    {
        for (const auto& stmt : node.get<Block>().stmts)
        {
            if (stmt) collect_source_macros(*stmt, registry, definition_helpers);
        }
        return;
    }
    if (node.is<MacroDecl>())
    {
        const auto& macro_decl = node.get<MacroDecl>();
        if (macro_decl.value && macro_decl.value->is<FuncExpr>())
        {
            const auto& function = macro_decl.value->get<FuncExpr>();
            if (is_function_parser_dsl_macro(function))
            {
                FunctionParserDslMacro macro;
                macro.name = macro_decl.name;
                macro.context = function_macro_context_from_return_type(function.return_type);
                macro.function = ast::clone_node(macro_decl.value);
                if (definition_helpers)
                {
                    macro.definition_helpers = clone_node_vector(definition_helpers->declarations);
                    macro.definition_helper_names = definition_helpers->names;
                    rewrite_helper_refs(macro.function, macro.definition_helper_names);
                }
                registry.register_function_parser_dsl(std::move(macro));
            }
            else if (is_function_decorator_macro(function))
            {
                FunctionDecoratorMacro macro;
                macro.name = macro_decl.name;
                macro.function = ast::clone_node(macro_decl.value);
                if (definition_helpers)
                {
                    macro.definition_helpers = clone_node_vector(definition_helpers->declarations);
                    macro.definition_helper_names = definition_helpers->names;
                    rewrite_helper_refs(macro.function, macro.definition_helper_names);
                }
                registry.register_function_decorator(std::move(macro));
            }
            return;
        }
    }
    auto definition = source_macro_definition(node);
    if (!definition) return;

    const auto& call = *definition->call;
    const auto& callee = call.callee->get<Ident>().name;

    if (is_parser_dsl_constructor(callee))
    {
        ParserDslMacro macro;
        macro.name = std::string{definition->name};
        if (definition_helpers)
        {
            macro.definition_helpers = clone_node_vector(definition_helpers->declarations);
            macro.definition_helper_names = definition_helpers->names;
        }
        for (const auto& call_arg : call.args)
        {
            auto text = plain_string(call_arg.value);
            if (!text) continue;
            if (call_arg.name == "context") macro.context = macro_context_from_string(*text);
            else if (call_arg.name == "capture") macro.capture = *text;
            else if (call_arg.name == "grammar") macro.grammar = *text;
            else if (call_arg.name == "emitInput") macro.emit_input_template = *text;
            else if (call_arg.name == "emitSteps") macro.emit_steps = *text;
            else if (call_arg.name == "emit") macro.emit_template = *text;
            else if (call_arg.name == "emitWithout") macro.emit_without_capture = *text;
            else if (call_arg.name == "emitFallback") macro.emit_fallback_template = *text;
        }
        registry.register_parser_dsl(std::move(macro));
    }
    else if (is_decorator_constructor(callee))
    {
        DecoratorMacro macro;
        macro.name = std::string{definition->name};
        for (const auto& call_arg : call.args)
        {
            auto text = plain_string(call_arg.value);
            if (!text) continue;
            if (call_arg.name == "emit") macro.emit_template = *text;
        }
        registry.register_decorator(std::move(macro));
    }
}

bool is_source_macro_definition(const NodePtr& node)
{
    if (!node) return false;
    if (node->is<MacroDecl>() && node->get<MacroDecl>().value &&
        node->get<MacroDecl>().value->is<FuncExpr>())
    {
        return true;
    }
    return source_macro_definition(*node).has_value();
}

bool is_exported_source_macro_definition(const Node& node)
{
    if (node.is<MacroDecl>()) return node.get<MacroDecl>().modifier.is_export;
    if (!node.is<LetDecl>()) return false;
    const auto& let = node.get<LetDecl>();
    return let.modifier.is_export && let.modifier.is_static;
}

void collect_exported_source_macros(const Node& node, MacroRegistry& registry,
                                    const DefinitionHelpers* definition_helpers = nullptr)
{
    if (node.is<Block>())
    {
        for (const auto& stmt : node.get<Block>().stmts)
        {
            if (stmt) collect_exported_source_macros(*stmt, registry, definition_helpers);
        }
        return;
    }
    if (is_exported_source_macro_definition(node))
        collect_source_macros(node, registry, definition_helpers);
}

const MacroDecl* find_generated_macro_definition(const Node& node)
{
    if (node.is<MacroDecl>()) return &node.get<MacroDecl>();

    const MacroDecl* found = nullptr;
    visit_child_nodes(const_cast<Node&>(node),
                      [&](NodePtr& child)
                      {
                          if (!child || found) return;
                          found = find_generated_macro_definition(*child);
                      });
    return found;
}

void remove_top_level_source_macro_definitions(Node& node)
{
    if (!node.is<Block>()) return;
    auto& stmts = node.get<Block>().stmts;
    stmts.erase(std::remove_if(stmts.begin(), stmts.end(), is_source_macro_definition),
                stmts.end());
}

std::optional<std::string> declared_module_path_for_macros(const NodePtr& node)
{
    if (!node) return std::nullopt;
    if (node->is<ModuleDecl>()) return node->get<ModuleDecl>().path;
    if (!node->is<Block>()) return std::nullopt;
    for (const auto& stmt : node->get<Block>().stmts)
    {
        if (!stmt) continue;
        if (stmt->is<ModuleDecl>()) return stmt->get<ModuleDecl>().path;
        if (!stmt->is<ImportDecl>()) return std::nullopt;
    }
    return std::nullopt;
}

void collect_import_paths_for_macros(const Node& node, std::set<std::string>& paths)
{
    if (node.is<Block>())
    {
        for (const auto& stmt : node.get<Block>().stmts)
        {
            if (stmt) collect_import_paths_for_macros(*stmt, paths);
        }
        return;
    }
    if (!node.is<ImportDecl>()) return;

    const auto& import = node.get<ImportDecl>();
    paths.insert(import.path);
    if (!import.is_wildcard && import.symbol.empty())
    {
        auto dot = import.path.rfind('.');
        if (dot != std::string::npos && dot > 0) paths.insert(import.path.substr(0, dot));
    }
}

void collect_imported_source_macros(const Node& node, DiagnosticEngine& diag,
                                    ModuleRegistry& module_registry, MacroRegistry& registry)
{
    std::set<std::string> paths;
    collect_import_paths_for_macros(node, paths);
    for (const auto& path : paths)
    {
        for (const auto& file_path : module_registry.resolve_candidates(path))
        {
            std::string error;
            auto sm = SourceManager::from_file(file_path, &error);
            if (!error.empty()) continue;

            std::string package_error;
            (void)ModuleRegistry::package_info_for_file(file_path, &package_error);
            if (!package_error.empty())
            {
                diag.error(SourceSpan{}, package_error);
                return;
            }

            Lexer lexer{sm, diag};
            Parser parser{lexer, diag};
            auto program = parser.parse_program();
            if (diag.has_errors()) return;

            auto declared = declared_module_path_for_macros(program);
            if (!declared || *declared != path) continue;

            auto helpers = collect_definition_helpers(*program, path);
            collect_exported_source_macros(*program, registry, &helpers);
            break;
        }
    }
}

std::vector<std::string> lex_grammar(std::string_view grammar)
{
    std::vector<std::string> out;
    for (std::size_t i = 0; i < grammar.size();)
    {
        if (std::isspace(static_cast<unsigned char>(grammar[i])))
        {
            ++i;
            continue;
        }
        if (grammar[i] == '[' || grammar[i] == ']')
        {
            out.emplace_back(1, grammar[i++]);
            continue;
        }
        std::size_t start = i;
        while (i < grammar.size() && !std::isspace(static_cast<unsigned char>(grammar[i])) &&
               grammar[i] != '[' && grammar[i] != ']')
        {
            ++i;
        }
        out.emplace_back(grammar.substr(start, i - start));
    }
    return out;
}

std::vector<GrammarTerm> parse_terms(const std::vector<std::string>& words, std::size_t& index,
                                     bool stop_at_optional_close)
{
    std::vector<GrammarTerm> terms;
    while (index < words.size())
    {
        const auto& word = words[index++];
        if (word == "]" && stop_at_optional_close) break;
        if (word == "[")
        {
            GrammarTerm term;
            term.kind = GrammarTerm::Kind::Optional;
            term.terms = parse_terms(words, index, true);
            terms.push_back(std::move(term));
            continue;
        }

        GrammarTerm term;
        if (!word.empty() && word.front() == '$')
        {
            term.kind = GrammarTerm::Kind::Capture;
            auto spec = word.substr(1);
            auto colon = spec.find(':');
            term.value = colon == std::string::npos ? spec : spec.substr(0, colon);
            term.capture_kind = colon == std::string::npos ? "expr" : spec.substr(colon + 1);
        }
        else
        {
            term.kind = GrammarTerm::Kind::Literal;
            term.value = word;
        }
        terms.push_back(std::move(term));
    }
    return terms;
}

std::vector<GrammarTerm> parse_grammar(std::string_view grammar)
{
    auto words = lex_grammar(grammar);
    std::size_t index = 0;
    return parse_terms(words, index, false);
}

void collect_literal_candidates_after(const std::vector<GrammarTerm>& terms, std::size_t start,
                                      std::vector<std::string>& out)
{
    for (std::size_t i = start; i < terms.size(); ++i)
    {
        if (terms[i].kind == GrammarTerm::Kind::Literal)
        {
            out.push_back(terms[i].value);
        }
        else if (terms[i].kind == GrammarTerm::Kind::Optional)
        {
            collect_literal_candidates_after(terms[i].terms, 0, out);
        }
    }
}

std::optional<std::size_t> find_earliest_literal(const TokenStream& stream, std::size_t start,
                                                 const std::vector<std::string>& literals)
{
    std::optional<std::size_t> best;
    for (const auto& literal : literals)
    {
        auto found = stream.find_text(literal, start);
        if (found && (!best || *found < *best)) best = found;
    }
    return best;
}

bool match_terms(const std::vector<GrammarTerm>& terms, TokenStream& stream, Captures& captures,
                 const std::vector<std::string>& boundary_literals = {})
{
    for (std::size_t term_index = 0; term_index < terms.size(); ++term_index)
    {
        const auto& term = terms[term_index];
        if (term.kind == GrammarTerm::Kind::Literal)
        {
            if (!stream.match_text(term.value)) return false;
            continue;
        }
        if (term.kind == GrammarTerm::Kind::Optional)
        {
            auto checkpoint = stream.checkpoint();
            Captures optional_captures = captures;
            std::vector<std::string> optional_boundaries = boundary_literals;
            collect_literal_candidates_after(terms, term_index + 1, optional_boundaries);
            if (match_terms(term.terms, stream, optional_captures, optional_boundaries))
            {
                captures = std::move(optional_captures);
            }
            else
            {
                stream.restore(checkpoint);
            }
            continue;
        }

        if (stream.at_end()) return false;
        std::size_t capture_start = stream.position();
        std::size_t capture_end = capture_start + 1;
        if (term.capture_kind == "expr")
        {
            std::vector<std::string> literals = boundary_literals;
            collect_literal_candidates_after(terms, term_index + 1, literals);
            capture_end =
                find_earliest_literal(stream, capture_start, literals).value_or(stream.size());
        }
        if (capture_end <= capture_start) return false;
        if (term.capture_kind == "ident" && (capture_end != capture_start + 1 || !stream.peek() ||
                                             stream.peek()->kind != TokenKind::Identifier))
        {
            return false;
        }
        captures[term.value] =
            Capture{join_tokens(stream.tokens_from(capture_start, capture_end)), true};
        stream.set_position(capture_end);
    }
    return true;
}

std::optional<Captures> match_grammar(std::string_view grammar, std::span<const DslToken> tokens)
{
    Captures captures;
    std::vector<DslToken> grammar_tokens;
    grammar_tokens.reserve(tokens.size());
    for (const auto& token : tokens)
    {
        if (token.kind != TokenKind::Semicolon)
        {
            grammar_tokens.push_back(token);
        }
    }
    TokenStream stream{grammar_tokens};
    if (!match_terms(parse_grammar(grammar), stream, captures) || !stream.at_end())
    {
        return std::nullopt;
    }
    return captures;
}

std::string render_template(std::string_view templ, const Captures& captures)
{
    std::string out;
    for (std::size_t i = 0; i < templ.size();)
    {
        const bool raw_placeholder = i + 1 < templ.size() && templ[i] == '@' && templ[i + 1] == '{';
        const bool escaped_placeholder =
            i + 2 < templ.size() && templ[i] == '@' && templ[i + 1] == '\\' && templ[i + 2] == '{';
        if (raw_placeholder || escaped_placeholder)
        {
            const std::size_t spec_start = i + (escaped_placeholder ? 3 : 2);
            auto close =
                escaped_placeholder ? templ.find("\\}", spec_start) : templ.find('}', spec_start);
            if (close == std::string_view::npos)
            {
                out += templ.substr(i);
                break;
            }
            std::string spec{templ.substr(spec_start, close - spec_start)};
            auto colon = spec.find(':');
            std::string name = colon == std::string::npos ? spec : spec.substr(0, colon);
            std::string mode = colon == std::string::npos ? "raw" : spec.substr(colon + 1);
            auto found = captures.find(name);
            if (found != captures.end() && found->second.present)
            {
                out += mode == "string" ? escape_string_literal(found->second.text)
                                        : found->second.text;
            }
            i = close + (escaped_placeholder ? 2 : 1);
            continue;
        }
        out += templ[i++];
    }
    return out;
}

std::string trim(std::string_view text)
{
    std::size_t start = 0;
    while (start < text.size() && std::isspace(static_cast<unsigned char>(text[start]))) ++start;
    std::size_t end = text.size();
    while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    return std::string{text.substr(start, end - start)};
}

std::vector<std::pair<std::string, std::string>> parse_emit_steps(std::string_view source)
{
    std::vector<std::pair<std::string, std::string>> steps;
    for (std::size_t start = 0; start < source.size();)
    {
        auto end = source.find(';', start);
        std::string_view part = end == std::string_view::npos ? source.substr(start)
                                                              : source.substr(start, end - start);
        if (!part.empty())
        {
            auto eq = part.find('=');
            if (eq != std::string_view::npos)
            {
                steps.emplace_back(trim(part.substr(0, eq)), trim(part.substr(eq + 1)));
            }
        }
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return steps;
}

std::string render_macro_output(const ParserDslMacro& macro, Captures& captures)
{
    if (!macro.emit_input_template.empty())
    {
        captures["input"] = Capture{render_template(macro.emit_input_template, captures), true};
        for (const auto& [capture_name, step_template] : parse_emit_steps(macro.emit_steps))
        {
            auto found = captures.find(capture_name);
            if (found == captures.end() || !found->second.present) continue;
            captures["input"] = Capture{render_template(step_template, captures), true};
        }
    }

    std::string templ = macro.emit_template;
    if (!macro.emit_without_capture.empty())
    {
        auto capture = captures.find(macro.emit_without_capture);
        if ((capture == captures.end() || !capture->second.present) &&
            !macro.emit_fallback_template.empty())
        {
            templ = macro.emit_fallback_template;
        }
    }
    return render_template(templ, captures);
}

ExpansionResult expand_parser_dsl(const ParserDslMacro& macro, const DslBlock& block)
{
    if (macro.context != macro_context_from_dsl(block.context))
    {
        return {nullptr,
                {},
                "parser DSL '#" + macro.name + "' cannot expand in " +
                    dsl_block_context_name(block.context) + " context; expected " +
                    macro_context_name(macro.context) + " context"};
    }

    Captures captures;
    if (macro.capture == "all")
    {
        captures["tokens"] = Capture{join_tokens(block.tokens), true};
    }
    else if (!macro.grammar.empty())
    {
        auto matched = match_grammar(macro.grammar, block.tokens);
        if (!matched)
        {
            return {nullptr,
                    {},
                    "parser DSL '#" + macro.name + "' did not match grammar '" + macro.grammar +
                        "'"};
        }
        captures = std::move(*matched);
    }
    else
    {
        return {nullptr,
                {},
                "parser DSL '#" + macro.name +
                    "' must declare either capture \"all\" or a grammar"};
    }

    if (macro.emit_template.empty())
    {
        return {nullptr, {}, "parser DSL '#" + macro.name + "' has no emit template"};
    }
    auto rendered = render_macro_output(macro, captures);
    auto parsed = parse_macro_source(rendered, macro.context);
    if (!parsed)
    {
        return {nullptr,
                {},
                "parser DSL '#" + macro.name + "' emitted invalid " +
                    macro_context_name(macro.context) + " source '" + rendered + "'"};
    }
    if (parsed->is<QuoteExpr>())
    {
        DiagnosticEngine quote_diag;
        parsed = materialize_quote_ast(parsed->get<QuoteExpr>(), quote_diag, macro.context);
        if (quote_diag.has_errors())
        {
            return {nullptr, {}, quote_diag.diagnostics().front().message};
        }
        if (!parsed)
        {
            return {nullptr, {}, "parser DSL '#" + macro.name + "' emitted invalid quote output"};
        }
    }
    rewrite_helper_refs(parsed, macro.definition_helper_names);
    if (!is_node_valid_for_context(*parsed, macro.context))
    {
        return {nullptr,
                {},
                "parser DSL '#" + macro.name + "' emitted a node that is invalid for " +
                    macro_context_name(macro.context) + " context"};
    }
    ExpansionResult result{std::move(parsed), {}, {}};
    apply_definition_helpers_to_expansion(result, macro.definition_helpers, macro.context);
    return result;
}

ExpansionResult expand_decorator_macro(const DecoratorMacro& macro, Decorated& decorated)
{
    if (!decorated.decl)
    {
        return {nullptr, {}, "decorator '@" + macro.name + "' has no declaration to expand"};
    }

    if (macro.emit_template.empty())
    {
        return {make_node(decorated.decl->span,
                          ScopedAnnot{macro.name, clone_node_vector(decorated.args),
                                      std::move(decorated.decl)}),
                {},
                {}};
    }

    Captures captures;
    captures["decorator"] = Capture{macro.name, true};
    auto rendered = render_template(macro.emit_template, captures);
    auto parsed = parse_macro_source(rendered, MacroContext::Declaration);
    if (!parsed)
    {
        return {nullptr,
                {},
                "decorator '@" + macro.name + "' emitted invalid declaration source '" + rendered +
                    "'"};
    }
    if (parsed->is<QuoteExpr>())
    {
        DiagnosticEngine quote_diag;
        parsed =
            materialize_quote_ast(parsed->get<QuoteExpr>(), quote_diag, MacroContext::Declaration);
        if (quote_diag.has_errors())
        {
            return {nullptr, {}, quote_diag.diagnostics().front().message};
        }
        if (!parsed)
        {
            return {nullptr, {}, "decorator '@" + macro.name + "' emitted invalid quote output"};
        }
    }
    if (!is_decl_node(*parsed))
    {
        return {nullptr,
                {},
                "decorator '@" + macro.name +
                    "' emitted a node that is invalid for declaration context"};
    }
    return {std::move(parsed), {}, {}};
}

void mark_spliced_bindings_escaped(Node& node)
{
    if (auto* let = node.get_if<LetDecl>()) let->name_escaped = true;
    if (auto* ident = node.get_if<Ident>()) ident->escaped = true;
    visit_child_nodes(node,
                      [](NodePtr& child)
                      {
                          if (child) mark_spliced_bindings_escaped(*child);
                      });
}

bool materialize_quote_splices(NodePtr& node, const StaticAstBindings& bindings,
                               DiagnosticEngine& diag)
{
    if (!node) return false;
    if (node->is<SpliceExpr>())
    {
        const auto& splice = node->get<SpliceExpr>();
        if (!splice.node || !splice.node->is<Ident>())
        {
            diag.error(node->span, "splice currently expects a static AST identifier");
            return true;
        }
        auto found = bindings.find(splice.node->get<Ident>().name);
        if (found == bindings.end())
        {
            diag.error(node->span,
                       "unknown static AST binding '" + splice.node->get<Ident>().name + "'");
            return true;
        }
        node = ast::clone_node(*found->second);
        if (node) mark_spliced_bindings_escaped(*node);
        return false;
    }

    bool failed = false;
    visit_child_nodes(*node, [&](NodePtr& child)
                      { failed = materialize_quote_splices(child, bindings, diag) || failed; });
    return failed;
}

NodePtr materialize_quote_ast_with_bindings(const QuoteExpr& quote, DiagnosticEngine& diag,
                                            MacroContext context, const StaticAstBindings* bindings)
{
    auto materialized = ast::clone_node(quote.body);
    if (!materialized) return nullptr;
    if (bindings && materialize_quote_splices(materialized, *bindings, diag)) return nullptr;
    materialized = materialize_quote_body(std::move(materialized), diag);
    if (!materialized) return nullptr;
    apply_quote_hygiene(materialized);
    if (!is_node_valid_for_context(*materialized, context))
    {
        diag.error(materialized->span, "quote materialized a node that is invalid for " +
                                           std::string{macro_context_name(context)} + " context");
        return nullptr;
    }
    return materialized;
}

struct StaticMacroExecutor
{
    StaticAstBindings bindings;
    MacroContext context{MacroContext::Expression};
    DiagnosticEngine& diag;
    std::vector<NodePtr> emitted_nodes;

    StaticMacroExecutor(StaticAstBindings initial_bindings, MacroContext macro_context,
                        DiagnosticEngine& diagnostics)
        : bindings(std::move(initial_bindings)), context(macro_context), diag(diagnostics)
    {
    }

    NodePtr eval_ast(const Node& node)
    {
        if (node.is<Ident>())
        {
            auto found = bindings.find(node.get<Ident>().name);
            return found == bindings.end() ? nullptr : ast::clone_node(*found->second);
        }
        if (node.is<QuoteExpr>())
        {
            return materialize_quote_ast_with_bindings(node.get<QuoteExpr>(), diag, context,
                                                       &bindings);
        }
        return nullptr;
    }

    NodePtr eval_stmt(const Node& node)
    {
        if (node.is<LetDecl>())
        {
            const auto& let = node.get<LetDecl>();
            if (!let.name.empty() && let.value)
            {
                auto value = eval_ast(*let.value);
                if (value)
                {
                    owned_bindings.push_back(std::move(value));
                    bindings[let.name] = &owned_bindings.back();
                }
            }
            return nullptr;
        }
        if (node.is<EmitDecl>())
        {
            const auto& emit = node.get<EmitDecl>();
            if (!emit.node)
            {
                auto found = bindings.find("decl");
                if (found != bindings.end())
                    emitted_nodes.push_back(ast::clone_node(*found->second));
                return nullptr;
            }
            auto emitted = eval_ast(*emit.node);
            if (emitted) append_decl_nodes(std::move(emitted), emitted_nodes);
            else diag.error(node.span, "emit expected a static AST node");
            return nullptr;
        }
        return eval_ast(node);
    }

  private:
    std::deque<NodePtr> owned_bindings;
};

ExpansionResult execute_static_macro_body(const FuncExpr& fn, StaticAstBindings bindings,
                                          MacroContext context, std::string_view display_name)
{
    DiagnosticEngine macro_diag;
    StaticMacroExecutor executor{std::move(bindings), context, macro_diag};
    NodePtr result;
    if (fn.body && fn.body->is<Block>())
    {
        for (const auto& stmt : fn.body->get<Block>().stmts)
        {
            if (!stmt) continue;
            if (auto value = executor.eval_stmt(*stmt)) result = std::move(value);
            if (macro_diag.has_errors()) break;
        }
    }
    else if (fn.body)
    {
        result = executor.eval_ast(*fn.body);
    }

    if (macro_diag.has_errors()) return {nullptr, {}, macro_diag.diagnostics().front().message};
    if (!result && !executor.emitted_nodes.empty())
        result = ast::clone_node(executor.emitted_nodes.back());
    if (!result)
        return {nullptr,
                {},
                "macro '" + std::string{display_name} + "' did not return a static AST node"};
    return {std::move(result), std::move(executor.emitted_nodes), {}};
}

ExpansionResult expand_function_parser_dsl(const FunctionParserDslMacro& macro,
                                           const DslBlock& block)
{
    auto block_context = macro_context_from_dsl(block.context);
    if (macro.context != block_context)
    {
        return {nullptr,
                {},
                "parser DSL '#" + macro.name + "' cannot expand in " +
                    dsl_block_context_name(block.context) + " context; expected " +
                    macro_context_name(macro.context) + " context"};
    }
    if (!macro.function || !macro.function->is<FuncExpr>()) return {nullptr, {}, {}};
    auto result = execute_static_macro_body(macro.function->get<FuncExpr>(), {}, macro.context,
                                            "#" + macro.name);
    if (!result.error.empty()) return result;
    if (!result.node || !is_node_valid_for_context(*result.node, macro.context))
    {
        return {nullptr, {}, "parser DSL '#" + macro.name + "' returned invalid quote"};
    }
    apply_definition_helpers_to_expansion(result, macro.definition_helpers, macro.context);
    return result;
}

void append_decl_nodes(NodePtr node, std::vector<NodePtr>& out)
{
    if (!node) return;
    if (node->is<Block>())
    {
        auto& stmts = node->get<Block>().stmts;
        for (auto& stmt : stmts) out.push_back(std::move(stmt));
        return;
    }
    out.push_back(std::move(node));
}

void apply_definition_helpers_to_expansion(ExpansionResult& result,
                                           const std::vector<NodePtr>& helpers,
                                           MacroContext context)
{
    if (helpers.empty()) return;
    if (context == MacroContext::Expression && result.node)
    {
        NodeList stmts;
        auto cloned_helpers = clone_node_vector(helpers);
        for (auto& helper : cloned_helpers) stmts.push_back(std::move(helper));
        stmts.push_back(std::move(result.node));
        result.node =
            make_node(stmts.back() ? stmts.back()->span : SourceSpan{}, Block{std::move(stmts)});
        return;
    }
    auto cloned_helpers = clone_node_vector(helpers);
    cloned_helpers.insert(cloned_helpers.end(),
                          std::make_move_iterator(result.emitted_nodes.begin()),
                          std::make_move_iterator(result.emitted_nodes.end()));
    result.emitted_nodes = std::move(cloned_helpers);
}

ExpansionResult expand_function_decorator_macro(const FunctionDecoratorMacro& macro,
                                                Decorated& decorated)
{
    if (!decorated.decl)
    {
        return {nullptr, {}, "decorator '@" + macro.name + "' has no declaration to expand"};
    }
    if (!macro.function || !macro.function->is<FuncExpr>()) return {nullptr, {}, {}};
    const auto& fn = macro.function->get<FuncExpr>();
    if (!fn.body || !fn.body->is<Block>())
    {
        return {nullptr, {}, "macro '@" + macro.name + "' body must be a block"};
    }

    StaticAstBindings bindings;
    bindings["decl"] = &decorated.decl;
    if (!fn.params.empty() && !fn.params[0].name.empty())
        bindings[fn.params[0].name] = &decorated.decl;

    auto result = execute_static_macro_body(fn, std::move(bindings), MacroContext::Declaration,
                                            "@" + macro.name);
    if (!result.error.empty()) return result;

    if (result.node && !result.emitted_nodes.empty())
    {
        const auto& last_emitted = result.emitted_nodes.back();
        if (last_emitted && ast::dump(last_emitted) == ast::dump(result.node))
        {
            result.emitted_nodes.pop_back();
        }
    }

    if (!macro.definition_helpers.empty())
    {
        std::vector<NodePtr> helpers = clone_node_vector(macro.definition_helpers);
        helpers.insert(helpers.end(), std::make_move_iterator(result.emitted_nodes.begin()),
                       std::make_move_iterator(result.emitted_nodes.end()));
        result.emitted_nodes = std::move(helpers);
    }

    if (!result.node && !result.emitted_nodes.empty())
        result.node = std::move(result.emitted_nodes.back());
    if (!result.node)
        return {nullptr, {}, "macro '@" + macro.name + "' did not emit a declaration"};
    return result;
}

template <typename Visitor> void visit_child_nodes(Node& node, Visitor&& visit)
{
    auto visit_list = [&](NodeList& nodes)
    {
        for (auto& child : nodes) visit(child);
    };
    auto visit_node_vector = [&](std::vector<NodePtr>& nodes)
    {
        for (auto& child : nodes) visit(child);
    };
    auto visit_arg_vector = [&](std::vector<Arg>& args)
    {
        for (auto& child_arg : args) visit(child_arg.value);
    };
    auto visit_case_arms = [&](std::vector<CaseArm>& arms)
    {
        for (auto& arm : arms)
        {
            visit(arm.body);
            visit(arm.guard);
            visit(arm.result);
        }
    };

    if (auto* lit = node.get_if<StringLit>())
    {
        for (auto& segment : lit->segments) visit(segment.expr);
    }
    else if (auto* named = node.get_if<NamedTypeExpr>()) visit_node_vector(named->args);
    else if (auto* opt = node.get_if<OptTypeExpr>()) visit(opt->inner);
    else if (auto* throw_type = node.get_if<ThrowTypeExpr>())
    {
        visit(throw_type->value_type);
        visit(throw_type->error_type);
    }
    else if (auto* async_type = node.get_if<AsyncTypeExpr>()) visit(async_type->inner);
    else if (auto* mut_type = node.get_if<MutTypeExpr>()) visit(mut_type->inner);
    else if (auto* ref_type = node.get_if<RefTypeExpr>()) visit(ref_type->inner);
    else if (auto* pack_type = node.get_if<PackTypeExpr>()) visit(pack_type->inner);
    else if (auto* owned_type = node.get_if<OwnedTypeExpr>()) visit(owned_type->inner);
    else if (auto* shared_type = node.get_if<SharedTypeExpr>()) visit(shared_type->inner);
    else if (auto* weak_type = node.get_if<WeakTypeExpr>()) visit(weak_type->inner);
    else if (auto* union_type = node.get_if<UnionTypeExpr>())
    {
        visit(union_type->left);
        visit(union_type->right);
    }
    else if (auto* func_type = node.get_if<FuncTypeExpr>())
    {
        visit_node_vector(func_type->params);
        visit(func_type->ret);
    }
    else if (auto* dict_type = node.get_if<DictTypeExpr>())
    {
        visit(dict_type->key);
        visit(dict_type->val);
    }
    else if (auto* named_tuple = node.get_if<NamedTupleTypeExpr>())
    {
        for (auto& field : named_tuple->fields) visit(field.type_annot);
    }
    else if (auto* positional = node.get_if<PositionalTypeExpr>())
        visit_node_vector(positional->elements);
    else if (auto* trait_and = node.get_if<TraitAndExpr>())
    {
        visit(trait_and->left);
        visit(trait_and->right);
    }
    else if (auto* trait_not = node.get_if<TraitNotExpr>()) visit(trait_not->inner);
    else if (auto* any_type = node.get_if<AnyTypeExpr>()) visit(any_type->trait);
    else if (auto* some_type = node.get_if<SomeTypeExpr>()) visit(some_type->trait);
    else if (auto* generic = node.get_if<GenericTypeParams>())
    {
        for (auto& param : generic->params) visit(param.constraint);
        visit(generic->where_clause);
    }
    else if (auto* type_pat = node.get_if<TypePat>())
    {
        visit(type_pat->pattern);
        visit(type_pat->type_expr);
    }
    else if (auto* nested_pat = node.get_if<NestedPat>())
    {
        visit(nested_pat->base);
        visit(nested_pat->nested);
    }
    else if (auto* named_pat = node.get_if<NamedTuplePat>())
    {
        for (auto& field : named_pat->fields) visit(field.value_pat);
    }
    else if (auto* list_pat = node.get_if<ListPat>())
    {
        for (auto& elem : list_pat->elements) visit(elem.pat);
    }
    else if (auto* value_pat = node.get_if<ValuePat>()) visit(value_pat->expr);
    else if (auto* bin = node.get_if<BinExpr>())
    {
        visit(bin->left);
        visit(bin->right);
    }
    else if (auto* un = node.get_if<UnExpr>()) visit(un->operand);
    else if (auto* assign = node.get_if<AssignExpr>())
    {
        visit(assign->target);
        visit(assign->value);
    }
    else if (auto* block = node.get_if<Block>()) visit_list(block->stmts);
    else if (auto* if_expr = node.get_if<IfExpr>())
    {
        visit(if_expr->cond);
        visit(if_expr->then_);
        visit(if_expr->else_);
    }
    else if (auto* guard = node.get_if<GuardExpr>())
    {
        visit(guard->cond);
        visit(guard->else_);
    }
    else if (auto* guard_let = node.get_if<GuardLetExpr>())
    {
        visit(guard_let->type_annot);
        visit(guard_let->value);
        visit(guard_let->else_);
    }
    else if (auto* lazy = node.get_if<LazyExpr>()) visit(lazy->body);
    else if (auto* ret = node.get_if<ReturnExpr>()) visit(ret->value);
    else if (auto* throw_expr = node.get_if<ThrowExpr>())
    {
        visit(throw_expr->type_);
        visit(throw_expr->value);
    }
    else if (auto* let = node.get_if<LetDecl>())
    {
        visit(let->pattern);
        visit(let->type_annot);
        visit(let->value);
    }
    else if (auto* func = node.get_if<FuncExpr>())
    {
        visit(func->type_params);
        for (auto& param : func->params)
        {
            visit(param.type_annot);
            visit(param.default_val);
        }
        visit(func->return_type);
        visit(func->body);
    }
    else if (auto* struct_expr = node.get_if<StructExpr>())
    {
        visit(struct_expr->type_params);
        for (auto& field : struct_expr->fields) visit(field.type_annot);
    }
    else if (auto* closure_expr = node.get_if<ClosureExpr>()) visit(closure_expr->body);
    else if (auto* case_closure = node.get_if<CaseClosure>()) visit_case_arms(case_closure->arms);
    else if (auto* match = node.get_if<MatchExpr>())
    {
        visit(match->subject);
        visit_case_arms(match->arms);
    }
    else if (auto* call = node.get_if<CallExpr>())
    {
        visit(call->callee);
        visit_arg_vector(call->args);
    }
    else if (auto* field = node.get_if<FieldAccess>()) visit(field->object);
    else if (auto* pipe = node.get_if<PipeExpr>())
    {
        visit(pipe->left);
        visit(pipe->right);
    }
    else if (auto* null_coal = node.get_if<NullCoalExpr>())
    {
        visit(null_coal->opt);
        visit(null_coal->fallback);
    }
    else if (auto* is_expr = node.get_if<IsExpr>())
    {
        visit(is_expr->expr);
        visit(is_expr->type_expr);
    }
    else if (auto* try_expr = node.get_if<TryExpr>()) visit(try_expr->expr);
    else if (auto* catch_expr = node.get_if<CatchExpr>())
    {
        visit(catch_expr->expr);
        for (auto& arm : catch_expr->arms)
        {
            visit(arm.type_pat);
            visit(arm.body);
        }
    }
    else if (auto* await_expr = node.get_if<AwaitExpr>()) visit(await_expr->expr);
    else if (auto* pack = node.get_if<PackBroadcast>()) visit(pack->expr);
    else if (auto* range = node.get_if<RangeExpr>())
    {
        visit(range->start);
        visit(range->end);
    }
    else if (auto* tuple = node.get_if<TupleLit>())
    {
        for (auto& elem : tuple->elements) visit(elem.value);
    }
    else if (auto* dict = node.get_if<DictLit>())
    {
        for (auto& entry : dict->entries)
        {
            visit(entry.key);
            visit(entry.value);
        }
    }
    else if (auto* dynamic = node.get_if<ClosureArgDynamic>()) visit(dynamic->index_expr);
    else if (auto* decorated = node.get_if<Decorated>())
    {
        visit_node_vector(decorated->args);
        visit(decorated->decl);
    }
    else if (auto* macro = node.get_if<MacroDecl>()) visit(macro->value);
    else if (auto* use = node.get_if<UseDecl>()) visit(use->replacement);
    else if (auto* quote = node.get_if<QuoteExpr>()) visit(quote->body);
    else if (auto* splice = node.get_if<SpliceExpr>()) visit(splice->node);
    else if (auto* emit_expr = node.get_if<EmitExpr>()) visit(emit_expr->node);
    else if (auto* emit_decl = node.get_if<EmitDecl>()) visit(emit_decl->node);
    else if (auto* scoped = node.get_if<ScopedAnnot>())
    {
        visit_node_vector(scoped->args);
        visit(scoped->inner);
    }
    else if (auto* extend = node.get_if<ExtendDecl>())
    {
        visit(extend->type_params);
        visit(extend->target_type);
        visit(extend->constraint);
        visit_list(extend->members);
    }
    else if (auto* trait = node.get_if<TraitDecl>())
    {
        visit(trait->type_params);
        visit_list(trait->members);
    }
    else if (auto* associated = node.get_if<AssociatedTypeDecl>()) visit(associated->type);
    else if (auto* trait_alias = node.get_if<TraitAliasDecl>()) visit(trait_alias->type);
    else if (auto* exported = node.get_if<ExportDecl>()) visit(exported->inner);
}

void assign_generated_span(NodePtr& node, SourceSpan span);

void assign_generated_span(Node& node, SourceSpan span)
{
    node.span = span;
    visit_child_nodes(node, [&](NodePtr& child) { assign_generated_span(child, span); });
}

void assign_generated_span(NodePtr& node, SourceSpan span)
{
    if (node) assign_generated_span(*node, span);
}

void collect_quote_introduced_names(const Node& node,
                                    std::unordered_map<std::string, std::string>& names,
                                    std::uint64_t scope_id)
{
    if (node.is<LetDecl>())
    {
        const auto& let = node.get<LetDecl>();
        if (!let.name.empty() && !let.name_escaped && !names.contains(let.name))
        {
            names.emplace(let.name, "__elysia_h" + std::to_string(scope_id) + "_" + let.name);
        }
    }
    visit_child_nodes(const_cast<Node&>(node),
                      [&](NodePtr& child)
                      {
                          if (child) collect_quote_introduced_names(*child, names, scope_id);
                      });
}

void apply_quote_hygiene(Node& node, const std::unordered_map<std::string, std::string>& names)
{
    if (auto* ident = node.get_if<Ident>())
    {
        if (!ident->escaped)
        {
            if (auto found = names.find(ident->name); found != names.end())
                ident->name = found->second;
        }
        return;
    }
    if (auto* let = node.get_if<LetDecl>(); let && !let->name.empty())
    {
        if (auto found = names.find(let->name); found != names.end()) let->name = found->second;
    }
    visit_child_nodes(node,
                      [&](NodePtr& child)
                      {
                          if (child) apply_quote_hygiene(*child, names);
                      });
}

void apply_quote_hygiene(NodePtr& node)
{
    if (!node) return;
    std::unordered_map<std::string, std::string> names;
    collect_quote_introduced_names(*node, names, next_hygiene_scope_id());
    if (!names.empty()) apply_quote_hygiene(*node, names);
}

bool diagnose_unmaterialized_quote_operations(Node& node, DiagnosticEngine& diag)
{
    if (node.is<SpliceExpr>())
    {
        diag.error(node.span,
                   "splice requires static AST execution and is not available in Phase 4");
        return true;
    }
    if (node.is<EmitExpr>())
    {
        diag.error(node.span, "emit is only available from static macro execution context");
        return true;
    }

    bool found = false;
    visit_child_nodes(node,
                      [&](NodePtr& child)
                      {
                          if (child)
                              found =
                                  diagnose_unmaterialized_quote_operations(*child, diag) || found;
                      });
    return found;
}

NodePtr materialize_quote_body(NodePtr body, DiagnosticEngine& diag)
{
    if (!body) return nullptr;
    if (diagnose_unmaterialized_quote_operations(*body, diag)) return nullptr;
    if (body->is<Block>())
    {
        auto& stmts = body->get<Block>().stmts;
        if (stmts.size() == 1) return std::move(stmts.front());
    }
    return body;
}

void replace_with(Node& node, NodePtr replacement)
{
    if (!replacement) return;
    node = std::move(*replacement);
}

void expand_node(NodePtr& node, DiagnosticEngine& diag, const MacroRegistry& registry,
                 ExpansionState& state);

void expand_node(Node& node, DiagnosticEngine& diag, const MacroRegistry& registry,
                 ExpansionState& state);

void expand_generated_node(Node& node, NodePtr replacement, DiagnosticEngine& diag,
                           const MacroRegistry& registry, ExpansionState& state,
                           std::string_view frame)
{
    if (!replacement) return;
    if (const auto* generated_macro = find_generated_macro_definition(*replacement))
    {
        diag.error(node.span, "macro expansion generated macro declaration '" +
                                  generated_macro->name + "' while expanding " +
                                  std::string{frame} +
                                  "; generated macro definitions are not allowed");
        return;
    }
    replace_with(node, std::move(replacement));
    expand_node(node, diag, registry, state);
}

bool enter_macro_expansion(SourceSpan span, DiagnosticEngine& diag, ExpansionState& state,
                           std::string_view frame)
{
    if (state.stack.size() >= kMaxMacroExpansionDepth)
    {
        diag.error(span, "macro expansion exceeded maximum depth while expanding " +
                             std::string{frame} +
                             "; macro stack: " + join_macro_stack(state.stack, frame));
        return false;
    }
    state.stack.emplace_back(frame);
    return true;
}

void leave_macro_expansion(ExpansionState& state)
{
    if (!state.stack.empty()) state.stack.pop_back();
}

std::optional<ExpansionResult> expand_decorated_node(Node& node, Decorated& decorated,
                                                     DiagnosticEngine& diag,
                                                     const MacroRegistry& registry,
                                                     ExpansionState& state)
{
    if (const auto* macro = registry.find_decorator(decorated.decorator))
    {
        const std::string frame = "@" + macro->name;
        if (!enter_macro_expansion(node.span, diag, state, frame)) return std::nullopt;
        auto expanded = expand_decorator_macro(*macro, decorated);
        if (!expanded.error.empty())
        {
            diag.error(node.span, std::move(expanded.error));
            leave_macro_expansion(state);
            return std::nullopt;
        }
        assign_generated_span(expanded.node, node.span);
        for (auto& emitted : expanded.emitted_nodes) assign_generated_span(emitted, node.span);
        leave_macro_expansion(state);
        return expanded;
    }
    if (const auto* macro = registry.find_function_decorator(decorated.decorator))
    {
        const std::string frame = "@" + macro->name;
        if (!enter_macro_expansion(node.span, diag, state, frame)) return std::nullopt;
        auto expanded = expand_function_decorator_macro(*macro, decorated);
        if (!expanded.error.empty())
        {
            diag.error(node.span, std::move(expanded.error));
            leave_macro_expansion(state);
            return std::nullopt;
        }
        assign_generated_span(expanded.node, node.span);
        for (auto& emitted : expanded.emitted_nodes) assign_generated_span(emitted, node.span);
        leave_macro_expansion(state);
        return expanded;
    }
    return std::nullopt;
}

void expand_node(Node& node, DiagnosticEngine& diag, const MacroRegistry& registry)
{
    ExpansionState state;
    expand_node(node, diag, registry, state);
}

void expand_node(Node& node, DiagnosticEngine& diag, const MacroRegistry& registry,
                 ExpansionState& state)
{
    if (auto* block = node.get_if<Block>())
    {
        NodeList expanded_stmts;
        for (auto& stmt : block->stmts)
        {
            if (stmt && stmt->is<Decorated>())
            {
                auto& decorated = stmt->get<Decorated>();
                auto expanded = expand_decorated_node(*stmt, decorated, diag, registry, state);
                if (expanded)
                {
                    for (auto& emitted : expanded->emitted_nodes)
                    {
                        if (emitted) expand_node(emitted, diag, registry, state);
                        expanded_stmts.push_back(std::move(emitted));
                    }
                    if (expanded->node)
                    {
                        expand_node(expanded->node, diag, registry, state);
                        append_decl_nodes(std::move(expanded->node), expanded_stmts);
                    }
                    continue;
                }
            }
            if (stmt) expand_node(stmt, diag, registry, state);
            expanded_stmts.push_back(std::move(stmt));
        }
        block->stmts = std::move(expanded_stmts);
        return;
    }

    visit_child_nodes(node, [&](NodePtr& child) { expand_node(child, diag, registry, state); });

    if (auto* decorated = node.get_if<Decorated>())
    {
        auto expanded = expand_decorated_node(node, *decorated, diag, registry, state);
        if (expanded && expanded->node)
        {
            const std::string frame = "@" + decorated->decorator;
            expand_generated_node(node, std::move(expanded->node), diag, registry, state, frame);
        }
        return;
    }
    if (auto* dsl = node.get_if<DslBlock>())
    {
        if (const auto* macro = registry.find_parser_dsl(dsl->plugin))
        {
            const std::string frame = "#" + macro->name;
            if (!enter_macro_expansion(node.span, diag, state, frame)) return;
            auto expanded = expand_parser_dsl(*macro, *dsl);
            if (!expanded.error.empty())
            {
                diag.error(node.span, std::move(expanded.error));
                leave_macro_expansion(state);
                return;
            }
            assign_generated_span(expanded.node, node.span);
            expand_generated_node(node, std::move(expanded.node), diag, registry, state, frame);
            leave_macro_expansion(state);
        }
        else if (const auto* function_macro = registry.find_function_parser_dsl(dsl->plugin))
        {
            const std::string frame = "#" + function_macro->name;
            if (!enter_macro_expansion(node.span, diag, state, frame)) return;
            auto expanded = expand_function_parser_dsl(*function_macro, *dsl);
            if (!expanded.error.empty())
            {
                diag.error(node.span, std::move(expanded.error));
                leave_macro_expansion(state);
                return;
            }
            assign_generated_span(expanded.node, node.span);
            expand_generated_node(node, std::move(expanded.node), diag, registry, state, frame);
            leave_macro_expansion(state);
        }
    }
}

void expand_node(NodePtr& node, DiagnosticEngine& diag, const MacroRegistry& registry,
                 ExpansionState& state)
{
    if (node) expand_node(*node, diag, registry, state);
}

} // namespace

using namespace ast;

TokenStream::TokenStream(std::span<const ast::DslToken> tokens) : _tokens(tokens)
{
}

std::optional<ast::DslToken> TokenStream::peek() const
{
    if (at_end()) return std::nullopt;
    return _tokens[_position];
}

std::optional<ast::DslToken> TokenStream::next()
{
    if (at_end()) return std::nullopt;
    return _tokens[_position++];
}

std::optional<ast::DslToken> TokenStream::expect(TokenKind kind)
{
    if (auto token = peek(); token && token->kind == kind)
    {
        ++_position;
        return token;
    }
    return std::nullopt;
}

std::optional<ast::DslToken> TokenStream::match(TokenKind kind)
{
    return expect(kind);
}

TokenCheckpoint TokenStream::checkpoint() const noexcept
{
    return TokenCheckpoint{_position};
}

void TokenStream::restore(TokenCheckpoint checkpoint) noexcept
{
    _position = std::min(checkpoint.position, _tokens.size());
}

bool TokenStream::match_text(std::string_view text)
{
    if (at_end() || _tokens[_position].text != text) return false;
    ++_position;
    return true;
}

bool TokenStream::at_end() const noexcept
{
    return _position >= _tokens.size();
}

std::size_t TokenStream::size() const noexcept
{
    return _tokens.size();
}

std::size_t TokenStream::position() const noexcept
{
    return _position;
}

void TokenStream::set_position(std::size_t position) noexcept
{
    _position = std::min(position, _tokens.size());
}

std::span<const ast::DslToken> TokenStream::tokens_from(std::size_t start,
                                                        std::size_t end) const noexcept
{
    start = std::min(start, _tokens.size());
    end = std::min(end, _tokens.size());
    if (end < start) end = start;
    return _tokens.subspan(start, end - start);
}

std::optional<std::size_t> TokenStream::find_text(std::string_view text, std::size_t start) const
{
    for (std::size_t i = start; i < _tokens.size(); ++i)
    {
        if (_tokens[i].text == text) return i;
    }
    return std::nullopt;
}

bool is_expr_node(const ast::Node& node) noexcept
{
    return node.is<IntLit>() || node.is<FloatLit>() || node.is<BoolLit>() || node.is<NilLit>() ||
           node.is<EmptyLit>() || node.is<PathLit>() || node.is<EnvVar>() || node.is<StringLit>() ||
           node.is<Ident>() || node.is<BinExpr>() || node.is<UnExpr>() || node.is<AssignExpr>() ||
           node.is<Block>() || node.is<IfExpr>() || node.is<GuardExpr>() ||
           node.is<GuardLetExpr>() || node.is<LazyExpr>() || node.is<ReturnExpr>() ||
           node.is<ThrowExpr>() || node.is<FuncExpr>() || node.is<StructExpr>() ||
           node.is<ClosureExpr>() || node.is<CaseClosure>() || node.is<MatchExpr>() ||
           node.is<CallExpr>() || node.is<QuoteExpr>() || node.is<SpliceExpr>() ||
           node.is<EmitExpr>() || node.is<FieldAccess>() || node.is<PipeExpr>() ||
           node.is<TryExpr>() || node.is<CatchExpr>() || node.is<AwaitExpr>() ||
           node.is<NullCoalExpr>() || node.is<IsExpr>() || node.is<TupleLit>() ||
           node.is<DictLit>() || node.is<RangeExpr>() || node.is<PackBroadcast>() ||
           node.is<ClosureArgRef>() || node.is<ClosureArgDynamic>() ||
           (node.is<DslBlock>() && node.get<DslBlock>().context == DslBlockContext::Expression);
}

bool is_decl_node(const ast::Node& node) noexcept
{
    return node.is<LetDecl>() || node.is<UseDecl>() || node.is<ExtendDecl>() ||
           node.is<TraitDecl>() || node.is<AssociatedTypeDecl>() || node.is<TraitAliasDecl>() ||
           node.is<ModuleDecl>() || node.is<ImportDecl>() || node.is<ExportDecl>() ||
           node.is<MacroDecl>() || node.is<Decorated>() || node.is<Block>() ||
           (node.is<DslBlock>() && node.get<DslBlock>().context == DslBlockContext::Declaration);
}

bool is_type_node(const ast::Node& node) noexcept
{
    return node.is<NamedTypeExpr>() || node.is<OptTypeExpr>() || node.is<ThrowTypeExpr>() ||
           node.is<AsyncTypeExpr>() || node.is<MutTypeExpr>() || node.is<RefTypeExpr>() ||
           node.is<PackTypeExpr>() || node.is<OwnedTypeExpr>() || node.is<SharedTypeExpr>() ||
           node.is<WeakTypeExpr>() || node.is<UnionTypeExpr>() || node.is<FuncTypeExpr>() ||
           node.is<DictTypeExpr>() || node.is<InferTypeExpr>() || node.is<NamedTupleTypeExpr>() ||
           node.is<PositionalTypeExpr>() || node.is<TraitAndExpr>() || node.is<TraitNotExpr>() ||
           node.is<AnyTypeExpr>() || node.is<SomeTypeExpr>() || node.is<GenericTypeParams>() ||
           (node.is<DslBlock>() && node.get<DslBlock>().context == DslBlockContext::Type);
}

bool is_pattern_node(const ast::Node& node) noexcept
{
    return node.is<WildcardPat>() || node.is<BindPat>() || node.is<ValuePat>() ||
           node.is<TypePat>() || node.is<NestedPat>() || node.is<NamedTuplePat>() ||
           node.is<ListPat>() ||
           (node.is<DslBlock>() && node.get<DslBlock>().context == DslBlockContext::Pattern);
}

bool is_node_valid_for_context(const ast::Node& node, MacroContext context) noexcept
{
    switch (context)
    {
        case MacroContext::Expression:
            return is_expr_node(node);
        case MacroContext::Declaration:
            return is_decl_node(node);
        case MacroContext::Type:
            return is_type_node(node);
        case MacroContext::Pattern:
            return is_pattern_node(node);
    }
    return false;
}

ast::NodePtr materialize_quote_ast(const ast::QuoteExpr& quote, DiagnosticEngine& diag,
                                   MacroContext context)
{
    return materialize_quote_ast_with_bindings(quote, diag, context, nullptr);
}

void MacroRegistry::register_parser_dsl(ParserDslMacro macro)
{
    _parser_dsls[macro.name] = std::move(macro);
}

void MacroRegistry::register_decorator(DecoratorMacro macro)
{
    _decorators[macro.name] = std::move(macro);
}

void MacroRegistry::register_function_decorator(FunctionDecoratorMacro macro)
{
    _function_decorators[macro.name] = std::move(macro);
}

void MacroRegistry::register_function_parser_dsl(FunctionParserDslMacro macro)
{
    _function_parser_dsls[macro.name] = std::move(macro);
}

void MacroRegistry::merge_from(const MacroRegistry& source)
{
    for (const auto& [name, macro] : source._parser_dsls)
    {
        ParserDslMacro clone;
        clone.name = macro.name;
        clone.context = macro.context;
        clone.capture = macro.capture;
        clone.grammar = macro.grammar;
        clone.emit_input_template = macro.emit_input_template;
        clone.emit_steps = macro.emit_steps;
        clone.emit_template = macro.emit_template;
        clone.emit_without_capture = macro.emit_without_capture;
        clone.emit_fallback_template = macro.emit_fallback_template;
        clone.definition_helpers = clone_node_vector(macro.definition_helpers);
        clone.definition_helper_names = macro.definition_helper_names;
        _parser_dsls[name] = std::move(clone);
    }
    for (const auto& [name, macro] : source._decorators)
    {
        _decorators[name] = macro;
    }
    for (const auto& [name, macro] : source._function_decorators)
    {
        FunctionDecoratorMacro clone;
        clone.name = macro.name;
        clone.function = ast::clone_node(macro.function);
        clone.definition_helpers = clone_node_vector(macro.definition_helpers);
        clone.definition_helper_names = macro.definition_helper_names;
        _function_decorators[name] = std::move(clone);
    }
    for (const auto& [name, macro] : source._function_parser_dsls)
    {
        FunctionParserDslMacro clone;
        clone.name = macro.name;
        clone.context = macro.context;
        clone.function = ast::clone_node(macro.function);
        clone.definition_helpers = clone_node_vector(macro.definition_helpers);
        clone.definition_helper_names = macro.definition_helper_names;
        _function_parser_dsls[name] = std::move(clone);
    }
}

const ParserDslMacro* MacroRegistry::find_parser_dsl(std::string_view name) const
{
    auto found = _parser_dsls.find(std::string{name});
    return found == _parser_dsls.end() ? nullptr : &found->second;
}

const DecoratorMacro* MacroRegistry::find_decorator(std::string_view name) const
{
    auto found = _decorators.find(std::string{name});
    return found == _decorators.end() ? nullptr : &found->second;
}

const FunctionDecoratorMacro* MacroRegistry::find_function_decorator(std::string_view name) const
{
    auto found = _function_decorators.find(std::string{name});
    return found == _function_decorators.end() ? nullptr : &found->second;
}

const FunctionParserDslMacro* MacroRegistry::find_function_parser_dsl(std::string_view name) const
{
    auto found = _function_parser_dsls.find(std::string{name});
    return found == _function_parser_dsls.end() ? nullptr : &found->second;
}

MacroRegistry load_standard_macro_registry(DiagnosticEngine& diag)
{
    MacroRegistry registry;
    SourceManager sm{std::string{meta::kStandardMacroSource}, "Std/Macros.ely"};
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto program = parser.parse_program();
    if (program && !diag.has_errors()) collect_source_macros(*program, registry);
    return registry;
}

void expand_macros(ast::Node& node, DiagnosticEngine& diag, const MacroRegistry& registry)
{
    expand_node(node, diag, registry);
}

void expand_standard_dsl_blocks(ast::Node& node, DiagnosticEngine& diag)
{
    auto registry = load_standard_macro_registry(diag);
    expand_macros(node, diag, registry);
}

void expand_program_macros(ast::Node& node, DiagnosticEngine& diag, ModuleRegistry* module_registry)
{
    expand_use_expression_aliases(node, diag);
    if (diag.has_errors()) return;
    auto registry = load_standard_macro_registry(diag);
    if (diag.has_errors()) return;
    if (module_registry) collect_imported_source_macros(node, diag, *module_registry, registry);
    if (diag.has_errors()) return;
    collect_source_macros(node, registry);
    remove_top_level_source_macro_definitions(node);
    expand_macros(node, diag, registry);
}

ExpandedProgram expand_program_macros_once(ast::NodePtr program, DiagnosticEngine& diag,
                                           const MacroRegistry& imported,
                                           std::string_view module_path)
{
    ExpandedProgram result{std::move(program), {}};
    if (!result.program)
    {
        return result;
    }

    expand_use_expression_aliases(*result.program, diag);
    if (diag.has_errors())
    {
        return result;
    }
    auto active = load_standard_macro_registry(diag);
    if (diag.has_errors())
    {
        return result;
    }
    active.merge_from(imported);

    auto helpers = collect_definition_helpers(*result.program, module_path);
    collect_exported_source_macros(*result.program, result.exported_macros, &helpers);
    active.merge_from(result.exported_macros);
    collect_source_macros(*result.program, active, &helpers);
    remove_top_level_source_macro_definitions(*result.program);
    expand_macros(*result.program, diag, active);
    return result;
}

} // namespace elysc
