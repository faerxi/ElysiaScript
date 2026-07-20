#include "module_loader.hpp"

#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "lang/ast/node.hpp"
#include "lang/checker/checker.hpp"
#include "lang/eval/intrinsic_registry.hpp"
#include "lang/eval/standard_intrinsic_sources.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/meta/dsl_expander.hpp"
#include "lang/module/module_registry.hpp"
#include "lang/module/module_runtime.hpp"
#include "lang/parser/parser.hpp"

#include <algorithm>
#include <filesystem>
#include <map>
#include <optional>
#include <utility>

namespace elysc
{

namespace
{

const StandardIntrinsicSource* standard_source(std::string_view module)
{
    auto found = std::ranges::find_if(standard_intrinsic_sources,
                                      [module](const StandardIntrinsicSource& source)
                                      { return source.module == module; });
    return found == standard_intrinsic_sources.end() ? nullptr : &*found;
}

bool file_exists_for_module(const ModuleRegistry& registry, const std::string& module)
{
    for (const auto& candidate : registry.resolve_candidates(module))
    {
        std::error_code error;
        if (std::filesystem::is_regular_file(candidate, error))
        {
            return true;
        }
    }
    return false;
}

std::optional<std::pair<std::string, std::string>>
resolve_import_target(const ast::ImportDecl& import, const ModuleRegistry& registry)
{
    if (standard_source(import.path) || file_exists_for_module(registry, import.path))
    {
        return std::pair{import.path, import.symbol};
    }
    if (!import.symbol.empty())
    {
        return std::pair{import.path, import.symbol};
    }
    const auto dot = import.path.rfind('.');
    if (dot != std::string::npos && dot > 0 && dot + 1 < import.path.size())
    {
        auto module = import.path.substr(0, dot);
        if (standard_source(module) || file_exists_for_module(registry, module))
        {
            return std::pair{std::move(module), import.path.substr(dot + 1)};
        }
    }
    return std::nullopt;
}

void collect_module_metadata(const ast::Node& program, CompiledModule& compiled,
                             const TypeEnv& checked)
{
    if (!program.is<ast::Block>())
    {
        return;
    }
    for (const auto& statement : program.get<ast::Block>().stmts)
    {
        if (!statement || !statement->is<ast::LetDecl>())
        {
            continue;
        }
        const auto& declaration = statement->get<ast::LetDecl>();
        if (declaration.modifier.is_export)
        {
            compiled.exports.insert(declaration.name);
            if (auto type = checked.lookup(declaration.name))
            {
                compiled.export_types.emplace(declaration.name, std::move(*type));
            }
        }
        if (declaration.modifier.is_internal)
        {
            compiled.internals.insert(declaration.name);
            if (auto type = checked.lookup(declaration.name))
            {
                compiled.internal_types.emplace(declaration.name, std::move(*type));
            }
        }
        if (declaration.modifier.is_intrinsic)
        {
            compiled.intrinsic_symbols.push_back(declaration.name);
        }
    }
}

std::string last_diagnostic_message(const DiagnosticEngine& diag)
{
    return diag.diagnostics().empty() ? "module compilation failed"
                                      : diag.diagnostics().back().message;
}

} // namespace

ModuleLoader::ModuleLoader(ModuleRegistry& registry, const IntrinsicRegistry& intrinsics,
                           ExpansionObserver* observer, std::shared_ptr<HostSession> host,
                           SharedExecutionLimits limits)
    : _registry(registry), _intrinsics(intrinsics), _observer(observer),
      _host(host ? std::move(host) : HostSession::deny_all()),
      _limits(limits ? std::move(limits) : default_execution_limits())
{
}

void ModuleLoader::attach_runtime(const std::shared_ptr<ModuleRuntime>& runtime)
{
    std::erase_if(_attached_runtimes, [](const auto& attached) { return attached.expired(); });
    const auto already_attached =
        std::ranges::any_of(_attached_runtimes, [&runtime](const auto& attached)
                            { return attached.lock() == runtime; });
    if (!already_attached)
    {
        _attached_runtimes.emplace_back(runtime);
    }
}

bool ModuleLoader::unload(const std::string& module_path)
{
    auto runtime = _registry.unload(module_path);
    if (!runtime)
    {
        return false;
    }
    std::erase(_owned_runtimes, runtime);
    std::erase_if(_attached_runtimes, [&runtime](const auto& attached)
                  { return attached.expired() || attached.lock() == runtime; });
    if (_standard_runtime == runtime)
    {
        _standard_runtime.reset();
    }
    runtime->clear_module_loader(this);
    runtime->close();
    return true;
}

void ModuleLoader::clear_session()
{
    auto runtimes = _registry.clear_session();
    for (const auto& runtime : runtimes)
    {
        if (runtime)
        {
            runtime->clear_module_loader(this);
            runtime->close();
        }
    }
    _owned_runtimes.clear();
    _attached_runtimes.clear();
    _standard_runtime.reset();
    _runtime_imports.clear();
    _runtime_package_roots.clear();
}

ModuleLoader::~ModuleLoader()
{
    for (auto& attached : _attached_runtimes)
    {
        if (auto runtime = attached.lock())
        {
            runtime->clear_module_loader(this);
        }
    }
    _attached_runtimes.clear();
    for (auto runtime = _owned_runtimes.rbegin(); runtime != _owned_runtimes.rend(); ++runtime)
    {
        if (*runtime)
        {
            (*runtime)->close();
        }
    }
    _owned_runtimes.clear();
    if (_standard_runtime)
    {
        _standard_runtime->close();
        _standard_runtime.reset();
    }
}

std::shared_ptr<CompiledModule> ModuleLoader::compile_source(std::string_view source,
                                                             std::string_view filename,
                                                             DiagnosticEngine& diag)
{
    auto manager =
        std::make_shared<SourceManager>(std::string{source}, std::string{filename}, _limits);
    return compile_source_manager(std::move(manager), diag);
}

std::shared_ptr<CompiledModule>
ModuleLoader::compile_source_manager(std::shared_ptr<SourceManager> source, DiagnosticEngine& diag)
{
    if (!source || !source->valid())
    {
        diag.error({}, source ? std::string{source->error()} : "source unavailable");
        return nullptr;
    }
    auto key = std::string{source->filename()};
    if (!_registry.begin_compile(key))
    {
        const auto existing = _registry.snapshot(key);
        return existing && existing->state == ModuleState::Compiled
                   ? _registry.compiled_artifact(key)
                   : nullptr;
    }
    _compile_stack.push_back(key);
    auto compiled = compile_parsed(std::move(source), key, false, diag);
    _compile_stack.pop_back();
    if (!compiled)
    {
        _registry.fail(key, last_diagnostic_message(diag));
    }
    return compiled;
}

std::shared_ptr<CompiledModule> ModuleLoader::compile_module(const std::string& module_path,
                                                             DiagnosticEngine& diag)
{
    if (_compile_stack.size() >= _limits->import_depth)
    {
        diag.error({}, "import depth limit exceeded");
        _registry.fail(module_path, "import depth limit exceeded");
        return nullptr;
    }
    if (std::ranges::find(_compile_stack, module_path) != _compile_stack.end())
    {
        auto message = cycle_message(module_path);
        diag.error({}, message);
        _registry.fail(module_path, message);
        return nullptr;
    }
    if (auto existing = _registry.snapshot(module_path))
    {
        if (existing->state == ModuleState::Compiled || existing->state == ModuleState::Loaded)
        {
            if (auto compiled = _registry.compiled_artifact(module_path))
            {
                return compiled;
            }
        }
        if (existing->state == ModuleState::Failed)
        {
            diag.error({}, existing->failure);
            return nullptr;
        }
    }
    auto ticket = _registry.begin_compile_ticket(module_path);
    if (!ticket.is_leader())
    {
        auto observed = ticket.wait();
        if (observed && observed->state == ModuleState::Failed)
        {
            diag.error({}, observed->failure);
            return nullptr;
        }
        if (auto compiled = _registry.compiled_artifact(module_path))
        {
            return compiled;
        }
        diag.error({}, "module '" + module_path + "' is not compiled");
        return nullptr;
    }
    if (_compiled_module_count >= _limits->modules_per_run)
    {
        diag.error({}, "module limit exceeded");
        _registry.fail(module_path, "module limit exceeded");
        return nullptr;
    }
    ++_compiled_module_count;

    std::shared_ptr<SourceManager> manager;
    if (const auto* embedded = standard_source(module_path))
    {
        manager = std::make_shared<SourceManager>(std::string{embedded->source},
                                                  std::string{embedded->filename}, _limits);
    }
    else
    {
        for (const auto& candidate : _registry.resolve_candidates(module_path))
        {
            std::string error;
            auto source = SourceManager::from_file(candidate, &error, _limits);
            if (error.empty())
            {
                manager = std::make_shared<SourceManager>(std::move(source));
                break;
            }
        }
    }
    if (!manager)
    {
        auto message = "unknown module '" + module_path + "'";
        diag.error({}, message);
        _registry.fail(module_path, message);
        return nullptr;
    }

    _compile_stack.push_back(module_path);
    auto compiled = compile_parsed(std::move(manager), module_path, true, diag);
    _compile_stack.pop_back();
    if (!compiled)
    {
        _registry.fail(module_path, last_diagnostic_message(diag));
    }
    return compiled;
}

std::shared_ptr<CompiledModule> ModuleLoader::compile_parsed(std::shared_ptr<SourceManager> source,
                                                             std::string module_path,
                                                             bool require_module_declaration,
                                                             DiagnosticEngine& diag)
{
    const auto errors_before = diag.error_count();
    Lexer lexer{*source, diag};
    Parser parser{lexer, diag, _limits};
    auto program = parser.parse_program();
    if (!program || diag.error_count() != errors_before || !program->is<ast::Block>())
    {
        return nullptr;
    }

    std::string declared_module;
    std::vector<ast::ImportDecl> imports;
    for (const auto& statement : program->get<ast::Block>().stmts)
    {
        if (!statement)
        {
            continue;
        }
        if (statement->is<ast::ModuleDecl>())
        {
            declared_module = statement->get<ast::ModuleDecl>().path;
        }
        else if (statement->is<ast::ImportDecl>())
        {
            imports.push_back(statement->get<ast::ImportDecl>());
        }
    }
    if (require_module_declaration && declared_module.empty())
    {
        diag.error(program->span, "imported module file must declare module '" + module_path + "'");
        return nullptr;
    }
    if (!declared_module.empty() && declared_module != module_path)
    {
        diag.error(program->span, "module declaration '" + declared_module +
                                      "' does not match import path '" + module_path + "'");
        return nullptr;
    }

    std::vector<std::string> dependencies;
    MacroRegistry imported_macros;
    for (const auto& import : imports)
    {
        auto target = resolve_import_target(import, _registry);
        if (!target)
        {
            diag.error({}, "unknown module '" + import.path + "'");
            return nullptr;
        }
        auto dependency = compile_module(target->first, diag);
        if (!dependency)
        {
            return nullptr;
        }
        if (std::ranges::find(dependencies, target->first) == dependencies.end())
        {
            dependencies.push_back(target->first);
        }
        if (dependency->exported_macros)
        {
            imported_macros.merge_from(*dependency->exported_macros);
        }
    }

    auto expanded =
        expand_program_macros_once(std::move(program), diag, imported_macros, module_path);
    if (diag.error_count() != errors_before || !expanded.program)
    {
        return nullptr;
    }
    if (_observer)
    {
        _observer->expanded(module_path);
    }

    for (const auto& statement : expanded.program->get<ast::Block>().stmts)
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
        const auto* intrinsic = _intrinsics.find(module_path, declaration.name);
        if (!intrinsic)
        {
            diag.error(statement->span,
                       "unknown intrinsic '" + module_path + "." + declaration.name + "'");
            return nullptr;
        }
        if (intrinsic->status == IntrinsicStatus::Unsupported)
        {
            diag.error(statement->span, "unsupported intrinsic '" + module_path + "." +
                                            declaration.name + "': " + intrinsic->reason);
            return nullptr;
        }
    }

