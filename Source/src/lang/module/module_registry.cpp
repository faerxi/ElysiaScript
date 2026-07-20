#include "module_registry.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace elysc
{

namespace fs = std::filesystem;

struct ModuleLoadTicketState
{
    std::promise<std::shared_ptr<const ModuleSnapshot>> completion;
    std::shared_future<std::shared_ptr<const ModuleSnapshot>> future;
    bool completed{false};

    ModuleLoadTicketState() : future{completion.get_future().share()} {}
};

static std::shared_ptr<const ModuleSnapshot>
make_module_snapshot(const ModuleRegistry::ModuleInfo& info)
{
    return std::make_shared<const ModuleSnapshot>(
        ModuleSnapshot{.path = info.path,
                       .state = info.state,
                       .exports = info.exports,
                       .internals = info.internals,
                       .export_types = info.export_types,
                       .internal_types = info.internal_types,
                       .package = PackageContext{.root = info.package_root,
                                                 .name = info.package_name,
                                                 .version = info.package_version},
                       .failure = info.failure});
}

static std::shared_ptr<const ModuleSnapshot> make_absent_snapshot(std::string path)
{
    ModuleSnapshot snapshot;
    snapshot.path = std::move(path);
    snapshot.state = ModuleState::Absent;
    return std::make_shared<const ModuleSnapshot>(std::move(snapshot));
}

static void complete_ticket(const std::shared_ptr<ModuleLoadTicketState>& ticket,
                            std::shared_ptr<const ModuleSnapshot> snapshot)
{
    if (!ticket || ticket->completed)
    {
        return;
    }
    ticket->completed = true;
    ticket->completion.set_value(std::move(snapshot));
}

static ModuleLoadTicket ready_ticket(std::shared_ptr<const ModuleSnapshot> snapshot)
{
    auto state = std::make_shared<ModuleLoadTicketState>();
    complete_ticket(state, std::move(snapshot));
    return ModuleLoadTicket{std::move(state), false};
}

static void detach_loaded_runtime(ModuleRegistry::ModuleInfo& info)
{
    info.runtime.reset();
    info.env.reset();
    info.loaded = false;
    info.loading = false;
    info.state = info.compiled ? ModuleState::Compiled : ModuleState::Absent;
    complete_ticket(info.instantiate_ticket, make_module_snapshot(info));
}

ModuleLoadTicket::ModuleLoadTicket(std::shared_ptr<ModuleLoadTicketState> state, bool leader)
    : _state{std::move(state)}, _leader{leader}
{
}

std::shared_future<std::shared_ptr<const ModuleSnapshot>> ModuleLoadTicket::future() const
{
    return _state ? _state->future : std::shared_future<std::shared_ptr<const ModuleSnapshot>>{};
}

std::shared_ptr<const ModuleSnapshot> ModuleLoadTicket::wait() const
{
    return _state ? _state->future.get() : nullptr;
}

static std::string normalize_path(const fs::path& path)
{
    std::error_code ec;
    auto canonical = fs::weakly_canonical(path, ec);
    if (!ec) return canonical.string();
    return fs::absolute(path).lexically_normal().string();
}

static std::string trim(std::string_view text)
{
    std::size_t first = 0;
    while (first < text.size() && std::isspace(static_cast<unsigned char>(text[first]))) ++first;
    std::size_t last = text.size();
    while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) --last;
    return std::string{text.substr(first, last - first)};
}

static bool is_package_name(std::string_view name)
{
    if (name.empty() || name.front() == '.' || name.back() == '.') return false;
    bool previous_dot = false;
    for (char ch : name)
    {
        if (ch == '.')
        {
            if (previous_dot) return false;
            previous_dot = true;
            continue;
        }
        previous_dot = false;
        if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_')) return false;
    }
    return true;
}

static std::optional<std::string> parse_manifest_value(std::string rest)
{
    rest = trim(rest);
    if (!rest.empty() && rest.front() == '=') rest = trim(std::string_view{rest}.substr(1));
    if (rest.empty()) return std::nullopt;
    if (rest.front() == '"')
    {
        if (rest.size() < 2 || rest.back() != '"') return std::nullopt;
        return rest.substr(1, rest.size() - 2);
    }
    return rest;
}

