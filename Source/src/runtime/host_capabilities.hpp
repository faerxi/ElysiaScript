#pragma once

#include "platform/process.hpp"
#include "platform/sandbox_fs.hpp"
#include "runtime/execution_limits.hpp"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace elysc
{
struct HostCapabilities
{
    bool allow_shell{false};
    bool allow_environment{false};
    bool allow_fs_outside_root{false};
    std::size_t stdout_limit{ExecutionLimits::default_process_stdout_bytes};
    std::size_t stderr_limit{ExecutionLimits::default_process_stderr_bytes};
};

struct HostError
{
    std::string message;
    int code{0};
    std::string path;
};

class HostSession
{
  public:
    // When environment access is enabled, creation snapshots the process
    // environment. The embedding host must keep its process environment stable
    // during this call; portable POSIX cannot synchronize external setenv calls.
    [[nodiscard]] static std::expected<std::shared_ptr<HostSession>, platform::FsError>
    create(HostCapabilities capabilities, std::filesystem::path root);
    [[nodiscard]] static std::shared_ptr<HostSession> deny_all();

    [[nodiscard]] HostCapabilities capabilities() const noexcept;
    [[nodiscard]] std::shared_ptr<platform::SandboxFs> filesystem() const noexcept;
    [[nodiscard]] std::expected<platform::ProcessResult, HostError>
    run_shell(std::string command) const;
    [[nodiscard]] std::expected<std::optional<std::string>, HostError>
    environment(std::string_view name) const;

  private:
    HostSession(HostCapabilities capabilities, std::shared_ptr<platform::SandboxFs> filesystem,
                std::map<std::string, std::string> environment);

    const HostCapabilities capabilities_;
    const std::shared_ptr<platform::SandboxFs> filesystem_;
    const std::map<std::string, std::string> environment_;
};
} // namespace elysc