    std::string package_error;
    auto package =
        ModuleRegistry::package_info_for_file(std::string{source->filename()}, &package_error);
    if (!package_error.empty())
    {
        diag.error({}, package_error);
        return nullptr;
    }

    TypeChecker checker{diag, _limits};
    checker.set_module_loader(this);
    auto previous_package_root =
        std::exchange(_checking_package_root, package ? package->root : std::string{});
    const bool checked = checker.check_expanded(expanded.program);
    _checking_package_root = std::move(previous_package_root);
    if (!checked)
    {
        return nullptr;
    }

    auto compiled = std::make_shared<CompiledModule>();
    compiled->module_path = module_path;
    compiled->file_path = std::string{source->filename()};
    compiled->package_root = package ? package->root : std::string{};
    compiled->package_name = package ? package->name : std::string{};
    compiled->package_version = package ? package->version : std::string{};
    compiled->source = std::move(source);
    compiled->dependencies = std::move(dependencies);
    compiled->exported_macros =
        std::make_shared<const MacroRegistry>(std::move(expanded.exported_macros));
    if (checker.checked_env())
    {
        compiled->checked_env = checker.checked_env();
        collect_module_metadata(*expanded.program, *compiled, *checker.checked_env());
    }
    compiled->expanded_program = std::shared_ptr<const ast::Node>{std::move(expanded.program)};
    if (!_registry.complete_compile(module_path, compiled))
    {
        diag.error({}, "invalid module compile transition for '" + module_path + "'");
        return nullptr;
    }
    return compiled;
}