static bool parse_package_manifest_file(const fs::path& manifest_path,
                                        ModuleRegistry::PackageInfo& info, std::string* error,
                                        SharedExecutionLimits limits)
{
    auto active_limits = limits ? std::move(limits) : default_execution_limits();
    std::error_code size_error;
    if (auto size = fs::file_size(manifest_path, size_error);
        !size_error && size > active_limits->source_bytes)
    {
        if (error)
        {
            *error = "package manifest '" + manifest_path.string() + "' exceeds source byte limit";
        }
        return false;
    }

    std::ifstream in{manifest_path};
    if (!in)
    {
        if (error) *error = "cannot read package manifest '" + manifest_path.string() + "'";
        return false;
    }

    std::string line;
    bool saw_content = false;
    std::size_t line_no = 0;
    std::size_t bytes_read = 0;
    while (std::getline(in, line))
    {
        ++line_no;
        if (line.size() > active_limits->line_bytes ||
            line.size() > active_limits->source_bytes - bytes_read)
        {
            if (error)
            {
                *error =
                    "package manifest '" + manifest_path.string() + "' exceeds source byte limit";
            }
            return false;
        }
        bytes_read += line.size();
        if (auto comment = line.find("//"); comment != std::string::npos)
        {
            line.erase(comment);
        }
        line = trim(line);
        if (line.empty()) continue;
        saw_content = true;

        std::istringstream words{line};
        std::string key;
        words >> key;
        std::string rest;
        std::getline(words, rest);
        auto value = parse_manifest_value(rest);
        if (!value)
        {
            if (error)
            {
                *error = "malformed package manifest '" + manifest_path.string() + "' at line " +
                         std::to_string(line_no);
            }
            return false;
        }
        if (key == "package")
        {
            if (!info.name.empty())
            {
                if (error)
                    *error = "duplicate package declaration in '" + manifest_path.string() + "'";
                return false;
            }
            if (!is_package_name(*value))
            {
                if (error)
                {
                    *error =
                        "invalid package name '" + *value + "' in '" + manifest_path.string() + "'";
                }
                return false;
            }
            info.name = std::move(*value);
        }
        else if (key == "version")
        {
            if (!info.version.empty())
            {
                if (error) *error = "duplicate package version in '" + manifest_path.string() + "'";
                return false;
            }
            info.version = std::move(*value);
        }
        else
        {
            if (error)
            {
                *error = "unknown package manifest field '" + key + "' in '" +
                         manifest_path.string() + "'";
            }
            return false;
        }
    }
    if (saw_content && info.name.empty())
    {
        if (error)
            *error =
                "package manifest '" + manifest_path.string() + "' must declare package <name>";
        return false;
    }
    return true;
}

ModuleRegistry::~ModuleRegistry()
{
    std::vector<std::shared_ptr<ModuleRuntime>> runtimes;
    std::vector<std::shared_ptr<Environment>> environments;
    {
        std::scoped_lock lock(_mutex);
        for (auto& [_, info] : _modules)
        {
            if (info.runtime)
            {
                runtimes.push_back(std::move(info.runtime));
            }
            if (info.env)
            {
                environments.push_back(std::move(info.env));
            }
        }
    }
    runtimes.clear();
    environments.clear();
}

void ModuleRegistry::add_search_path(std::string dir)
{
    std::scoped_lock lock(_mutex);
    _search_paths.push_back(std::move(dir));
}

std::vector<std::string> ModuleRegistry::search_paths() const
{
    std::scoped_lock lock(_mutex);
    return _search_paths;
}

void ModuleRegistry::register_module(std::string path, std::shared_ptr<Environment> env,
                                     std::set<std::string> exports, std::set<std::string> internals,
                                     std::string package_root, std::string package_name,
                                     std::string package_version)
{
    std::scoped_lock lock(_mutex);
    auto& info = _modules[path];
    info.path = path;
    info.env = std::move(env);
    info.exports = std::move(exports);
    info.internals = std::move(internals);
    info.package_root = package_root.empty() ? std::string{} : normalize_path(package_root);
    info.package_name = std::move(package_name);
    info.package_version = std::move(package_version);
    info.state = ModuleState::Loaded;
    info.loaded = true;
    info.loading = false;
    complete_ticket(info.compile_ticket, make_module_snapshot(info));
    complete_ticket(info.instantiate_ticket, make_module_snapshot(info));
}

