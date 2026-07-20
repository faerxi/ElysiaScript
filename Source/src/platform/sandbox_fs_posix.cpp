#include "platform/sandbox_fs.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace elysc::platform
{
namespace
{
class UniqueFd
{
  public:
    UniqueFd() = default;
    explicit UniqueFd(int fd) : fd_{fd} {}
    ~UniqueFd()
    {
        if (fd_ >= 0)
        {
            close(fd_);
        }
    }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    UniqueFd(UniqueFd&& other) noexcept : fd_{std::exchange(other.fd_, -1)} {}
    UniqueFd& operator=(UniqueFd&& other) noexcept
    {
        if (this != &other)
        {
            reset(std::exchange(other.fd_, -1));
        }
        return *this;
    }

    [[nodiscard]] int get() const { return fd_; }
    [[nodiscard]] int release() { return std::exchange(fd_, -1); }
    void reset(int fd = -1)
    {
        if (fd_ >= 0)
        {
            close(fd_);
        }
        fd_ = fd;
    }

  private:
    int fd_{-1};
};

struct ParsedPath
{
    bool absolute{false};
    std::vector<std::string> components;
};

FsError fs_error(std::string_view operation, std::string_view path, int error,
                 std::string_view detail = {})
{
    std::string message;
    if (!detail.empty())
    {
        message = std::string{detail};
    }
    else
    {
        message = std::error_code{error, std::generic_category()}.message();
    }
    return {
        .operation = std::string{operation},
        .message = std::string{operation} + ": " + message,
        .code = error,
        .path = std::string{path},
    };
}

std::expected<ParsedPath, FsError> parse_path(std::string_view path, std::string_view operation)
{
    if (path.find('\0') != std::string_view::npos)
    {
        return std::unexpected(fs_error(operation, path, EINVAL, "path contains a null byte"));
    }

    ParsedPath result{.absolute = path.starts_with('/'), .components = {}};
    std::size_t begin = 0;
    while (begin < path.size())
    {
        while (begin < path.size() && path[begin] == '/')
        {
            ++begin;
        }
        const std::size_t end = path.find('/', begin);
        const std::string_view component =
            path.substr(begin, end == std::string_view::npos ? path.size() - begin : end - begin);
        if (component == "..")
        {
            return std::unexpected(
                fs_error(operation, path, EPERM, "parent traversal is not allowed"));
        }
        if (!component.empty() && component != ".")
        {
            result.components.emplace_back(component);
        }
        if (end == std::string_view::npos)
        {
            break;
        }
        begin = end + 1;
    }
    return result;
}

std::expected<UniqueFd, FsError> duplicate_fd(int fd, std::string_view operation,
                                              std::string_view path)
{
    const int duplicate = fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    if (duplicate < 0)
    {
        return std::unexpected(fs_error(operation, path, errno));
    }
    return UniqueFd{duplicate};
}

std::string append_components(std::string base, const std::vector<std::string>& components)
{
    for (const auto& component : components)
    {
        if (base.empty() || base.back() != '/')
        {
            base.push_back('/');
        }
        base += component;
    }
    return base.empty() ? "/" : base;
}

bool component_prefix(const std::vector<std::string>& prefix, const std::vector<std::string>& path)
{
    return path.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), path.begin());
}

std::expected<UniqueFd, FsError> open_directory_at(int parent, std::string_view name,
                                                   std::string_view operation,
                                                   std::string_view attempted_path)
{
    const std::string component{name};
    int descriptor = -1;
    do
    {
        descriptor =
            openat(parent, component.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    } while (descriptor < 0 && errno == EINTR);
    if (descriptor < 0)
    {
        int error = errno;
        if (error == ENOTDIR)
        {
            struct stat status{};
            if (fstatat(parent, component.c_str(), &status, AT_SYMLINK_NOFOLLOW) == 0 &&
                S_ISLNK(status.st_mode))
            {
                error = ELOOP;
            }
        }
        return std::unexpected(fs_error(operation, attempted_path, error));
    }
    return UniqueFd{descriptor};
}
} // namespace

struct SandboxFs::CwdSnapshot
{
    UniqueFd descriptor;
    std::vector<std::string> components;
    std::string display;
    bool ambient{false};
};

struct SandboxFs::PreparedPath
{
    UniqueFd base;
    std::vector<std::string> components;
    std::vector<std::string> logical_components;
    std::string display;
    bool ambient{false};
    bool explicitly_absolute{false};
};

