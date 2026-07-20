#include "runtime/host_capabilities.hpp"
#include "runtime/execution_limits.hpp"
#include "support/temp_module_graph.hpp"

#include <array>
#include <cerrno>
#include <concepts>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <string>
#include <unistd.h>
#include <utility>

namespace
{
class FileDescriptorGuard
{
  public:
    explicit FileDescriptorGuard(int descriptor) : descriptor_{descriptor} {}
    ~FileDescriptorGuard()
    {
        if (descriptor_ >= 0)
        {
            close(descriptor_);
        }
    }

    FileDescriptorGuard(const FileDescriptorGuard&) = delete;
    FileDescriptorGuard& operator=(const FileDescriptorGuard&) = delete;

    [[nodiscard]] int get() const { return descriptor_; }

  private:
    int descriptor_;
};

class EnvironmentVariableGuard
{
  public:
    EnvironmentVariableGuard(std::string name, std::string value) : name_{std::move(name)}
    {
        if (const char* existing = std::getenv(name_.c_str()); existing != nullptr)
        {
            previous_ = existing;
        }
        EXPECT_EQ(setenv(name_.c_str(), value.c_str(), 1), 0);
    }

    ~EnvironmentVariableGuard()
    {
        if (previous_)
        {
            EXPECT_EQ(setenv(name_.c_str(), previous_->c_str(), 1), 0);
        }
        else
        {
            EXPECT_EQ(unsetenv(name_.c_str()), 0);
        }
    }

    EnvironmentVariableGuard(const EnvironmentVariableGuard&) = delete;
    EnvironmentVariableGuard& operator=(const EnvironmentVariableGuard&) = delete;

  private:
    std::string name_;
    std::optional<std::string> previous_;
};

std::shared_ptr<elysc::HostSession> rooted_session(const elysc::HostCapabilities& capabilities,
                                                   const std::filesystem::path& root)
{
    auto result = elysc::HostSession::create(capabilities, root);
    EXPECT_TRUE(result.has_value()) << (result ? "" : result.error().message);
    return result ? *result : nullptr;
}

std::array<int, 2> lowest_free_two(int source_descriptor)
{
    const int first = fcntl(source_descriptor, F_DUPFD_CLOEXEC, 0);
    const int second = fcntl(source_descriptor, F_DUPFD_CLOEXEC, 0);
    EXPECT_GE(first, 0);
    EXPECT_GE(second, 0);
    if (first >= 0)
    {
        EXPECT_EQ(close(first), 0);
    }
    if (second >= 0)
    {
        EXPECT_EQ(close(second), 0);
    }
    return {first, second};
}
} // namespace

TEST(HostCapabilities, DenyAllUsesSecureDefaults)
{
    static_assert(std::same_as<decltype(std::declval<const elysc::HostSession&>().capabilities()),
                               elysc::HostCapabilities>);
    static_assert(std::same_as<decltype(std::declval<const elysc::HostSession&>().filesystem()),
                               std::shared_ptr<elysc::platform::SandboxFs>>);
    constexpr auto default_stdout_limit =
        elysc::ExecutionLimits::default_process_stdout_bytes;
    constexpr auto default_stderr_limit =
        elysc::ExecutionLimits::default_process_stderr_bytes;
    const auto session = elysc::HostSession::deny_all();

    ASSERT_NE(session, nullptr);
    EXPECT_FALSE(session->capabilities().allow_shell);
    EXPECT_FALSE(session->capabilities().allow_environment);
    EXPECT_FALSE(session->capabilities().allow_fs_outside_root);
    EXPECT_EQ(session->capabilities().stdout_limit, default_stdout_limit);
    EXPECT_EQ(session->capabilities().stderr_limit, default_stderr_limit);
    EXPECT_EQ(session->filesystem(), nullptr);

    const auto shell = session->run_shell("printf forbidden");
    ASSERT_FALSE(shell.has_value());
    EXPECT_EQ(shell.error().message, "shell access denied");

    const auto environment = session->environment("PATH");
    ASSERT_FALSE(environment.has_value());
    EXPECT_EQ(environment.error().message, "environment access denied");
}

