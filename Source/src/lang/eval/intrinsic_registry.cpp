#include "intrinsic_registry.hpp"

#include "builtins.hpp"
#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "lang/ast/node.hpp"
#include "lang/eval/standard_intrinsic_sources.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/parser/parser.hpp"

#include <set>
#include <utility>

namespace elysc
{

namespace
{

bool is_prelude_intrinsic(const IntrinsicKey& key)
{
    if (key.module == "Core" || key.module == "OS")
    {
        return true;
    }
    return key.module == "Collections.Query" && key.symbol != "count" && key.symbol != "first" &&
           key.symbol != "last";
}

std::string qualified_name(std::string_view module, std::string_view symbol)
{
    return std::string{module} + "." + std::string{symbol};
}

} // namespace

IntrinsicRegistry IntrinsicRegistry::from_standard_sources(DiagnosticEngine& diag)
{
    IntrinsicRegistry registry;
    NativeFactoryMap factories;
    register_builtin_factories(factories);
    std::set<IntrinsicKey> seen;

    for (const auto& source : standard_intrinsic_sources)
    {
        const auto errors_before = diag.error_count();
        SourceManager manager{std::string{source.source}, std::string{source.filename}};
        Lexer lexer{manager, diag};
        Parser parser{lexer, diag};
        auto program = parser.parse_program();
        if (!program || diag.error_count() != errors_before || !program->is<ast::Block>())
        {
            continue;
        }

        std::string declared_module;
        for (const auto& statement : program->get<ast::Block>().stmts)
        {
            if (statement && statement->is<ast::ModuleDecl>())
            {
                declared_module = statement->get<ast::ModuleDecl>().path;
                break;
            }
        }
        if (declared_module != source.module)
        {
            diag.error(program->span, "standard intrinsic source declares module '" +
                                          declared_module + "', expected '" +
                                          std::string{source.module} + "'");
            continue;
        }

        for (const auto& statement : program->get<ast::Block>().stmts)
        {
            if (!statement || !statement->is<ast::LetDecl>())
            {
                continue;
            }
            const auto& declaration = statement->get<ast::LetDecl>();
            if (!declaration.modifier.is_intrinsic)
            {
                continue;
            }

            IntrinsicEntry entry;
            entry.key = IntrinsicKey{declared_module, declaration.name};
            if (!seen.insert(entry.key).second)
            {
                diag.error(statement->span, "duplicate intrinsic '" +
                                                qualified_name(entry.key.module, entry.key.symbol) +
                                                "'");
                continue;
            }
            entry.type_annotation = ast::clone_node(declaration.type_annot);
            if (!entry.type_annotation)
            {
                diag.error(statement->span, "intrinsic '" +
                                                qualified_name(entry.key.module, entry.key.symbol) +
                                                "' has no type annotation");
                continue;
            }

            if (entry.key.module == "Concurrency")
            {
                entry.status = IntrinsicStatus::Unsupported;
                entry.reason = "concurrency runtime is not implemented";
            }
            else
            {
                auto factory = factories.find(entry.key);
                if (factory == factories.end())
                {
                    diag.error(statement->span,
                               "no native binding for intrinsic '" +
                                   qualified_name(entry.key.module, entry.key.symbol) + "'");
                    continue;
                }
                entry.status = IntrinsicStatus::Linked;
                entry.factory = factory->second;
            }
            entry.prelude = is_prelude_intrinsic(entry.key);
            registry._entries.push_back(std::move(entry));
        }
    }

    return registry;
}

const IntrinsicEntry* IntrinsicRegistry::find(const std::string& module,
                                              const std::string& symbol) const
{
    for (const auto& entry : _entries)
    {
        if (entry.key.module == module && entry.key.symbol == symbol)
        {
            return &entry;
        }
    }
    return nullptr;
}

std::expected<Value, std::string>
IntrinsicRegistry::instantiate(const std::string& module, const std::string& symbol,
                               Environment& native_root,
                               std::weak_ptr<RuntimeLifetimeToken> token) const
{
    const auto* entry = find(module, symbol);
    if (!entry)
    {
        return std::unexpected("unknown intrinsic '" + qualified_name(module, symbol) + "'");
    }
    if (entry->status == IntrinsicStatus::Unsupported)
    {
        return std::unexpected("unsupported intrinsic '" + qualified_name(module, symbol) +
                               "': " + entry->reason);
    }
    if (!entry->factory)
    {
        return std::unexpected("intrinsic '" + qualified_name(module, symbol) + "' is not linked");
    }
    return entry->factory(native_root, std::move(token));
}

const std::vector<IntrinsicEntry>& IntrinsicRegistry::entries() const noexcept
{
    return _entries;
}

const IntrinsicRegistry& default_intrinsic_registry()
{
    static DiagnosticEngine diagnostic;
    static const IntrinsicRegistry registry = IntrinsicRegistry::from_standard_sources(diagnostic);
    return registry;
}

} // namespace elysc