void ModuleRegistry::register_module_exports(
    std::string path, std::set<std::string> exports,
    std::unordered_map<std::string, TypeInfo> export_types, std::set<std::string> internals,
    std::unordered_map<std::string, TypeInfo> internal_types, std::string package_root,
    std::string package_name, std::string package_version)
{
    std::scoped_lock lock(_mutex);
    auto& info = _modules[path];
    info.path = path;
    info.exports = std::move(exports);
    info.internals = std::move(internals);
    info.export_types = std::move(export_types);
    info.internal_types = std::move(internal_types);
    info.package_root = package_root.empty() ? std::string{} : normalize_path(package_root);
    info.package_name = std::move(package_name);
    info.package_version = std::move(package_version);
    if (info.state == ModuleState::Compiling)
    {
        info.state = ModuleState::Compiled;
    }
    info.loading = false;
    complete_ticket(info.compile_ticket, make_module_snapshot(info));
}

std::optional<ModuleSnapshot> ModuleRegistry::snapshot(const std::string& path) const
{
    std::scoped_lock lock(_mutex);
    auto found = _modules.find(path);
    if (found == _modules.end())
    {
        return std::nullopt;
    }
    return *make_module_snapshot(found->second);
}

std::shared_ptr<CompiledModule> ModuleRegistry::compiled_artifact(const std::string& path) const
{
    std::scoped_lock lock(_mutex);
    auto found = _modules.find(path);
    return found == _modules.end() ? nullptr : found->second.compiled;
}

std::shared_ptr<ModuleRuntime> ModuleRegistry::runtime_artifact(const std::string& path) const
{
    std::scoped_lock lock(_mutex);
    auto found = _modules.find(path);
    return found == _modules.end() ? nullptr : found->second.runtime;
}

std::shared_ptr<Environment> ModuleRegistry::environment_artifact(const std::string& path) const
{
    std::scoped_lock lock(_mutex);
    auto found = _modules.find(path);
    return found == _modules.end() ? nullptr : found->second.env;
}

ModuleState ModuleRegistry::state(const std::string& path) const
{
    std::scoped_lock lock(_mutex);
    auto found = _modules.find(path);
    return found == _modules.end() ? ModuleState::Absent : found->second.state;
}

bool ModuleRegistry::begin_compile(const std::string& path)
{
    return begin_compile_ticket(path).is_leader();
}

ModuleLoadTicket ModuleRegistry::begin_compile_ticket(const std::string& path)
{
    std::scoped_lock lock(_mutex);
    auto [found, inserted] = _modules.try_emplace(path);
    if (!inserted)
    {
        auto& existing = found->second;
        if (existing.state == ModuleState::Compiling)
        {
            if (!existing.compile_ticket)
            {
                existing.compile_ticket = std::make_shared<ModuleLoadTicketState>();
            }
            return ModuleLoadTicket{existing.compile_ticket, false};
        }
        if (existing.state == ModuleState::Absent ||
            (existing.state == ModuleState::Compiled && !existing.compiled))
        {
            existing.state = ModuleState::Compiling;
            existing.failure.clear();
            existing.loading = true;
            existing.loaded = false;
            existing.compile_ticket = std::make_shared<ModuleLoadTicketState>();
            return ModuleLoadTicket{existing.compile_ticket, true};
        }
        return ready_ticket(make_module_snapshot(existing));
    }
    auto& info = found->second;
    info.path = path;
    info.state = ModuleState::Compiling;
    info.failure.clear();
    info.loading = true;
    info.loaded = false;
    info.compile_ticket = std::make_shared<ModuleLoadTicketState>();
    return ModuleLoadTicket{info.compile_ticket, true};
}

bool ModuleRegistry::complete_compile(const std::string& path,
                                      std::shared_ptr<CompiledModule> compiled)
{
    if (!compiled)
    {
        return false;
    }
    std::scoped_lock lock(_mutex);
    auto found = _modules.find(path);
    if (found == _modules.end() || found->second.state != ModuleState::Compiling)
    {
        return false;
    }
    auto& info = found->second;
    info.compiled = std::move(compiled);
    info.exports = info.compiled->exports;
    info.internals = info.compiled->internals;
    info.export_types = info.compiled->export_types;
    info.internal_types = info.compiled->internal_types;
    info.package_root = info.compiled->package_root;
    info.package_name = info.compiled->package_name;
    info.package_version = info.compiled->package_version;
    info.runtime.reset();
    info.env.reset();
    info.state = ModuleState::Compiled;
    info.loading = false;
    info.loaded = false;
    complete_ticket(info.compile_ticket, make_module_snapshot(info));
    return true;
}