TEST(HostCapabilities, ShellUsesEachSessionsLogicalWorkingDirectory)
{
    elysc::test::TempModuleGraph files{"host_shell_cwd"};
    std::filesystem::create_directories(files.root() / "first");
    std::filesystem::create_directories(files.root() / "second");
    const auto first = rooted_session({.allow_shell = true}, files.root());
    const auto second = rooted_session({.allow_shell = true}, files.root());
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);

    const auto allowed = first->run_shell("printf allowed");
    ASSERT_TRUE(allowed.has_value()) << allowed.error().message;
    EXPECT_EQ(allowed->stdout_text, "allowed");

    ASSERT_TRUE(first->filesystem()->change_directory("first").has_value());
    const auto first_pwd = first->run_shell("pwd");
    const auto unchanged_pwd = second->run_shell("pwd");
    ASSERT_TRUE(first_pwd.has_value()) << first_pwd.error().message;
    ASSERT_TRUE(unchanged_pwd.has_value()) << unchanged_pwd.error().message;
    EXPECT_EQ(first_pwd->stdout_text,
              std::filesystem::canonical(files.root() / "first").string() + "\n");
    EXPECT_EQ(unchanged_pwd->stdout_text, std::filesystem::canonical(files.root()).string() + "\n");

    EXPECT_FALSE(first->filesystem()->change_directory("../second").has_value());
    ASSERT_TRUE(
        first->filesystem()->change_directory((files.root() / "second").string()).has_value());
    const auto second_pwd = first->run_shell("pwd");
    ASSERT_TRUE(second_pwd.has_value()) << second_pwd.error().message;
    EXPECT_EQ(second_pwd->stdout_text,
              std::filesystem::canonical(files.root() / "second").string() + "\n");
}

TEST(HostCapabilities, EnvironmentGrantReadsPresentAndMissingVariables)
{
    const std::string variable = "ELYSC_HOST_CAP_TEST_" + std::to_string(getpid());
    const std::string removed_variable = variable + "_REMOVED";
    EnvironmentVariableGuard variable_guard{variable, "unique-value"};
    EnvironmentVariableGuard removed_variable_guard{removed_variable, "captured-value"};
    elysc::test::TempModuleGraph files{"host_environment"};
    const auto allowed = rooted_session({.allow_environment = true}, files.root());
    const auto denied = elysc::HostSession::deny_all();
    ASSERT_NE(allowed, nullptr);
    ASSERT_EQ(setenv(variable.c_str(), "later-value", 1), 0);
    ASSERT_EQ(unsetenv(removed_variable.c_str()), 0);

    const auto present = allowed->environment(variable);
    ASSERT_TRUE(present.has_value()) << present.error().message;
    ASSERT_TRUE(present->has_value());
    EXPECT_EQ(**present, "unique-value");
    const auto removed = allowed->environment(removed_variable);
    ASSERT_TRUE(removed.has_value()) << removed.error().message;
    ASSERT_TRUE(removed->has_value());
    EXPECT_EQ(**removed, "captured-value");

    const auto missing = allowed->environment(variable + "_MISSING");
    ASSERT_TRUE(missing.has_value()) << missing.error().message;
    EXPECT_FALSE(missing->has_value());

    const auto denied_result = denied->environment(variable);
    ASSERT_FALSE(denied_result.has_value());
    EXPECT_EQ(denied_result.error().message, "environment access denied");

    for (const std::string& invalid_name :
         {std::string{}, std::string{"BAD=NAME"}, std::string{"BAD\0NAME", 8}})
    {
        const auto invalid = allowed->environment(invalid_name);
        EXPECT_FALSE(invalid.has_value()) << invalid_name;
        if (!invalid)
        {
            EXPECT_EQ(invalid.error().code, EINVAL);
        }
    }
}

TEST(HostCapabilities, ShellEnvironmentRequiresExplicitEnvironmentGrant)
{
    EnvironmentVariableGuard secret{"ELYSC_CHILD_SECRET", "session-secret"};
    elysc::test::TempModuleGraph files{"shell_environment"};
    elysc::HostCapabilities shell_only;
    shell_only.allow_shell = true;
    const auto restricted = rooted_session(shell_only, files.root());
    ASSERT_NE(restricted, nullptr);

    auto restricted_result =
        restricted->run_shell("printf '%s:%s' \"${ELYSC_CHILD_SECRET-unset}\" \"$PATH\"");

    ASSERT_TRUE(restricted_result.has_value());
    EXPECT_EQ(restricted_result->stdout_text, "unset:/usr/bin:/bin");

    auto shell_and_environment = shell_only;
    shell_and_environment.allow_environment = true;
    const auto granted = rooted_session(shell_and_environment, files.root());
    ASSERT_NE(granted, nullptr);

    auto granted_result = granted->run_shell("printf '%s' \"$ELYSC_CHILD_SECRET\"");

    ASSERT_TRUE(granted_result.has_value());
    EXPECT_EQ(granted_result->stdout_text, "session-secret");
}