struct SandboxFs::ResolvedPath
{
    UniqueFd parent;
    std::string final_component;
    std::string display;
    std::vector<std::string> logical_components;
    bool ambient{false};
    bool ambient_absolute{false};
};

SandboxFs::SandboxFs(int root_fd, int cwd_fd, std::string root_display,
                     std::string root_path_prefix, bool allow_outside_root)
    : root_fd_{root_fd}, cwd_fd_{cwd_fd}, cwd_display_{root_display},
      root_display_{std::move(root_display)}, root_path_prefix_{std::move(root_path_prefix)},
      allow_outside_root_{allow_outside_root}
{
}

SandboxFs::~SandboxFs()
{
    if (cwd_fd_ >= 0)
    {
        close(cwd_fd_);
    }
    if (root_fd_ >= 0)
    {
        close(root_fd_);
    }
}

std::expected<std::shared_ptr<SandboxFs>, FsError> SandboxFs::open(std::filesystem::path root,
                                                                   bool allow_outside_root)
{
    const std::string attempted_path = root.string();

    UniqueFd root_fd;
    int descriptor = -1;
    do
    {
        // Root aliases are accepted intentionally; root-bound operations never reopen this path.
        descriptor = ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    } while (descriptor < 0 && errno == EINTR);
    if (descriptor < 0)
    {
        return std::unexpected(fs_error("open root", attempted_path, errno));
    }
    root_fd.reset(descriptor);

    struct stat opened_status{};
    if (fstat(root_fd.get(), &opened_status) != 0)
    {
        return std::unexpected(fs_error("verify root", attempted_path, errno));
    }

    std::error_code absolute_error;
    const auto absolute_root = std::filesystem::absolute(root, absolute_error).lexically_normal();
    if (absolute_error)
    {
        return std::unexpected(fs_error("resolve root path", attempted_path, absolute_error.value(),
                                        absolute_error.message()));
    }
    std::error_code canonical_error;
    const auto canonical_root = std::filesystem::canonical(absolute_root, canonical_error);
    if (canonical_error)
    {
        return std::unexpected(fs_error("canonicalize root", attempted_path,
                                        canonical_error.value(), canonical_error.message()));
    }

    struct stat display_status{};
    if (::stat(canonical_root.c_str(), &display_status) != 0)
    {
        return std::unexpected(fs_error("verify root display", attempted_path, errno));
    }
    if (opened_status.st_dev != display_status.st_dev ||
        opened_status.st_ino != display_status.st_ino)
    {
        return std::unexpected(
            fs_error("verify root display", attempted_path, ESTALE,
                     "canonical root changed while opening"));
    }
    struct stat path_status{};
    if (::stat(absolute_root.c_str(), &path_status) != 0)
    {
        return std::unexpected(fs_error("verify root", attempted_path, errno));
    }
    if (opened_status.st_dev != path_status.st_dev || opened_status.st_ino != path_status.st_ino)
    {
        return std::unexpected(
            fs_error("verify root", attempted_path, ESTALE, "root changed while opening"));
    }

    auto cwd_fd = duplicate_fd(root_fd.get(), "duplicate root", attempted_path);
    if (!cwd_fd)
    {
        return std::unexpected(std::move(cwd_fd.error()));
    }

    return std::shared_ptr<SandboxFs>{new SandboxFs{root_fd.release(), cwd_fd->release(),
                                                    canonical_root.string(), absolute_root.string(),
                                                    allow_outside_root}};
}

std::expected<std::string, FsError> SandboxFs::pwd() const
{
    std::lock_guard lock{cwd_mutex_};
    return cwd_display_;
}

std::expected<int, FsError> SandboxFs::duplicate_cwd_fd() const
{
    std::lock_guard lock{cwd_mutex_};
    auto descriptor = duplicate_fd(cwd_fd_, "duplicate cwd", cwd_display_);
    if (!descriptor)
    {
        return std::unexpected(std::move(descriptor.error()));
    }
    return descriptor->release();
}

std::expected<SandboxFs::CwdSnapshot, FsError> SandboxFs::snapshot_cwd(std::string_view operation,
                                                                       std::string_view path) const
{
    std::lock_guard lock{cwd_mutex_};
    auto descriptor = duplicate_fd(cwd_fd_, operation, path);
    if (!descriptor)
    {
        return std::unexpected(std::move(descriptor.error()));
    }
    return CwdSnapshot{
        .descriptor = std::move(*descriptor),
        .components = cwd_components_,
        .display = cwd_display_,
        .ambient = cwd_is_ambient_,
    };
}