bool ModuleRegistry::begin_instantiate(const std::string& path)
{
    return begin_instantiate_ticket(path).is_leader();
}

ModuleLoadTicket ModuleRegistry::begin_instantiate_ticket(const std::string& path)
{
    std::scoped_lock lock(_mutex);
    auto found = _modules.find(path);
    if (found == _modules.end())
    {
        return ready_ticket(make_absent_snapshot(path));
    }
    auto& info = found->second;
    if (info.state == ModuleState::Loaded || info.state == ModuleState::Failed)
    {
        return ready_ticket(make_module_snapshot(info));
    }
    if (info.state == ModuleState::Instantiating)
    {
        if (!info.instantiate_ticket)
        {
            info.instantiate_ticket = std::make_shared<ModuleLoadTicketState>();
        }
        return ModuleLoadTicket{info.instantiate_ticket, false};
    }
    if (info.state != ModuleState::Compiled || !info.compiled)
    {
        return ready_ticket(make_module_snapshot(info));
    }
    info.state = ModuleState::Instantiating;
    info.instantiate_ticket = std::make_shared<ModuleLoadTicketState>();
    return ModuleLoadTicket{info.instantiate_ticket, true};
}

bool ModuleRegistry::complete_instantiate(const std::string& path,
                                          std::shared_ptr<ModuleRuntime> runtime,
                                          std::shared_ptr<Environment> env,
                                          std::set<std::string> exports,
                                          std::set<std::string> internals,
                                          std::unordered_map<std::string, TypeInfo> export_types,
                                          std::unordered_map<std::string, TypeInfo> internal_types)
{
    if (!runtime || !env)
    {
        return false;
    }
    std::scoped_lock lock(_mutex);
    auto found = _modules.find(path);
    if (found == _modules.end() || found->second.state != ModuleState::Instantiating)
    {
        return false;
    }
    auto& info = found->second;
    info.runtime = std::move(runtime);
    info.env = std::move(env);
    info.exports = std::move(exports);
    info.internals = std::move(internals);
    info.export_types = std::move(export_types);
    info.internal_types = std::move(internal_types);
    info.state = ModuleState::Loaded;
    info.loading = false;
    info.loaded = true;
    complete_ticket(info.instantiate_ticket, make_module_snapshot(info));
    return true;
}

void ModuleRegistry::fail(const std::string& path, std::string failure)
{
    std::shared_ptr<ModuleRuntime> runtime;
    std::shared_ptr<Environment> environment;
    {
        std::scoped_lock lock(_mutex);
        auto& info = _modules[path];
        info.path = path;
        runtime = std::move(info.runtime);
        environment = std::move(info.env);
        info.failure = std::move(failure);
        info.state = ModuleState::Failed;
        info.loading = false;
        info.loaded = false;
        auto snapshot = make_module_snapshot(info);
        complete_ticket(info.compile_ticket, snapshot);
        complete_ticket(info.instantiate_ticket, std::move(snapshot));
    }
}

std::shared_ptr<ModuleRuntime> ModuleRegistry::unload(const std::string& path)
{
    std::shared_ptr<ModuleRuntime> runtime;
    {
        std::scoped_lock lock(_mutex);
        auto found = _modules.find(path);
        if (found == _modules.end() || !found->second.runtime)
        {
            return nullptr;
        }
        runtime = found->second.runtime;
        for (auto& [_, info] : _modules)
        {
            if (info.runtime == runtime)
            {
                detach_loaded_runtime(info);
            }
        }
    }
    return runtime;
}

std::vector<std::shared_ptr<ModuleRuntime>> ModuleRegistry::clear_session()
{
    std::vector<std::shared_ptr<ModuleRuntime>> runtimes;
    {
        std::scoped_lock lock(_mutex);
        for (auto& [_, info] : _modules)
        {
            if (!info.runtime)
            {
                continue;
            }
            if (std::ranges::find(runtimes, info.runtime) == runtimes.end())
            {
                runtimes.push_back(info.runtime);
            }
            detach_loaded_runtime(info);
        }
    }
    return runtimes;
}