TEST(HostCapabilities, OutsideRootGrantIsForwardedToSandbox)
{
    elysc::test::TempModuleGraph files{"host_outside_root"};
    const auto root = files.root() / "root";
    const auto outside = files.root() / "outside";
    std::filesystem::create_directories(root);
    std::filesystem::create_directories(outside);
    std::ofstream{outside / "value"} << "outside";
    const auto denied = rooted_session({}, root);
    const auto allowed = rooted_session({.allow_fs_outside_root = true}, root);
    ASSERT_NE(denied, nullptr);
    ASSERT_NE(allowed, nullptr);

    EXPECT_FALSE(denied->filesystem()->read_files({(outside / "value").string()}).has_value());
    const auto contents = allowed->filesystem()->read_files({(outside / "value").string()});
    ASSERT_TRUE(contents.has_value()) << contents.error().message;
    EXPECT_EQ(*contents, "outside");
}

TEST(HostCapabilities, ForwardsIndependentOutputLimits)
{
    elysc::test::TempModuleGraph files{"host_output_limits"};
    const auto stdout_limited =
        rooted_session({.allow_shell = true, .stdout_limit = 1, .stderr_limit = 32}, files.root());
    const auto stderr_limited =
        rooted_session({.allow_shell = true, .stdout_limit = 32, .stderr_limit = 1}, files.root());
    ASSERT_NE(stdout_limited, nullptr);
    ASSERT_NE(stderr_limited, nullptr);

    const auto stdout_result = stdout_limited->run_shell("printf xx");
    ASSERT_FALSE(stdout_result.has_value());
    EXPECT_EQ(stdout_result.error().code, EFBIG);
    EXPECT_NE(stdout_result.error().message.find("stdout"), std::string::npos);

    const auto stderr_result = stderr_limited->run_shell("printf yy >&2");
    ASSERT_FALSE(stderr_result.has_value());
    EXPECT_EQ(stderr_result.error().code, EFBIG);
    EXPECT_NE(stderr_result.error().message.find("stderr"), std::string::npos);
}

TEST(HostCapabilities, AcceptsOutputAtAndBelowIndependentLimits)
{
    elysc::test::TempModuleGraph files{"host_output_limit_boundaries"};
    const auto session =
        rooted_session({.allow_shell = true, .stdout_limit = 2, .stderr_limit = 2}, files.root());
    ASSERT_NE(session, nullptr);

    const auto exact = session->run_shell("printf xx; printf yy >&2");
    ASSERT_TRUE(exact.has_value()) << exact.error().message;
    EXPECT_EQ(exact->stdout_text, "xx");
    EXPECT_EQ(exact->stderr_text, "yy");

    const auto below = session->run_shell("printf x; printf y >&2");
    ASSERT_TRUE(below.has_value()) << below.error().message;
    EXPECT_EQ(below->stdout_text, "x");
    EXPECT_EQ(below->stderr_text, "y");
}

TEST(HostCapabilities, RepeatedShellRunsDoNotLeakCwdDescriptors)
{
    elysc::test::TempModuleGraph files{"host_shell_fd"};
    const auto session = rooted_session({.allow_shell = true}, files.root());
    ASSERT_NE(session, nullptr);
    ASSERT_TRUE(session->run_shell(":").has_value());
    const FileDescriptorGuard probe_source{open("/dev/null", O_RDONLY | O_CLOEXEC)};
    ASSERT_GE(probe_source.get(), 0);
    const auto before = lowest_free_two(probe_source.get());

    for (int iteration = 0; iteration < 64; ++iteration)
    {
        const auto result = session->run_shell(":");
        ASSERT_TRUE(result.has_value()) << result.error().message;
    }

    EXPECT_EQ(lowest_free_two(probe_source.get()), before);
}