std::expected<SandboxFs::PreparedPath, FsError>
SandboxFs::prepare(std::string_view path, std::string_view operation,
                   const CwdSnapshot* snapshot) const
{
    auto parsed = parse_path(path, operation);
    if (!parsed)
    {
        return std::unexpected(std::move(parsed.error()));
    }

    if (!parsed->absolute)
    {
        if (snapshot != nullptr)
        {
            auto base = duplicate_fd(snapshot->descriptor.get(), operation, path);
            if (!base)
            {
                return std::unexpected(std::move(base.error()));
            }
            auto logical_components = snapshot->components;
            logical_components.insert(logical_components.end(), parsed->components.begin(),
                                      parsed->components.end());
            std::string display = append_components(snapshot->display, parsed->components);
            return PreparedPath{
                .base = std::move(*base),
                .components = std::move(parsed->components),
                .logical_components = std::move(logical_components),
                .display = std::move(display),
                .ambient = snapshot->ambient,
                .explicitly_absolute = false,
            };
        }

        std::lock_guard lock{cwd_mutex_};
        auto base = duplicate_fd(cwd_fd_, operation, path);
        if (!base)
        {
            return std::unexpected(std::move(base.error()));
        }
        auto logical_components = cwd_components_;
        logical_components.insert(logical_components.end(), parsed->components.begin(),
                                  parsed->components.end());
        std::string display = append_components(cwd_display_, parsed->components);
        return PreparedPath{
            .base = std::move(*base),
            .components = std::move(parsed->components),
            .logical_components = std::move(logical_components),
            .display = std::move(display),
            .ambient = cwd_is_ambient_,
            .explicitly_absolute = false,
        };
    }

    const auto root_parsed = parse_path(root_display_, operation);
    if (!root_parsed)
    {
        return std::unexpected(std::move(root_parsed.error()));
    }
    const auto root_prefix_parsed = parse_path(root_path_prefix_, operation);
    if (!root_prefix_parsed)
    {
        return std::unexpected(std::move(root_prefix_parsed.error()));
    }
    const ParsedPath* matched_root = nullptr;
    if (component_prefix(root_parsed->components, parsed->components))
    {
        matched_root = &*root_parsed;
    }
    if (component_prefix(root_prefix_parsed->components, parsed->components) &&
        (matched_root == nullptr ||
         root_prefix_parsed->components.size() > matched_root->components.size()))
    {
        matched_root = &*root_prefix_parsed;
    }
    if (matched_root != nullptr)
    {
        std::vector<std::string> relative_components{
            parsed->components.begin() +
                static_cast<std::ptrdiff_t>(matched_root->components.size()),
            parsed->components.end()};
        auto base = duplicate_fd(root_fd_, operation, path);
        if (!base)
        {
            return std::unexpected(std::move(base.error()));
        }
        return PreparedPath{
            .base = std::move(*base),
            .components = relative_components,
            .logical_components = relative_components,
            .display = append_components(root_display_, relative_components),
            .ambient = false,
            .explicitly_absolute = true,
        };
    }
    if (!allow_outside_root_)
    {
        return std::unexpected(fs_error(operation, path, EPERM, "absolute path is outside root"));
    }

    return PreparedPath{
        .base = UniqueFd{},
        .components = parsed->components,
        .logical_components = parsed->components,
        .display = append_components("/", parsed->components),
        .ambient = true,
        .explicitly_absolute = true,
    };
}

std::expected<SandboxFs::ResolvedPath, FsError>
SandboxFs::resolve_parent(std::string_view path, std::string_view operation,
                          const CwdSnapshot* snapshot) const
{
    auto prepared = prepare(path, operation, snapshot);
    if (!prepared)
    {
        return std::unexpected(std::move(prepared.error()));
    }

    if (prepared->ambient && prepared->explicitly_absolute)
    {
        return ResolvedPath{
            .parent = UniqueFd{},
            .final_component = {},
            .display = std::move(prepared->display),
            .logical_components = std::move(prepared->logical_components),
            .ambient = true,
            .ambient_absolute = true,
        };
    }

    UniqueFd current = std::move(prepared->base);
    const std::size_t parent_count =
        prepared->components.empty() ? 0 : prepared->components.size() - 1;
    for (std::size_t index = 0; index < parent_count; ++index)
    {
        auto next = open_directory_at(current.get(), prepared->components[index], operation, path);
        if (!next)
        {
            return std::unexpected(std::move(next.error()));
        }
        current = std::move(*next);
    }

    return ResolvedPath{
        .parent = std::move(current),
        .final_component = prepared->components.empty() ? "." : prepared->components.back(),
        .display = std::move(prepared->display),
        .logical_components = std::move(prepared->logical_components),
        .ambient = prepared->ambient,
        .ambient_absolute = false,
    };
}

