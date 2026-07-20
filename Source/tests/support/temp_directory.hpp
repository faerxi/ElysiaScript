#pragma once

#include <cerrno>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>

namespace elysc::test
{

class TempDirectory
{
  public:
    explicit TempDirectory(std::string_view label)
    {
        std::string pattern =
            (std::filesystem::temp_directory_path() / ("elysc_" + std::string{label} + "_XXXXXX"))
                .string();
        char* const created = mkdtemp(pattern.data());
        if (created == nullptr)
        {
            throw std::system_error{errno, std::generic_category(), "mkdtemp"};
        }
        root_ = created;
    }

    ~TempDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }

    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;

    [[nodiscard]] const std::filesystem::path& root() const { return root_; }
    [[nodiscard]] const std::filesystem::path& path() const { return root_; }

  private:
    std::filesystem::path root_;
};

} // namespace elysc::test