void ModuleRegistry::detach_runtime(const std::string& path, const ModuleRuntime* expected)
{
    std::shared_ptr<ModuleRuntime> runtime;
    std::shared_ptr<Environment> environment;
    {
        std::scoped_lock lock(_mutex);
        auto found = _modules.find(path);
        if (found == _modules.end() || found->second.runtime.get() != expected)
        {
            return;
        }
        auto& info = found->second;
        runtime = std::move(info.runtime);
        environment = std::move(info.env);
        detach_loaded_runtime(info);
    }
}

void ModuleRegistry::set_current(std::string path)
{
    std::scoped_lock lock(_mutex);
    _current = std::move(path);
}

std::string ModuleRegistry::current() const
{
    std::scoped_lock lock(_mutex);
    return _current;
}

bool ModuleRegistry::set_current_package_root(std::string root, std::string* error)
{
    std::string normalized = root.empty() ? std::string{} : normalize_path(root);
    auto package = package_info_for_root(normalized, error);
    if (!normalized.empty() && !package) return false;
    std::scoped_lock lock(_mutex);
    _current_package_root = std::move(normalized);
    _current_package_name = package ? package->name : std::string{};
    _current_package_version = package ? package->version : std::string{};
    return true;
}

bool ModuleRegistry::set_current_package_for_file(const std::string& file_path, std::string* error)
{
    auto package = package_info_for_file(file_path, error);
    if (!package)
    {
        std::scoped_lock lock(_mutex);
        _current_package_root.clear();
        _current_package_name.clear();
        _current_package_version.clear();
        return error == nullptr || error->empty();
    }
    std::scoped_lock lock(_mutex);
    _current_package_root = package->root;
    _current_package_name = package->name;
    _current_package_version = package->version;
    return true;
}

PackageContext ModuleRegistry::current_package() const
{
    std::scoped_lock lock(_mutex);
    return PackageContext{.root = _current_package_root,
                          .name = _current_package_name,
                          .version = _current_package_version};
}

std::string ModuleRegistry::current_package_root() const
{
    std::scoped_lock lock(_mutex);
    return _current_package_root;
}

std::string ModuleRegistry::current_package_name() const
{
    std::scoped_lock lock(_mutex);
    return _current_package_name;
}

std::string ModuleRegistry::package_root_for_file(const std::string& file_path)
{
    fs::path dir = fs::path{file_path}.parent_path();
    std::error_code ec;
    if (dir.empty()) dir = fs::current_path(ec);
    for (fs::path cur = fs::absolute(dir).lexically_normal(); !cur.empty(); cur = cur.parent_path())
    {
        if (fs::exists(cur / "package.lang")) return normalize_path(cur);
        if (cur == cur.root_path()) break;
    }
    return {};
}

std::optional<ModuleRegistry::PackageInfo>
ModuleRegistry::package_info_for_file(const std::string& file_path, std::string* error,
                                      SharedExecutionLimits limits)
{
    std::string root = package_root_for_file(file_path);
    if (root.empty())
    {
        if (error) error->clear();
        return std::nullopt;
    }
    return package_info_for_root(root, error, std::move(limits));
}

std::optional<ModuleRegistry::PackageInfo>
ModuleRegistry::package_info_for_root(const std::string& root, std::string* error,
                                      SharedExecutionLimits limits)
{
    if (error) error->clear();
    if (root.empty()) return std::nullopt;
    PackageInfo info;
    info.root = normalize_path(root);
    fs::path manifest = fs::path{info.root} / "package.lang";
    std::error_code ec;
    if (!fs::exists(manifest, ec)) return std::nullopt;
    if (!parse_package_manifest_file(manifest, info, error, std::move(limits))) return std::nullopt;
    return info;
}

std::vector<std::string> ModuleRegistry::resolve_candidates(const std::string& module_path) const
{
    // Convert "Foo.Bar.Baz" → "Foo/Bar/Baz"
    std::string rel = module_path;
    for (char& c : rel)
    {
        if (c == '.') c = '/';
    }
    // Try both PascalCase and lower-case variants
    std::string rel_lower = rel;
    for (char& c : rel_lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    std::vector<std::string> candidates;
    auto paths = search_paths();
    candidates.reserve(paths.size() * 2);

    for (const auto& base : paths)
    {
        fs::path dir{base};
        candidates.push_back((dir / (rel + ".ely")).string());
        candidates.push_back((dir / (rel_lower + ".ely")).string());
    }
    // Also try current directory
    candidates.push_back(rel + ".ely");
    candidates.push_back(rel_lower + ".ely");

    return candidates;
}

} // namespace elysc