std::expected<FileKind, FsError> SandboxFs::kind(std::string_view path) const
{
    auto resolved = resolve_parent(path, "kind");
    if (!resolved)
    {
        if (resolved.error().code == ENOENT || resolved.error().code == ENOTDIR)
        {
            return FileKind::Missing;
        }
        return std::unexpected(std::move(resolved.error()));
    }

    struct stat status{};
    const int status_result =
        resolved->ambient_absolute
            ? ::stat(resolved->display.c_str(), &status)
            : fstatat(resolved->parent.get(), resolved->final_component.c_str(), &status,
                      AT_SYMLINK_NOFOLLOW);
    if (status_result != 0)
    {
        if (errno == ENOENT || errno == ENOTDIR)
        {
            return FileKind::Missing;
        }
        return std::unexpected(fs_error("kind", path, errno));
    }
    if (S_ISREG(status.st_mode))
    {
        return FileKind::Regular;
    }
    if (S_ISDIR(status.st_mode))
    {
        return FileKind::Directory;
    }
    if (S_ISLNK(status.st_mode))
    {
        return FileKind::Symlink;
    }
    return FileKind::Other;
}

std::expected<std::vector<std::string>, FsError> SandboxFs::list(std::string_view path,
                                                                 std::size_t max_entries) const
{
    auto resolved = resolve_parent(path, "list");
    if (!resolved)
    {
        return std::unexpected(std::move(resolved.error()));
    }

    DIR* raw_directory = nullptr;
    if (resolved->ambient_absolute)
    {
        do
        {
            raw_directory = opendir(resolved->display.c_str());
        } while (raw_directory == nullptr && errno == EINTR);
        if (raw_directory == nullptr)
        {
            return std::unexpected(fs_error("list", path, errno));
        }
    }
    else
    {
        auto directory =
            open_directory_at(resolved->parent.get(), resolved->final_component, "list", path);
        if (!directory)
        {
            return std::unexpected(std::move(directory.error()));
        }
        const int directory_fd = directory->release();
        raw_directory = fdopendir(directory_fd);
        if (raw_directory == nullptr)
        {
            const int error = errno;
            close(directory_fd);
            return std::unexpected(fs_error("list", path, error));
        }
    }
    const std::unique_ptr<DIR, decltype(&closedir)> owned_directory{raw_directory, closedir};
    std::vector<std::string> entries;
    errno = 0;
    while (dirent* entry = readdir(owned_directory.get()))
    {
        const std::string_view name{entry->d_name};
        if (name != "." && name != "..")
        {
            if (entries.size() >= max_entries)
            {
                return std::unexpected(
                    fs_error("list", path, EFBIG, "directory entry limit exceeded"));
            }
            entries.emplace_back(name);
        }
        errno = 0;
    }
    if (errno != 0)
    {
        return std::unexpected(fs_error("list", path, errno));
    }
    std::ranges::sort(entries);
    return entries;
}

