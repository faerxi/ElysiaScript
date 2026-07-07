#include "module_registry.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace elysc
{

namespace fs = std::filesystem;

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
                                        ModuleRegistry::PackageInfo& info, std::string* error)
{
    std::ifstream in{manifest_path};
    if (!in)
    {
        if (error) *error = "cannot read package manifest '" + manifest_path.string() + "'";
        return false;
    }

    std::string line;
    bool saw_content = false;
    std::size_t line_no = 0;
    while (std::getline(in, line))
    {
        ++line_no;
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
    info.loaded = true;
    info.loading = false;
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
    info.loading = false;
}

ModuleRegistry::ModuleInfo* ModuleRegistry::reserve_module(std::string path)
{
    std::scoped_lock lock(_mutex);
    auto& info = _modules[path];
    info.path = std::move(path);
    info.loading = true;
    return &info;
}

ModuleRegistry::ModuleInfo* ModuleRegistry::find(const std::string& path)
{
    std::scoped_lock lock(_mutex);
    auto it = _modules.find(path);
    if (it != _modules.end()) return &it->second;
    return nullptr;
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
ModuleRegistry::package_info_for_file(const std::string& file_path, std::string* error)
{
    std::string root = package_root_for_file(file_path);
    if (root.empty())
    {
        if (error) error->clear();
        return std::nullopt;
    }
    return package_info_for_root(root, error);
}

std::optional<ModuleRegistry::PackageInfo>
ModuleRegistry::package_info_for_root(const std::string& root, std::string* error)
{
    if (error) error->clear();
    if (root.empty()) return std::nullopt;
    PackageInfo info;
    info.root = normalize_path(root);
    fs::path manifest = fs::path{info.root} / "package.lang";
    std::error_code ec;
    if (!fs::exists(manifest, ec)) return std::nullopt;
    if (!parse_package_manifest_file(manifest, info, error)) return std::nullopt;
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
