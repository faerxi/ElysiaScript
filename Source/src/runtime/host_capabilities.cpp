#include "runtime/host_capabilities.hpp"

#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <crt_externs.h>
#else
extern char** environ;
#endif

namespace elysc
{
namespace
{
class UniqueFd
{
  public:
    explicit UniqueFd(int descriptor) noexcept : descriptor_{descriptor} {}
    ~UniqueFd()
    {
        if (descriptor_ >= 0)
        {
            close(descriptor_);
        }
    }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    [[nodiscard]] int get() const noexcept { return descriptor_; }

  private:
    int descriptor_;
};

HostError map_error(const platform::FsError& error)
{
    return {
        .message = error.message,
        .code = error.code,
        .path = error.path,
    };
}

HostError map_error(const platform::ProcessError& error)
{
    return {
        .message = error.message,
        .code = error.code,
        .path = {},
    };
}

std::map<std::string, std::string> snapshot_environment()
{
#if defined(__APPLE__)
    char** entries = *_NSGetEnviron();
#else
    char** entries = environ;
#endif
    std::map<std::string, std::string> snapshot;
    if (entries == nullptr)
    {
        return snapshot;
    }
    for (; *entries != nullptr; ++entries)
    {
        const std::string_view entry{*entries};
        const std::size_t separator = entry.find('=');
        if (separator == 0 || separator == std::string_view::npos)
        {
            continue;
        }
        snapshot.emplace(entry.substr(0, separator), entry.substr(separator + 1));
    }
    return snapshot;
}
} // namespace

HostSession::HostSession(HostCapabilities capabilities,
                         std::shared_ptr<platform::SandboxFs> filesystem,
                         std::map<std::string, std::string> environment)
    : capabilities_{capabilities}, filesystem_{std::move(filesystem)},
      environment_{std::move(environment)}
{
}

std::expected<std::shared_ptr<HostSession>, platform::FsError>
HostSession::create(HostCapabilities capabilities, std::filesystem::path root)
{
    auto filesystem =
        platform::SandboxFs::open(std::move(root), capabilities.allow_fs_outside_root);
    if (!filesystem)
    {
        return std::unexpected(std::move(filesystem.error()));
    }
    auto environment = capabilities.allow_environment ? snapshot_environment()
                                                      : std::map<std::string, std::string>{};
    return std::shared_ptr<HostSession>{
        new HostSession{capabilities, std::move(*filesystem), std::move(environment)}};
}

std::shared_ptr<HostSession> HostSession::deny_all()
{
    return std::shared_ptr<HostSession>{new HostSession{HostCapabilities{}, nullptr, {}}};
}

HostCapabilities HostSession::capabilities() const noexcept
{
    return capabilities_;
}

std::shared_ptr<platform::SandboxFs> HostSession::filesystem() const noexcept
{
    return filesystem_;
}

std::expected<platform::ProcessResult, HostError> HostSession::run_shell(std::string command) const
{
    if (!capabilities_.allow_shell)
    {
        return std::unexpected(
            HostError{.message = "shell access denied", .code = EPERM, .path = {}});
    }
    if (!filesystem_)
    {
        return std::unexpected(
            HostError{.message = "filesystem root unavailable", .code = ENOENT, .path = {}});
    }

    auto cwd = filesystem_->duplicate_cwd_fd();
    if (!cwd)
    {
        return std::unexpected(map_error(cwd.error()));
    }
    const UniqueFd owned_cwd{*cwd};
    std::vector<std::string> child_environment;
    if (capabilities_.allow_environment)
    {
        child_environment.reserve(environment_.size());
        for (const auto& [name, value] : environment_)
        {
            child_environment.push_back(name + "=" + value);
        }
    }
    else
    {
        child_environment = {"LANG=C", "PATH=/usr/bin:/bin"};
    }
    auto result = platform::run_process({
        .command = std::move(command),
        .working_directory_fd = owned_cwd.get(),
        .stdout_limit = capabilities_.stdout_limit,
        .stderr_limit = capabilities_.stderr_limit,
        .environment = std::move(child_environment),
    });
    if (!result)
    {
        return std::unexpected(map_error(result.error()));
    }
    return std::move(*result);
}

std::expected<std::optional<std::string>, HostError>
HostSession::environment(std::string_view name) const
{
    if (!capabilities_.allow_environment)
    {
        return std::unexpected(
            HostError{.message = "environment access denied", .code = EPERM, .path = {}});
    }
    if (name.empty() || name.find('=') != std::string_view::npos ||
        name.find('\0') != std::string_view::npos)
    {
        return std::unexpected(HostError{
            .message = "invalid environment variable name",
            .code = EINVAL,
            .path = {},
        });
    }

    const auto found = environment_.find(std::string{name});
    if (found == environment_.end())
    {
        return std::optional<std::string>{};
    }
    return std::optional<std::string>{found->second};
}
} // namespace elysc