std::string ModuleLoader::cycle_message(const std::string& repeated) const
{
    auto start = std::ranges::find(_compile_stack, repeated);
    std::string message = "cyclic module import: ";
    for (auto current = start; current != _compile_stack.end(); ++current)
    {
        if (current != start)
        {
            message += " -> ";
        }
        message += *current;
    }
    message += " -> " + repeated;
    return message;
}

InstantiateResult ModuleLoader::instantiate(const std::shared_ptr<CompiledModule>& compiled)
{
    if (!compiled)
    {
        return std::unexpected(EvalSignal{RuntimeError{"cannot instantiate a null module", {}}});
    }
    if (auto existing = _registry.snapshot(compiled->module_path);
        existing && existing->state == ModuleState::Loaded)
    {
        if (auto runtime = _registry.runtime_artifact(compiled->module_path))
        {
            return InstantiatedModule{std::move(runtime), Value::nil()};
        }
    }

    for (const auto& dependency_path : compiled->dependencies)
    {
        auto dependency = _registry.compiled_artifact(dependency_path);
        if (!dependency)
        {
            return std::unexpected(EvalSignal{
                RuntimeError{"compiled dependency '" + dependency_path + "' is missing", {}}});
        }
        auto instantiated = instantiate(dependency);
        if (!instantiated)
        {
            return std::unexpected(std::move(instantiated.error()));
        }
    }

    auto ticket = _registry.begin_instantiate_ticket(compiled->module_path);
    if (!ticket.is_leader())
    {
        auto observed = ticket.wait();
        if (observed && observed->state == ModuleState::Loaded)
        {
            if (auto runtime = _registry.runtime_artifact(compiled->module_path))
            {
                return InstantiatedModule{std::move(runtime), Value::nil()};
            }
        }
        if (observed && observed->state == ModuleState::Failed)
        {
            return std::unexpected(EvalSignal{RuntimeError{observed->failure, {}}});
        }
        return std::unexpected(EvalSignal{RuntimeError{
            "invalid module instantiate transition for '" + compiled->module_path + "'", {}}});
    }

    if (standard_source(compiled->module_path))
    {
        if (!_standard_runtime)
        {
            _standard_runtime = ModuleRuntime::create_detached(
                "<standard>",
                [this](const std::string&, const ModuleRuntime* runtime)
                {
                    for (const auto& source : standard_intrinsic_sources)
                    {
                        _registry.detach_runtime(std::string{source.module}, runtime);
                    }
                },
                _host, _limits);
            _standard_runtime->set_module_loader(this);
        }
        if (!_registry.complete_instantiate(compiled->module_path, _standard_runtime,
                                            _standard_runtime->environment(), compiled->exports,
                                            compiled->internals, compiled->export_types,
                                            compiled->internal_types))
        {
            return std::unexpected(EvalSignal{RuntimeError{
                "failed to publish standard module '" + compiled->module_path + "'", {}}});
        }
        return InstantiatedModule{_standard_runtime, Value::nil()};
    }

    auto runtime = ModuleRuntime::create_detached(
        compiled->module_path, [this](const std::string& path, const ModuleRuntime* expected)
        { _registry.detach_runtime(path, expected); }, _host, _limits);
    runtime->set_module_loader(this);
    _runtime_package_roots[runtime->environment().get()] = compiled->package_root;
    auto program = ast::clone_node(compiled->expanded_program.get());
    auto evaluation = runtime->evaluator()->eval_program(std::move(program));
    if (!evaluation)
    {
        auto error = std::move(evaluation.error());
        runtime->close();
        _registry.fail(compiled->module_path, "module evaluation failed");
        return std::unexpected(std::move(error));
    }
    if (!_registry.complete_instantiate(compiled->module_path, runtime, runtime->environment(),
                                        compiled->exports, compiled->internals,
                                        compiled->export_types, compiled->internal_types))
    {
        runtime->close();
        return std::unexpected(EvalSignal{
            RuntimeError{"failed to publish module '" + compiled->module_path + "'", {}}});
    }
    _owned_runtimes.push_back(runtime);
    return InstantiatedModule{std::move(runtime), std::move(*evaluation)};
}

