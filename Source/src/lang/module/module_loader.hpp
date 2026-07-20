#pragma once

#include "lang/eval/evaluator.hpp"
#include "lang/types/type_info.hpp"
#include "runtime/execution_limits.hpp"
#include "runtime/host_capabilities.hpp"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace elysc
{

class MacroRegistry;
class ModuleRuntime;
class ModuleRegistry;
class IntrinsicRegistry;
class DiagnosticEngine;
class SourceManager;
class TypeEnv;

namespace ast
{
struct Node;
struct ImportDecl;
} // namespace ast

struct CompiledModule
{
    std::string module_path;
    std::string file_path;
    std::string package_root;
    std::string package_name;
    std::string package_version;
    std::shared_ptr<SourceManager> source;
    std::shared_ptr<const ast::Node> expanded_program;
    std::shared_ptr<const MacroRegistry> exported_macros;
    std::shared_ptr<TypeEnv> checked_env;
    std::vector<std::string> dependencies;
    std::set<std::string> exports;
    std::set<std::string> internals;
    std::unordered_map<std::string, TypeInfo> export_types;
    std::unordered_map<std::string, TypeInfo> internal_types;
    std::vector<std::string> intrinsic_symbols;
};

struct InstantiatedModule
{
    std::shared_ptr<ModuleRuntime> runtime;
    Value value;
};

using InstantiateResult = std::expected<InstantiatedModule, EvalSignal>;

struct RunResult
{
    std::shared_ptr<ModuleRuntime> runtime;
    Value value;
};

using SourceRunResult = std::expected<RunResult, EvalSignal>;

struct ExpansionObserver
{
    virtual ~ExpansionObserver() = default;
    virtual void expanded(std::string_view module) = 0;
};

class ModuleLoader
{
  public:
    ModuleLoader(ModuleRegistry& registry, const IntrinsicRegistry& intrinsics,
                 ExpansionObserver* observer = nullptr, std::shared_ptr<HostSession> host = {},
                 SharedExecutionLimits limits = {});
    ~ModuleLoader();

    [[nodiscard]] std::shared_ptr<CompiledModule>
    compile_source(std::string_view source, std::string_view filename, DiagnosticEngine& diag);
    [[nodiscard]] std::shared_ptr<CompiledModule>
    compile_source_manager(std::shared_ptr<SourceManager> source, DiagnosticEngine& diag);
    [[nodiscard]] std::shared_ptr<CompiledModule> compile_module(const std::string& module_path,
                                                                 DiagnosticEngine& diag);
    [[nodiscard]] InstantiateResult instantiate(const std::shared_ptr<CompiledModule>& compiled);
    [[nodiscard]] SourceRunResult run_source(std::string_view source, std::string_view filename);
    [[nodiscard]] EvalResult evaluate_in(const std::shared_ptr<CompiledModule>& compiled,
                                         ModuleRuntime& runtime);
    bool bind_checked_import(const ast::ImportDecl& import, TypeEnv& env, DiagnosticEngine& diag);
    [[nodiscard]] EvalResult bind_runtime_import(const ast::ImportDecl& import, Environment& env);
    bool unload(const std::string& module_path);
    void clear_session();

  private:
    friend class ModuleRuntime;

    void attach_runtime(const std::shared_ptr<ModuleRuntime>& runtime);
    [[nodiscard]] std::shared_ptr<CompiledModule>
    compile_parsed(std::shared_ptr<SourceManager> source, std::string module_path,
                   bool require_module_declaration, DiagnosticEngine& diag);
    [[nodiscard]] std::string cycle_message(const std::string& repeated) const;

    ModuleRegistry& _registry;
    const IntrinsicRegistry& _intrinsics;
    ExpansionObserver* _observer;
    std::shared_ptr<HostSession> _host;
    SharedExecutionLimits _limits;
    std::vector<std::string> _compile_stack;
    std::size_t _compiled_module_count{0};
    std::vector<std::shared_ptr<ModuleRuntime>> _owned_runtimes;
    std::vector<std::weak_ptr<ModuleRuntime>> _attached_runtimes;
    std::shared_ptr<ModuleRuntime> _standard_runtime;
    std::map<const Environment*, std::map<std::string, std::string>> _runtime_imports;
    std::string _checking_package_root;
    std::map<const Environment*, std::string> _runtime_package_roots;
};

} // namespace elysc
