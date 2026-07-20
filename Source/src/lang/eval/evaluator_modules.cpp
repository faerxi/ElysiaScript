#include "evaluator.hpp"

#include "diag/source_manager.hpp"
#include "lang/eval/intrinsic_registry.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/module/module_loader.hpp"
#include "lang/module/module_registry.hpp"
#include "lang/parser/parser.hpp"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>

namespace elysc
{

using namespace ast;

namespace
{
void register_standard_module(ModuleRegistry& registry, Environment& global, std::string path,
                              const std::set<std::string>& exports)
{
    auto module_env = Environment::make_root();
    std::set<std::string> export_names;
    for (const auto& name : exports)
    {
        if (auto value = global.lookup(name))
        {
            module_env->define_value_entity(name, *value);
            export_names.insert(name);
        }
    }
    registry.register_module(std::move(path), std::move(module_env), std::move(export_names));
}

void register_standard_modules(ModuleRegistry& registry, Environment& global)
{
    std::map<std::string, std::set<std::string>> modules;
    for (const auto& entry : default_intrinsic_registry().entries())
    {
        if (entry.status == IntrinsicStatus::Linked)
        {
            modules[entry.key.module].insert(entry.key.symbol);
        }
    }
    for (const auto& [module, exports] : modules)
    {
        register_standard_module(registry, global, module, exports);
    }
}

std::optional<std::string> declared_module_path(const NodePtr& node)
{
    if (!node) return std::nullopt;
    if (node->is<ModuleDecl>()) return node->get<ModuleDecl>().path;
    if (node->is<Block>())
    {
        for (const auto& stmt : node->get<Block>().stmts)
        {
            if (stmt && stmt->is<ModuleDecl>()) return stmt->get<ModuleDecl>().path;
        }
    }
    return std::nullopt;
}
} // namespace

void Evaluator::set_module_registry(ModuleRegistry* reg)
{
    _module_reg = reg;
    if (_module_reg)
    {
        register_standard_modules(*_module_reg, *_global);
    }
}

std::set<std::string> Evaluator::module_exports() const
{
    std::scoped_lock lock(_module_mutex);
    return _module_exports;
}

std::set<std::string> Evaluator::module_internals() const
{
    std::scoped_lock lock(_module_mutex);
    return _module_internals;
}

EvalResult Evaluator::eval_import(const ImportDecl& d, Environment& env)
{
    if (_module_loader)
    {
        return _module_loader->bind_runtime_import(d, env);
    }
    if (!_module_reg)
    {
        return runtime_err("module import requires an active module loader");
    }

    std::optional<RuntimeError> load_error;

    auto load_module = [&](const std::string& module_path) -> std::optional<ModuleSnapshot>
    {
        if (auto found = _module_reg->snapshot(module_path))
        {
            if (found->state == ModuleState::Loaded && _module_reg->environment_artifact(module_path))
            {
                return found;
            }
        }

        auto candidates = _module_reg->resolve_candidates(module_path);
        for (const auto& file_path : candidates)
        {
            std::string err;
            auto sm = SourceManager::from_file(file_path, &err);
            if (!err.empty()) continue;

            DiagnosticEngine sub_diag;
            Lexer sub_lex{sm, sub_diag};
            Parser sub_parser{sub_lex, sub_diag};
            auto prog = sub_parser.parse_program();
            if (sub_diag.has_errors()) continue;
            auto declared = declared_module_path(prog);
            if (!declared)
            {
                load_error = RuntimeError{
                    "imported module file must declare module '" + module_path + "'", SourceSpan{}};
                return std::nullopt;
            }
            if (*declared != module_path)
            {
                load_error = RuntimeError{"module declaration '" + *declared +
                                              "' does not match import path '" + module_path + "'",
                                          SourceSpan{}};
                return std::nullopt;
            }

            Evaluator sub_eval{sub_diag};
            sub_eval.set_module_registry(_module_reg);
            auto result = sub_eval.eval_program(std::move(prog));
            if (!result) continue;

            std::string package_error;
            auto package = ModuleRegistry::package_info_for_file(file_path, &package_error);
            if (!package_error.empty())
            {
                load_error = RuntimeError{package_error, SourceSpan{}};
                return std::nullopt;
            }
            _module_reg->register_module(module_path, sub_eval.global_env(),
                                         sub_eval.module_exports(), sub_eval.module_internals(),
                                         package ? package->root : std::string{},
                                         package ? package->name : std::string{},
                                         package ? package->version : std::string{});
            return _module_reg->snapshot(module_path);
        }
        return std::nullopt;
    };

    std::string module_path = d.path;
    std::string import_symbol = d.symbol;
    auto info = load_module(module_path);
    if (load_error) return std::unexpected(EvalSignal{*load_error});

    if (!info && import_symbol.empty() && !d.is_wildcard)
    {
        auto dot = d.path.rfind('.');
        if (dot != std::string::npos && dot > 0 && dot + 1 < d.path.size())
        {
            std::string candidate_module = d.path.substr(0, dot);
            std::string candidate_symbol = d.path.substr(dot + 1);
            if (auto split_info = load_module(candidate_module))
            {
                module_path = std::move(candidate_module);
                import_symbol = std::move(candidate_symbol);
                info = std::move(split_info);
            }
            if (load_error) return std::unexpected(EvalSignal{*load_error});
        }
    }

    if (!info)
    {
        return ok(Value::nil());
    }

    const auto current_package = _module_reg->current_package();
    bool same_package_internal =
        !info->package.root.empty() && info->package.root == current_package.root;
    auto is_visible_import = [&](const std::string& name)
    {
        return info->exports.contains(name) ||
               (same_package_internal && info->internals.contains(name));
    };
    auto visible_names = [&]()
    {
        std::set<std::string> names = info->exports;
        if (same_package_internal)
        {
            names.insert(info->internals.begin(), info->internals.end());
        }
        return names;
    };

    auto module_env = _module_reg->environment_artifact(module_path);
    if (!module_env)
    {
        return runtime_err("module '" + module_path + "' has no runtime environment");
    }

    if (!import_symbol.empty())
    {
        if (!is_visible_import(import_symbol))
        {
            return runtime_err("imported symbol '" + import_symbol +
                               "' is not exported by module '" + module_path + "'");
        }
        auto val = module_env->lookup(import_symbol);
        if (val)
        {
            std::string local = d.alias.empty() ? import_symbol : d.alias;
            if (env.has_local(local))
            {
                return runtime_err("import conflicts with existing binding '" + local + "'");
            }
            env.define_value_entity(local, *val);
        }
    }
    else if (d.is_wildcard)
    {
        for (const auto& name : visible_names())
        {
            auto val = module_env->lookup(name);
            if (val)
            {
                if (env.has_local(name))
                {
                    return runtime_err("import conflicts with existing binding '" + name + "'");
                }
                env.define_value_entity(name, *val);
            }
        }
    }
    else
    {
        if (!d.alias.empty())
        {
            if (env.has_local(d.alias))
            {
                return runtime_err("import conflicts with existing binding '" + d.alias + "'");
            }
            std::map<std::string, Value> fields;
            for (const auto& name : visible_names())
            {
                auto val = module_env->lookup(name);
                if (val)
                {
                    fields.emplace(name, *val);
                }
            }
            env.define_value_entity(d.alias, Value::from_named_tuple(std::move(fields)));
            return ok(Value::nil());
        }

        for (const auto& name : visible_names())
        {
            auto val = module_env->lookup(name);
            if (val)
            {
                std::string local = name;
                if (env.has_local(local))
                {
                    return runtime_err("import conflicts with existing binding '" + local + "'");
                }
                env.define_value_entity(local, *val);
            }
        }
    }

    return ok(Value::nil());
}

} // namespace elysc