SourceRunResult ModuleLoader::run_source(std::string_view source, std::string_view filename)
{
    DiagnosticEngine diagnostic{_limits};
    auto compiled = compile_source(source, filename, diagnostic);
    if (!compiled)
    {
        return std::unexpected(
            EvalSignal{RuntimeError{last_diagnostic_message(diagnostic), SourceSpan{}}});
    }
    auto instantiated = instantiate(compiled);
    if (!instantiated)
    {
        return std::unexpected(std::move(instantiated.error()));
    }
    return RunResult{instantiated->runtime, std::move(instantiated->value)};
}

EvalResult ModuleLoader::evaluate_in(const std::shared_ptr<CompiledModule>& compiled,
                                     ModuleRuntime& runtime)
{
    if (!compiled || !runtime.evaluator())
    {
        return runtime_err("cannot evaluate a closed or uncompiled module");
    }
    for (const auto& dependency_path : compiled->dependencies)
    {
        auto dependency = _registry.compiled_artifact(dependency_path);
        if (!dependency)
        {
            return runtime_err("compiled dependency '" + dependency_path + "' is missing");
        }
        auto instantiated = instantiate(dependency);
        if (!instantiated)
        {
            return std::unexpected(std::move(instantiated.error()));
        }
    }
    runtime.set_module_loader(this);
    _runtime_package_roots[runtime.environment().get()] = compiled->package_root;
    return runtime.evaluator()->eval_program(ast::clone_node(compiled->expanded_program.get()));
}

