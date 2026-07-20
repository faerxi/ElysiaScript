#pragma once

#include <expected>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace elysc::platform
{
struct FsError
{
    std::string operation;
    std::string message;
    int code{0};
    std::string path;
};

enum class FileKind
{
    Missing,
    Regular,
    Directory,
    Symlink,
    Other,
};

class SandboxFs
{
  public:
    ~SandboxFs();

    SandboxFs(const SandboxFs&) = delete;
    SandboxFs& operator=(const SandboxFs&) = delete;

    [[nodiscard]] static std::expected<std::shared_ptr<SandboxFs>, FsError>
    open(std::filesystem::path root, bool allow_outside_root = false);

    [[nodiscard]] std::expected<std::string, FsError> pwd() const;
    // Returns a caller-owned CLOEXEC descriptor. The caller must close it.
    [[nodiscard]] std::expected<int, FsError> duplicate_cwd_fd() const;
    [[nodiscard]] std::expected<FileKind, FsError> kind(std::string_view path) const;
    [[nodiscard]] std::expected<std::vector<std::string>, FsError>
    list(std::string_view path,
         std::size_t max_entries = std::numeric_limits<std::size_t>::max()) const;
    [[nodiscard]] std::expected<std::string, FsError>
    read_files(const std::vector<std::string>& paths,
               std::size_t max_bytes = std::numeric_limits<std::size_t>::max()) const;
    [[nodiscard]] std::expected<std::string, FsError> make_directory(std::string_view path,
                                                                     bool recursive);
    [[nodiscard]] std::expected<std::string, FsError> change_directory(std::string_view path);

  private:
    struct CwdSnapshot;
    struct PreparedPath;
    struct ResolvedPath;

    SandboxFs(int root_fd, int cwd_fd, std::string root_display, std::string root_path_prefix,
              bool allow_outside_root);

    [[nodiscard]] std::expected<CwdSnapshot, FsError> snapshot_cwd(std::string_view operation,
                                                                   std::string_view path) const;
    [[nodiscard]] std::expected<PreparedPath, FsError>
    prepare(std::string_view path, std::string_view operation,
            const CwdSnapshot* snapshot = nullptr) const;
    [[nodiscard]] std::expected<ResolvedPath, FsError>
    resolve_parent(std::string_view path, std::string_view operation,
                   const CwdSnapshot* snapshot = nullptr) const;

    int root_fd_{-1};
    // Lock order is change_mutex_ before cwd_mutex_; no code acquires them in reverse.
    std::mutex change_mutex_;
    mutable std::mutex cwd_mutex_;
    int cwd_fd_{-1};
    std::vector<std::string> cwd_components_;
    std::string cwd_display_;
    bool cwd_is_ambient_{false};
    std::string root_display_;
    std::string root_path_prefix_;
    bool allow_outside_root_{false};
};
} // namespace elysc::platform