std::expected<std::string, FsError>
SandboxFs::read_files(const std::vector<std::string>& paths, std::size_t max_bytes) const
{
    const std::string_view admission_path = paths.empty() ? std::string_view{} : paths.front();
    auto cwd_snapshot = snapshot_cwd("read", admission_path);
    if (!cwd_snapshot)
    {
        return std::unexpected(std::move(cwd_snapshot.error()));
    }

    std::string output;
    std::array<char, 16384> buffer{};
    for (const auto& path : paths)
    {
        auto resolved = resolve_parent(path, "read", &*cwd_snapshot);
        if (!resolved)
        {
            return std::unexpected(std::move(resolved.error()));
        }

        UniqueFd file;
        int descriptor = -1;
        do
        {
            if (resolved->ambient_absolute)
            {
                descriptor = ::open(resolved->display.c_str(), O_RDONLY | O_CLOEXEC);
            }
            else
            {
                descriptor = openat(resolved->parent.get(), resolved->final_component.c_str(),
                                    O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
            }
        } while (descriptor < 0 && errno == EINTR);
        if (descriptor < 0)
        {
            return std::unexpected(fs_error("read", path, errno));
        }
        file.reset(descriptor);

        struct stat status{};
        if (fstat(file.get(), &status) != 0)
        {
            return std::unexpected(fs_error("read", path, errno));
        }
        if (!S_ISREG(status.st_mode))
        {
            return std::unexpected(fs_error("read", path, EINVAL, "path is not a regular file"));
        }
        if (status.st_size < 0 ||
            static_cast<std::uintmax_t>(status.st_size) > max_bytes - output.size())
        {
            return std::unexpected(fs_error("read", path, EFBIG, "content limit exceeded"));
        }

        while (true)
        {
            ssize_t count = -1;
            do
            {
                count = ::read(file.get(), buffer.data(), buffer.size());
            } while (count < 0 && errno == EINTR);
            if (count < 0)
            {
                return std::unexpected(fs_error("read", path, errno));
            }
            if (count == 0)
            {
                break;
            }
            const auto added = static_cast<std::size_t>(count);
            if (added > max_bytes - output.size())
            {
                return std::unexpected(fs_error("read", path, EFBIG, "content limit exceeded"));
            }
            output.append(buffer.data(), added);
        }
    }
    return output;
}

std::expected<std::string, FsError> SandboxFs::make_directory(std::string_view path, bool recursive)
{
    if (!recursive)
    {
        auto resolved = resolve_parent(path, "mkdir");
        if (!resolved)
        {
            return std::unexpected(std::move(resolved.error()));
        }
        const int mkdir_result =
            resolved->ambient_absolute
                ? ::mkdir(resolved->display.c_str(), 0777)
                : mkdirat(resolved->parent.get(), resolved->final_component.c_str(), 0777);
        if (mkdir_result != 0)
        {
            return std::unexpected(fs_error("mkdir", path, errno));
        }
        return resolved->display;
    }

    auto prepared = prepare(path, "mkdir");
    if (!prepared)
    {
        return std::unexpected(std::move(prepared.error()));
    }
    if (prepared->ambient && prepared->explicitly_absolute)
    {
        std::error_code error;
        std::filesystem::create_directories(prepared->display, error);
        if (error)
        {
            return std::unexpected(
                fs_error("mkdir", path, error.value(), error.message()));
        }
        if (!std::filesystem::is_directory(prepared->display, error))
        {
            if (error)
            {
                return std::unexpected(
                    fs_error("mkdir", path, error.value(), error.message()));
            }
            return std::unexpected(
                fs_error("mkdir", path, ENOTDIR, "existing path is not a directory"));
        }
        return prepared->display;
    }

    UniqueFd current = std::move(prepared->base);
    for (const auto& component : prepared->components)
    {
        if (mkdirat(current.get(), component.c_str(), 0777) != 0 && errno != EEXIST)
        {
            return std::unexpected(fs_error("mkdir", path, errno));
        }

        struct stat status{};
        if (fstatat(current.get(), component.c_str(), &status, AT_SYMLINK_NOFOLLOW) != 0)
        {
            return std::unexpected(fs_error("mkdir", path, errno));
        }
        if (!S_ISDIR(status.st_mode))
        {
            return std::unexpected(
                fs_error("mkdir", path, ENOTDIR, "existing path is not a directory"));
        }
        auto next = open_directory_at(current.get(), component, "mkdir", path);
        if (!next)
        {
            return std::unexpected(std::move(next.error()));
        }
        current = std::move(*next);
    }
    return prepared->display;
}

std::expected<std::string, FsError> SandboxFs::change_directory(std::string_view path)
{
    std::lock_guard change_lock{change_mutex_};
    auto resolved = resolve_parent(path, "chdir");
    if (!resolved)
    {
        return std::unexpected(std::move(resolved.error()));
    }

    UniqueFd target;
    if (resolved->ambient_absolute)
    {
        int descriptor = -1;
        do
        {
            descriptor =
                ::open(resolved->display.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        } while (descriptor < 0 && errno == EINTR);
        if (descriptor < 0)
        {
            return std::unexpected(fs_error("chdir", path, errno));
        }
        target.reset(descriptor);
    }
    else
    {
        auto opened =
            open_directory_at(resolved->parent.get(), resolved->final_component, "chdir", path);
        if (!opened)
        {
            return std::unexpected(std::move(opened.error()));
        }
        target = std::move(*opened);
    }

    std::lock_guard lock{cwd_mutex_};
    std::string previous = cwd_display_;
    const int old_cwd = cwd_fd_;
    cwd_fd_ = target.release();
    cwd_components_ = std::move(resolved->logical_components);
    cwd_display_ = std::move(resolved->display);
    cwd_is_ambient_ = resolved->ambient;
    close(old_cwd);
    return previous;
}
} // namespace elysc::platform