bool ModuleLoader::bind_checked_import(const ast::ImportDecl& import, TypeEnv& env,
                                       DiagnosticEngine& diag)
{
    auto target = resolve_import_target(import, _registry);
    if (!target)
    {
        diag.error({}, "unknown module '" + import.path + "'");
        return false;
    }
    auto info = _registry.snapshot(target->first);
    if (!info || (info->state != ModuleState::Compiled && info->state != ModuleState::Loaded))
    {
        diag.error({}, "module '" + target->first + "' is not compiled");
        return false;
    }
    const bool same_package_internal =
        !info->package.root.empty() && info->package.root == _checking_package_root;
    auto is_visible = [&](const std::string& name)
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
    auto imported_type = [&](const std::string& name)
    {
        if (auto type = info->export_types.find(name); type != info->export_types.end())
        {
            return type->second;
        }
        if (auto type = info->internal_types.find(name); type != info->internal_types.end())
        {
            return type->second;
        }
        return TypeInfo::unknown();
    };

    auto define = [&](const std::string& local, const std::string& source_name)
    {
        if (env.contains_local(local))
        {
            diag.error({}, "import conflicts with existing binding '" + local + "'");
            return false;
        }
        env.define(local, imported_type(source_name));
        return true;
    };
    if (!target->second.empty())
    {
        if (!is_visible(target->second))
        {
            diag.error({}, "imported symbol '" + target->second + "' is not exported by module '" +
                               target->first + "'");
            return false;
        }
        return define(import.alias.empty() ? target->second : import.alias, target->second);
    }
    if (!import.alias.empty())
    {
        std::vector<std::pair<std::string, TypeInfo>> fields;
        for (const auto& name : visible_names())
        {
            fields.emplace_back(name, imported_type(name));
        }
        if (env.contains_local(import.alias))
        {
            diag.error({}, "import conflicts with existing binding '" + import.alias + "'");
            return false;
        }
        env.define(import.alias, TypeInfo::named_tuple(std::move(fields)));
        return true;
    }
    for (const auto& name : visible_names())
    {
        if (!define(name, name))
        {
            return false;
        }
    }
    return true;
}

