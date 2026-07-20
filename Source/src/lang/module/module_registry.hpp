#pragma once

#include "lang/eval/environment.hpp"
#include "lang/module/module_loader.hpp"
#include "lang/types/type_info.hpp"
#include "runtime/execution_limits.hpp"

#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace elysc
{

class ModuleRuntime;
struct ModuleLoadTicketState;

enum class ModuleState
{
    Absent,
    Compiling,
    Compiled,
    Instantiating,
    Loaded,
    Failed,
};

struct PackageContext
{
    std::string root;
    std::string name;
    std::string version;

    [[nodiscard]] std::string identity() const { return name.empty() ? root : name; }
    friend bool operator==(const PackageContext&, const PackageContext&) = default;
};

struct ModuleSnapshot
{
    std::string path;
    ModuleState state{ModuleState::Absent};
    std::set<std::string> exports;
    std::set<std::string> internals;
    std::unordered_map<std::string, TypeInfo> export_types;
    std::unordered_map<std::string, TypeInfo> internal_types;
    PackageContext package;
    std::string failure;
};

class ModuleLoadTicket
{
  public:
    ModuleLoadTicket() = default;
    ModuleLoadTicket(std::shared_ptr<ModuleLoadTicketState> state, bool leader);

    [[nodiscard]] bool is_leader() const noexcept { return _leader; }
    [[nodiscard]] std::shared_future<std::shared_ptr<const ModuleSnapshot>> future() const;
    [[nodiscard]] std::shared_ptr<const ModuleSnapshot> wait() const;

  private:
    friend class ModuleRegistry;

    std::shared_ptr<ModuleLoadTicketState> _state;
    bool _leader{false};
};

/// Registry of loaded modules.  Shared between the TypeChecker and Evaluator.
///
/// Lifecycle:
///   1. Runner creates a `ModuleRegistry`, adds search paths.
///   2. Runner sets the registry on the `Evaluator` before evaluation.
///   3. When the evaluator encounters `ModuleDecl`, it calls `set_current()`.
///   4. When the evaluator encounters `ExportDecl`, it calls `mark_export()`.
///   5. When the evaluator encounters `ImportDecl`, it calls `load()` or
///      `find()` and copies exported names into the current environment.
class ModuleRegistry
{
  public:
    ~ModuleRegistry();

    struct PackageInfo
    {
        std::string root;
        std::string name;
        std::string version;

        [[nodiscard]] std::string identity() const { return name.empty() ? root : name; }
    };

    struct ModuleInfo
    {
        std::string path;                 ///< Dot-separated module path
        std::shared_ptr<Environment> env; ///< Top-level env of the loaded module
        std::set<std::string> exports;    ///< Names that were explicitly exported
        std::set<std::string> internals;  ///< Names visible within the same package
        std::unordered_map<std::string, TypeInfo> export_types;   ///< Static types of exports
        std::unordered_map<std::string, TypeInfo> internal_types; ///< Static types of internals
        std::string package_root;    ///< Directory containing package.lang, if any
        std::string package_name;    ///< Parsed package.lang package name, if declared
        std::string package_version; ///< Parsed package.lang version, if declared
        ModuleState state{ModuleState::Absent};
        std::shared_ptr<CompiledModule> compiled;
        std::shared_ptr<ModuleRuntime> runtime;
        std::shared_ptr<ModuleLoadTicketState> compile_ticket;
        std::shared_ptr<ModuleLoadTicketState> instantiate_ticket;
        std::string failure;
        bool loaded{false};
        bool loading{false}; ///< Cycle detection flag
    };

    // ── Search paths ─────────────────────────────────────────────────────────
    void add_search_path(std::string dir);
    [[nodiscard]] std::vector<std::string> search_paths() const;

    // ── Module registration ───────────────────────────────────────────────────
    /// Register an already-evaluated module.
    void register_module(std::string path, std::shared_ptr<Environment> env,
                         std::set<std::string> exports, std::set<std::string> internals = {},
                         std::string package_root = {}, std::string package_name = {},
                         std::string package_version = {});

    /// Register checker-discovered export metadata without marking the module evaluated.
    void register_module_exports(std::string path, std::set<std::string> exports,
                                 std::unordered_map<std::string, TypeInfo> export_types = {},
                                 std::set<std::string> internals = {},
                                 std::unordered_map<std::string, TypeInfo> internal_types = {},
                                 std::string package_root = {}, std::string package_name = {},
                                 std::string package_version = {});

    [[nodiscard]] std::optional<ModuleSnapshot> snapshot(const std::string& path) const;
    [[nodiscard]] std::shared_ptr<CompiledModule> compiled_artifact(const std::string& path) const;
    [[nodiscard]] std::shared_ptr<ModuleRuntime> runtime_artifact(const std::string& path) const;
    [[nodiscard]] std::shared_ptr<Environment> environment_artifact(const std::string& path) const;

    // ── Atomic two-phase lifecycle transitions ───────────────────────────────
    [[nodiscard]] ModuleState state(const std::string& path) const;
    [[nodiscard]] ModuleLoadTicket begin_compile_ticket(const std::string& path);
    bool begin_compile(const std::string& path);
    bool complete_compile(const std::string& path, std::shared_ptr<CompiledModule> compiled);
    [[nodiscard]] ModuleLoadTicket begin_instantiate_ticket(const std::string& path);
    bool begin_instantiate(const std::string& path);
    bool complete_instantiate(const std::string& path, std::shared_ptr<ModuleRuntime> runtime,
                              std::shared_ptr<Environment> env, std::set<std::string> exports,
                              std::set<std::string> internals,
                              std::unordered_map<std::string, TypeInfo> export_types,
                              std::unordered_map<std::string, TypeInfo> internal_types);
    void fail(const std::string& path, std::string failure);
    [[nodiscard]] std::shared_ptr<ModuleRuntime> unload(const std::string& path);
    [[nodiscard]] std::vector<std::shared_ptr<ModuleRuntime>> clear_session();
    void detach_runtime(const std::string& path, const ModuleRuntime* expected);

    // ── Current-module tracking (for export collection) ───────────────────────
    void set_current(std::string path);
    [[nodiscard]] std::string current() const;
    bool set_current_package_root(std::string root, std::string* error = nullptr);
    bool set_current_package_for_file(const std::string& file_path, std::string* error = nullptr);
    [[nodiscard]] PackageContext current_package() const;
    [[nodiscard]] std::string current_package_root() const;
    [[nodiscard]] std::string current_package_name() const;
    [[nodiscard]] static std::string package_root_for_file(const std::string& file_path);
    [[nodiscard]] static std::optional<PackageInfo>
    package_info_for_file(const std::string& file_path, std::string* error = nullptr,
                          SharedExecutionLimits limits = {});
    [[nodiscard]] static std::optional<PackageInfo>
    package_info_for_root(const std::string& root, std::string* error = nullptr,
                          SharedExecutionLimits limits = {});

    // ── Path resolution ───────────────────────────────────────────────────────
    /// Convert "Foo.Bar.Baz" → list of candidate filesystem paths in search dirs.
    [[nodiscard]] std::vector<std::string> resolve_candidates(const std::string& module_path) const;

  private:
    mutable std::mutex _mutex;
    std::map<std::string, ModuleInfo> _modules;
    std::vector<std::string> _search_paths;
    std::string _current;
    std::string _current_package_root;
    std::string _current_package_name;
    std::string _current_package_version;
};

} // namespace elysc