EvalResult ModuleLoader::bind_runtime_import(const ast::ImportDecl& import, Environment& env)
{
    auto target = resolve_import_target(import, _registry);
    if (!target)
    {
        return runtime_err("unknown module '" + import.path + "'");
    }
    auto compiled = _registry.compiled_artifact(target->first);
    auto info = _registry.snapshot(target->first);
    if (!compiled || !info)
    {
        return runtime_err("module '" + target->first + "' is not compiled");
    }
    if (info->state != ModuleState::Loaded)
    {
        auto instantiated = instantiate(compiled);
        if (!instantiated)
        {
            return std::unexpected(std::move(instantiated.error()));
        }
        info = _registry.snapshot(target->first);
    }
    auto module_env = _registry.environment_artifact(target->first);
    if (!info || !module_env)
    {
        return runtime_err("module '" + target->first + "' has no runtime environment");
    }
    const auto current_package = _runtime_package_roots.find(&env);
    const bool same_package_internal = !info->package.root.empty() &&
                                       current_package != _runtime_package_roots.end() &&
                                       current_package->second == info->package.root;
    auto is_visible = [&](const std::string& name)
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

    auto define = [&](const std::string& local, const std::string& source_name) -> EvalResult
    {
        const auto* intrinsic = _intrinsics.find(target->first, source_name);
        const bool replaces_prelude = intrinsic && intrinsic->prelude && local == source_name;
        const auto source_binding = target->first + "." + source_name;
        auto& imported_bindings = _runtime_imports[&env];
        if (auto existing = imported_bindings.find(local);
            existing != imported_bindings.end() && existing->second == source_binding)
        {
            return ok(Value::nil());
        }
        if (env.has_local(local) && !replaces_prelude)
        {
            return runtime_err("import conflicts with existing binding '" + local + "'");
        }
        auto value = module_env->lookup(source_name);
        if (!value)
        {
            return runtime_err("module '" + target->first + "' has no binding '" + source_name +
                               "'");
        }
        env.define_value_entity(local, std::move(*value));
        imported_bindings[local] = source_binding;
        return ok(Value::nil());
    };
    if (!target->second.empty())
    {
        if (!is_visible(target->second))
        {
            return runtime_err("imported symbol '" + target->second +
                               "' is not exported by module '" + target->first + "'");
        }
        return define(import.alias.empty() ? target->second : import.alias, target->second);
    }
    if (!import.alias.empty())
    {
        const auto source_binding = target->first + ".*";
        auto& imported_bindings = _runtime_imports[&env];
        if (auto existing = imported_bindings.find(import.alias);
            existing != imported_bindings.end() && existing->second == source_binding)
        {
            return ok(Value::nil());
        }
        if (env.has_local(import.alias))
        {
            return runtime_err("import conflicts with existing binding '" + import.alias + "'");
        }
        std::map<std::string, Value> fields;
        for (const auto& name : visible_names())
        {
            if (auto value = module_env->lookup(name))
            {
                fields.emplace(name, std::move(*value));
            }
        }
        env.define_value_entity(import.alias, Value::from_named_tuple(std::move(fields)));
        imported_bindings[import.alias] = source_binding;
        return ok(Value::nil());
    }
    for (const auto& name : visible_names())
    {
        auto result = define(name, name);
        if (!result)
        {
            return result;
        }
    }
    return ok(Value::nil());
}

} // namespace elysc
