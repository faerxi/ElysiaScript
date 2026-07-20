#include "platform/process.hpp"
#include "platform/sandbox_fs.hpp"
#include "support/temp_directory.hpp"

#include <array>
#include <atomic>
#include <barrier>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <future>
#include <gtest/gtest.h>
#include <limits>
#include <poll.h>
#include <pthread.h>
#include <set>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace std::chrono_literals;

namespace
{
class SignalHandlerGuard
{
  public:
    SignalHandlerGuard(int signal, void (*handler)(int)) : signal_{signal}
    {
        struct sigaction action{};
        action.sa_handler = handler;
        sigemptyset(&action.sa_mask);
        installation_result_ = sigaction(signal_, &action, &previous_);
    }

    ~SignalHandlerGuard()
    {
        if (installation_result_ == 0)
        {
            EXPECT_EQ(sigaction(signal_, &previous_, nullptr), 0);
        }
    }

    SignalHandlerGuard(const SignalHandlerGuard&) = delete;
    SignalHandlerGuard& operator=(const SignalHandlerGuard&) = delete;

    [[nodiscard]] int installation_result() const { return installation_result_; }

  private:
    int signal_;
    int installation_result_{-1};
    struct sigaction previous_{};
};

class NoCldWaitGuard
{
  public:
    NoCldWaitGuard()
    {
        struct sigaction action{};
        action.sa_handler = SIG_DFL;
        action.sa_flags = SA_NOCLDWAIT;
        sigemptyset(&action.sa_mask);
        installation_result_ = sigaction(SIGCHLD, &action, &previous_);
    }

    ~NoCldWaitGuard()
    {
        if (installation_result_ == 0)
        {
            EXPECT_EQ(sigaction(SIGCHLD, &previous_, nullptr), 0);
        }
    }

    NoCldWaitGuard(const NoCldWaitGuard&) = delete;
    NoCldWaitGuard& operator=(const NoCldWaitGuard&) = delete;

    [[nodiscard]] int installation_result() const { return installation_result_; }

  private:
    int installation_result_{-1};
    struct sigaction previous_{};
};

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

volatile sig_atomic_t handled_signal_count = 0;

void counting_signal_handler(int)
{
    if (handled_signal_count < 1'000'000)
    {
        handled_signal_count += 1;
    }
}

using TemporaryDirectory = elysc::test::TempDirectory;

bool wait_for_process_to_disappear(pid_t process, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do
    {
        if (kill(process, 0) < 0 && errno == ESRCH)
        {
            return true;
        }
#if defined(__linux__)
        std::ifstream status{"/proc/" + std::to_string(process) + "/stat"};
        std::string contents;
        if (std::getline(status, contents))
        {
            const auto command_end = contents.rfind(')');
            if (command_end != std::string::npos && command_end + 2 < contents.size() &&
                contents[command_end + 2] == 'Z')
            {
                return true;
            }
        }
#endif
        std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

std::set<std::filesystem::path> predictable_stderr_files()
{
    std::set<std::filesystem::path> result;
    for (const auto& entry :
         std::filesystem::directory_iterator{std::filesystem::temp_directory_path()})
    {
        const auto name = entry.path().filename().string();
        if (name.starts_with("elysia_run_stderr_"))
        {
            result.insert(entry.path());
        }
    }
    return result;
}
} // namespace

TEST(Process, CapturesStdoutStderrAndExitCode)
{
    const auto result =
        elysc::platform::run_process({.command = "printf out; printf err >&2; exit 7"});

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_EQ(result->stdout_text, "out");
    EXPECT_EQ(result->stderr_text, "err");
    EXPECT_EQ(result->exit_code, 7);
}

TEST(Process, MaximumLimitsDoNotTriggerEagerAllocation)
{
    constexpr auto maximum = std::numeric_limits<std::size_t>::max();
    const auto result = elysc::platform::run_process({.command = "printf out; printf err >&2",
                                                      .stdout_limit = maximum,
                                                      .stderr_limit = maximum});

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_EQ(result->stdout_text, "out");
    EXPECT_EQ(result->stderr_text, "err");
    EXPECT_EQ(result->exit_code, 0);
}

TEST(Process, PreservesSignalExitConvention)
{
    const auto result = elysc::platform::run_process({.command = "kill -TERM $$"});

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_EQ(result->exit_code, 128 + SIGTERM);
}

TEST(Process, NormalExitDoesNotWaitTerminationGraceWithoutDescendants)
{
#if defined(__SANITIZE_ADDRESS__)
    constexpr auto deadline = 1250ms;
#else
    constexpr auto deadline = 750ms;
#endif
    const auto started = std::chrono::steady_clock::now();
    for (int run = 0; run < 4; ++run)
    {
        const auto result = elysc::platform::run_process({.command = "exit 0"});
        ASSERT_TRUE(result.has_value()) << result.error().message;
    }

    EXPECT_LT(std::chrono::steady_clock::now() - started, deadline);
}

TEST(Process, ReportsSpawnFailure)
{
    const auto result = elysc::platform::run_process(
        {.command = "exit 0", .shell_path = "/definitely/missing/elysc-shell"});

    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code, ENOENT);
    EXPECT_NE(result.error().message.find("exec"), std::string::npos);
}

TEST(Process, LeavesNoPredictableStderrTempFile)
{
    const auto files_before = predictable_stderr_files();

    const auto result = elysc::platform::run_process({.command = "printf captured >&2"});

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_EQ(result->stderr_text, "captured");
    EXPECT_EQ(predictable_stderr_files(), files_before);
}

TEST(Process, ReportsWorkingDirectorySpawnFailure)
{
    const int regular_file_fd = open(__FILE__, O_RDONLY);
    ASSERT_GE(regular_file_fd, 0);

    const auto result = elysc::platform::run_process(
        {.command = "exit 0", .working_directory_fd = regular_file_fd});

    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code, ENOTDIR);
    EXPECT_NE(result.error().message.find("child setup"), std::string::npos);
    EXPECT_EQ(close(regular_file_fd), 0);
}

TEST(Process, DrainsBothStreamsWithoutDeadlock)
{
    constexpr auto chunk = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
    const std::string command = "i=0; while [ $i -lt 1024 ]; do printf '" + std::string{chunk} +
                                "'; printf '" + std::string{chunk} + "' >&2; i=$((i+1)); done";

    const auto result = elysc::platform::run_process({.command = command});

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_EQ(result->stdout_text.size(), 65536U);
    EXPECT_EQ(result->stderr_text.size(), 65536U);
    EXPECT_EQ(result->exit_code, 0);
}

TEST(Process, EnforcesStdoutLimitIndependently)
{
    const auto result =
        elysc::platform::run_process({.command = "while :; do printf 0123456789abcdef; done",
                                      .stdout_limit = 1024,
                                      .stderr_limit = 4096});

    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code, EFBIG);
    EXPECT_NE(result.error().message.find("stdout output limit exceeded"), std::string::npos);
}

TEST(Process, EnforcesStderrLimitIndependently)
{
    const auto result =
        elysc::platform::run_process({.command = "while :; do printf 0123456789abcdef >&2; done",
                                      .stdout_limit = 4096,
                                      .stderr_limit = 1024});

    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code, EFBIG);
    EXPECT_NE(result.error().message.find("stderr output limit exceeded"), std::string::npos);
}

TEST(Process, AcceptsEachStreamExactlyAtItsLimit)
{
    const auto result =
        elysc::platform::run_process({.command = "printf 1234; printf abcdef >&2",
                                      .stdout_limit = 4,
                                      .stderr_limit = 6});

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_EQ(result->stdout_text, "1234");
    EXPECT_EQ(result->stderr_text, "abcdef");
}

TEST(Process, OutputLimitTerminatesDescendantProcessGroup)
{
    TemporaryDirectory files{"process_group_cleanup"};
    const auto descendant_pid_path = files.path() / "descendant.pid";
    const std::string command =
        "trap '' TERM; (trap '' TERM; while :; do :; done) & descendant=$!; "
        "printf '%s\n' \"$descendant\" > '" +
        descendant_pid_path.string() + "'; while :; do printf 0123456789abcdef; done";
    const auto start = std::chrono::steady_clock::now();
    const auto result = elysc::platform::run_process({.command = command, .stdout_limit = 1024});
    const auto elapsed = std::chrono::steady_clock::now() - start;

    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code, EFBIG);
    EXPECT_LT(elapsed, 5s);

    pid_t descendant = -1;
    std::ifstream{descendant_pid_path} >> descendant;
    ASSERT_GT(descendant, 0);

    EXPECT_TRUE(wait_for_process_to_disappear(descendant, 5s))
        << "descendant PID " << descendant << " still exists";
}

TEST(Process, CleansDetachedDescendantAfterLeaderExit)
{
    TemporaryDirectory files{"detached_process_group_cleanup"};
    const auto descendant_pid_path = files.path() / "descendant.pid";
    const auto term_ack_path = files.path() / "term-ack";
    const std::string command =
        "(trap \"printf term > '" + term_ack_path.string() +
        "'; exit 0\" TERM; exec </dev/null >/dev/null 2>&1; while :; do :; done) & descendant=$!; "
        "printf '%s\n' \"$descendant\" > '" +
        descendant_pid_path.string() + "'; exit 0";

    const auto start = std::chrono::steady_clock::now();
    const auto result = elysc::platform::run_process({.command = command});
    const auto elapsed = std::chrono::steady_clock::now() - start;

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_TRUE(result->stdout_text.empty());
    EXPECT_TRUE(result->stderr_text.empty());
    EXPECT_EQ(result->exit_code, 0);
    EXPECT_LT(elapsed, 5s);

    pid_t descendant = -1;
    std::ifstream{descendant_pid_path} >> descendant;
    ASSERT_GT(descendant, 0);

    EXPECT_TRUE(std::filesystem::exists(term_ack_path));
    EXPECT_TRUE(wait_for_process_to_disappear(descendant, 5s))
        << "detached descendant PID " << descendant << " still exists";
}

TEST(Process, ReapsDescendantHoldingPipesAfterShellExit)
{
    TemporaryDirectory files{"leader_reap_coordination"};
    const auto ready_path = files.path() / "ready";
    const auto start = std::chrono::steady_clock::now();
    const std::string command =
        "leader=$$; (trap 'if kill -0 \"$leader\"; then printf leader-waitable; "
        "else printf leader-reaped; fi; exit 0' TERM; : > '" +
        ready_path.string() + "'; while :; do :; done) & while [ ! -e '" + ready_path.string() +
        "' ]; do :; done; exit 0";
    const auto result = elysc::platform::run_process({.command = command});
    const auto elapsed = std::chrono::steady_clock::now() - start;

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_EQ(result->stdout_text, "leader-waitable");
    EXPECT_EQ(result->exit_code, 0);
    EXPECT_LT(elapsed, 1s);
}

TEST(Process, KillsTermResistantDescendantAfterLeaderExit)
{
    TemporaryDirectory files{"term_resistant_after_leader_exit"};
    const auto descendant_pid_path = files.path() / "descendant.pid";
    const auto ready_path = files.path() / "ready";
    const std::string command =
        "(trap '' TERM; : > '" + ready_path.string() +
        "'; while :; do :; done) & descendant=$!; printf '%s\n' \"$descendant\" > '" +
        descendant_pid_path.string() + "'; while [ ! -e '" + ready_path.string() +
        "' ]; do :; done; exit 0";

    const auto start = std::chrono::steady_clock::now();
    const auto result = elysc::platform::run_process({.command = command});
    const auto elapsed = std::chrono::steady_clock::now() - start;

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_EQ(result->exit_code, 0);
    EXPECT_LT(elapsed, 5s);
    pid_t descendant = -1;
    std::ifstream{descendant_pid_path} >> descendant;
    ASSERT_GT(descendant, 0);
    EXPECT_TRUE(wait_for_process_to_disappear(descendant, 2s));
}

TEST(Process, FairDrainReapsContinuousWriterAfterShellExit)
{
    TemporaryDirectory files{"continuous_writer_cleanup"};
    const auto descendant_pid_path = files.path() / "descendant.pid";
    const std::string command =
        "(trap '' TERM; while :; do printf 0123456789abcdef; done) & descendant=$!; "
        "printf '%s\n' \"$descendant\" > '" +
        descendant_pid_path.string() +
        "'; (sleep 5.2; kill -KILL \"$descendant\" 2>/dev/null) & exit 0";

    const auto start = std::chrono::steady_clock::now();
    const auto result =
        elysc::platform::run_process({.command = command, .stdout_limit = 128U * 1024U * 1024U});
    const auto elapsed = std::chrono::steady_clock::now() - start;

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_EQ(result->exit_code, 0);
    EXPECT_LT(elapsed, 5s);

    pid_t descendant = -1;
    std::ifstream{descendant_pid_path} >> descendant;
    ASSERT_GT(descendant, 0);
    EXPECT_TRUE(wait_for_process_to_disappear(descendant, 5s))
        << "continuous writer PID " << descendant << " still exists";
}

TEST(Process, RemapsPipesWhenStandardDescriptorsAreClosed)
{
    const pid_t helper = fork();
    ASSERT_GE(helper, 0);
    if (helper == 0)
    {
        close(STDIN_FILENO);
        close(STDOUT_FILENO);
        close(STDERR_FILENO);
        const auto result = elysc::platform::run_process(
            {.command = "printf remapped-out; printf remapped-err >&2"});
        const bool passed = result.has_value() && result->stdout_text == "remapped-out" &&
                            result->stderr_text == "remapped-err" && result->exit_code == 0;
        _exit(passed ? 0 : 1);
    }

    int helper_status = 0;
    ASSERT_EQ(waitpid(helper, &helper_status, 0), helper);
    ASSERT_TRUE(WIFEXITED(helper_status));
    EXPECT_EQ(WEXITSTATUS(helper_status), 0);
}

TEST(Process, ClosesBorrowedWorkingDirectoryDescriptorOnlyInChild)
{
    TemporaryDirectory files{"process_cwd"};
    const int working_directory_fd = open(files.path().c_str(), O_RDONLY);
    ASSERT_GE(working_directory_fd, 0);
    ASSERT_EQ(fcntl(working_directory_fd, F_SETFD, 0), 0);
    const std::string command = "pwd; if ( : <&" + std::to_string(working_directory_fd) +
                                " ) 2>/dev/null; then printf leaked; else printf closed; fi";

    const auto result = elysc::platform::run_process(
        {.command = command, .working_directory_fd = working_directory_fd});

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_EQ(result->stdout_text, std::filesystem::canonical(files.path()).string() + "\nclosed");
    EXPECT_NE(fcntl(working_directory_fd, F_GETFD), -1);
    EXPECT_EQ(close(working_directory_fd), 0);
}

TEST(Process, DoesNotExposeDirectoryAsStandardInput)
{
    TemporaryDirectory files{"process_cwd_stdin"};
    const pid_t helper = fork();
    ASSERT_GE(helper, 0);
    if (helper == 0)
    {
        close(STDIN_FILENO);
        const int working_directory_fd = open(files.path().c_str(), O_RDONLY);
        if (working_directory_fd != STDIN_FILENO)
        {
            _exit(2);
        }
        const auto result =
            elysc::platform::run_process({.command = "read ignored; printf '%s' \"$?\"",
                                          .working_directory_fd = working_directory_fd});
        if (!result)
        {
            _exit(3);
        }
        if (result->stdout_text != "1")
        {
            _exit(4);
        }
        if (!result->stderr_text.empty())
        {
            _exit(5);
        }
        _exit(result->exit_code == 0 ? 0 : 6);
    }

    int helper_status = 0;
    ASSERT_EQ(waitpid(helper, &helper_status, 0), helper);
    ASSERT_TRUE(WIFEXITED(helper_status));
    EXPECT_EQ(WEXITSTATUS(helper_status), 0);
}

TEST(Process, ClosesUnrelatedNonCloexecDescriptorsBeforeExec)
{
    const int unrelated_fd = open(__FILE__, O_RDONLY);
    ASSERT_GT(unrelated_fd, STDERR_FILENO);
    ASSERT_EQ(fcntl(unrelated_fd, F_SETFD, 0), 0);
    const std::string command = "if ( : <&" + std::to_string(unrelated_fd) +
                                " ) 2>/dev/null; then printf leaked; else printf closed; fi";

    const auto result = elysc::platform::run_process({.command = command});

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_EQ(result->stdout_text, "closed");
    EXPECT_NE(fcntl(unrelated_fd, F_GETFD), -1);
    EXPECT_EQ(close(unrelated_fd), 0);
}

TEST(Process, ConcurrentRunsDoNotCrossContaminate)
{
    auto first = std::async(std::launch::async,
                            []
                            {
                                return elysc::platform::run_process(
                                    {.command = "printf first-out; printf first-err >&2"});
                            });
    auto second = std::async(std::launch::async,
                             []
                             {
                                 return elysc::platform::run_process(
                                     {.command = "printf second-out; printf second-err >&2"});
                             });

    const auto first_result = first.get();
    const auto second_result = second.get();

    ASSERT_TRUE(first_result.has_value()) << first_result.error().message;
    ASSERT_TRUE(second_result.has_value()) << second_result.error().message;
    EXPECT_EQ(first_result->stdout_text, "first-out");
    EXPECT_EQ(first_result->stderr_text, "first-err");
    EXPECT_EQ(second_result->stdout_text, "second-out");
    EXPECT_EQ(second_result->stderr_text, "second-err");
}

TEST(Process, SignalInterruptStressPreservesProcessResult)
{
    handled_signal_count = 0;
    SignalHandlerGuard signal_guard{SIGUSR1, counting_signal_handler};
    ASSERT_EQ(signal_guard.installation_result(), 0);
    sigset_t main_mask_before{};
    ASSERT_EQ(pthread_sigmask(SIG_SETMASK, nullptr, &main_mask_before), 0);
    TemporaryDirectory files{"process_eintr"};
    const auto readiness_path = files.path() / "ready";
    elysc::platform::ProcessRunResult result =
        std::unexpected(elysc::platform::ProcessError{.message = "worker did not run", .code = 0});
    const std::string command =
        ": > '" + readiness_path.string() + "'; (trap '' TERM; sleep 2) & exit 0";
    std::atomic_bool worker_done{false};
    int worker_unmask_result = -1;
    int worker_restore_result = -1;

    std::thread worker{
        [&]
        {
            sigset_t signal_set{};
            sigset_t previous_mask{};
            sigemptyset(&signal_set);
            sigaddset(&signal_set, SIGUSR1);
            worker_unmask_result = pthread_sigmask(SIG_UNBLOCK, &signal_set, &previous_mask);
            result = elysc::platform::run_process({.command = command});
            worker_restore_result = pthread_sigmask(SIG_SETMASK, &previous_mask, nullptr);
            worker_done.store(true, std::memory_order_release);
        }};

    const auto readiness_deadline = std::chrono::steady_clock::now() + 2s;
    while (!std::filesystem::exists(readiness_path) &&
           std::chrono::steady_clock::now() < readiness_deadline)
    {
        std::this_thread::yield();
    }
    const auto signal_start = std::chrono::steady_clock::now();
    const auto signal_deadline = signal_start + 2s;
    int signals_sent = 0;
    while (!worker_done.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < signal_deadline)
    {
        if (pthread_kill(worker.native_handle(), SIGUSR1) == 0)
        {
            ++signals_sent;
        }
        std::this_thread::yield();
    }
    worker.join();
    const auto signal_elapsed = std::chrono::steady_clock::now() - signal_start;
    sigset_t main_mask_after{};
    ASSERT_EQ(pthread_sigmask(SIG_SETMASK, nullptr, &main_mask_after), 0);

    ASSERT_TRUE(std::filesystem::exists(readiness_path));
    EXPECT_GT(signals_sent, 10);
    EXPECT_GT(handled_signal_count, 0);
    EXPECT_LT(signal_elapsed, 1s);
    EXPECT_EQ(worker_unmask_result, 0);
    EXPECT_EQ(worker_restore_result, 0);
    EXPECT_EQ(sigismember(&main_mask_after, SIGUSR1), sigismember(&main_mask_before, SIGUSR1));
    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_TRUE(result->stdout_text.empty());
    EXPECT_EQ(result->exit_code, 0);
}

TEST(Process, NoCldWaitPolicyDoesNotSignalUnownedProcessGroup)
{
    TemporaryDirectory files{"process_no_cld_wait"};
    const auto ready_path = files.path() / "ready";
    const auto term_path = files.path() / "term";
    const auto descendant_pid_path = files.path() / "descendant.pid";
    const std::string command = "(trap \"printf term > '" + term_path.string() +
                                "'; exit 0\" TERM; exec </dev/null >/dev/null 2>&1; : > '" +
                                ready_path.string() +
                                "'; sleep 1) & descendant=$!; printf '%s\n' \"$descendant\" > '" +
                                descendant_pid_path.string() + "'; while [ ! -e '" +
                                ready_path.string() + "' ]; do :; done; exit 0";
    NoCldWaitGuard no_cld_wait;
    ASSERT_EQ(no_cld_wait.installation_result(), 0);

    const auto result = elysc::platform::run_process({.command = command});

    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code, ECHILD);
    std::this_thread::sleep_for(100ms);
    EXPECT_FALSE(std::filesystem::exists(term_path));
    pid_t descendant = -1;
    std::ifstream{descendant_pid_path} >> descendant;
    ASSERT_GT(descendant, 0);
    EXPECT_TRUE(wait_for_process_to_disappear(descendant, 2s));
}

TEST(SandboxFs, RejectsTraversalAndSymlinkAccess)
{
    TemporaryDirectory files{"sandbox_traversal"};
    const auto root = files.path() / "root";
    const auto outside = files.path() / "outside";
    std::filesystem::create_directories(root / "inside");
    std::filesystem::create_directories(outside / "directory");
    std::ofstream{root / "inside" / "file"} << "inside";
    std::ofstream{outside / "secret"} << "outside";
    std::filesystem::create_directory_symlink(outside, root / "intermediate");
    std::filesystem::create_symlink(outside / "secret", root / "final-file");
    std::filesystem::create_directory_symlink(outside / "directory", root / "final-directory");

    const auto sandbox = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(sandbox.has_value()) << sandbox.error().message;
    for (const std::string path : {"..", "../secret", "inside/../file", "./../secret"})
    {
        const auto result = (*sandbox)->read_files({path});
        EXPECT_FALSE(result.has_value()) << path;
        if (!result)
        {
            EXPECT_EQ(result.error().path, path);
        }
    }

    const auto final_kind = (*sandbox)->kind("final-file");
    ASSERT_TRUE(final_kind.has_value()) << final_kind.error().message;
    EXPECT_EQ(*final_kind, elysc::platform::FileKind::Symlink);
    EXPECT_FALSE((*sandbox)->read_files({"intermediate/secret"}).has_value());
    EXPECT_FALSE((*sandbox)->read_files({"final-file"}).has_value());
    EXPECT_FALSE((*sandbox)->list("final-directory").has_value());
    EXPECT_FALSE((*sandbox)->change_directory("final-directory").has_value());
    EXPECT_FALSE((*sandbox)->make_directory("final-directory", true).has_value());
    EXPECT_FALSE((*sandbox)->make_directory("final-directory/child", true).has_value());
}

TEST(SandboxFs, NormalizesPathsAndKeepsIndependentLogicalWorkingDirectories)
{
    TemporaryDirectory files{"sandbox_cwd"};
    const auto root = files.path() / "root";
    std::filesystem::create_directories(root / "first");
    std::filesystem::create_directories(root / "second");
    const auto process_cwd = std::filesystem::current_path();
    const auto canonical_root = std::filesystem::canonical(root).string();

    const auto first = elysc::platform::SandboxFs::open(root);
    const auto second = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(first.has_value()) << first.error().message;
    ASSERT_TRUE(second.has_value()) << second.error().message;

    const auto previous = (*first)->change_directory(".//first///.");
    ASSERT_TRUE(previous.has_value()) << previous.error().message;
    EXPECT_EQ(*previous, canonical_root);
    const auto first_pwd = (*first)->pwd();
    const auto second_pwd = (*second)->pwd();
    ASSERT_TRUE(first_pwd.has_value()) << first_pwd.error().message;
    ASSERT_TRUE(second_pwd.has_value()) << second_pwd.error().message;
    EXPECT_EQ(*first_pwd, canonical_root + "/first");
    EXPECT_EQ(*second_pwd, canonical_root);
    EXPECT_EQ(std::filesystem::current_path(), process_cwd);

    const auto descriptor = (*first)->duplicate_cwd_fd();
    ASSERT_TRUE(descriptor.has_value()) << descriptor.error().message;
    EXPECT_NE(fcntl(*descriptor, F_GETFD) & FD_CLOEXEC, 0);
    EXPECT_EQ(close(*descriptor), 0);
}

TEST(SandboxFs, DuplicateCwdDescriptorIsIndependentAndCallerOwned)
{
    TemporaryDirectory files{"sandbox_duplicate_cwd"};
    const auto root = files.path() / "root";
    std::filesystem::create_directories(root / "work");

    const auto sandbox = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(sandbox.has_value()) << sandbox.error().message;
    ASSERT_TRUE((*sandbox)->change_directory("work").has_value());

    const auto first = (*sandbox)->duplicate_cwd_fd();
    ASSERT_TRUE(first.has_value()) << first.error().message;
    EXPECT_NE(fcntl(*first, F_GETFD) & FD_CLOEXEC, 0);
    ASSERT_EQ(close(*first), 0);

    const auto current = (*sandbox)->pwd();
    ASSERT_TRUE(current.has_value()) << current.error().message;
    EXPECT_EQ(*current, std::filesystem::canonical(root / "work").string());
    const auto current_kind = (*sandbox)->kind(".");
    ASSERT_TRUE(current_kind.has_value()) << current_kind.error().message;
    EXPECT_EQ(*current_kind, elysc::platform::FileKind::Directory);

    const auto second = (*sandbox)->duplicate_cwd_fd();
    ASSERT_TRUE(second.has_value()) << second.error().message;
    EXPECT_NE(fcntl(*second, F_GETFD) & FD_CLOEXEC, 0);
    EXPECT_EQ(close(*second), 0);
}

TEST(SandboxFs, DestructionReleasesOwnedDescriptors)
{
    TemporaryDirectory files{"sandbox_descriptor_lifetime"};
    const auto root = files.path() / "root";
    std::filesystem::create_directories(root);

    {
        const auto warmup = elysc::platform::SandboxFs::open(root);
        ASSERT_TRUE(warmup.has_value()) << warmup.error().message;
    }
    std::array<int, 2> baseline{};
    {
        const FileDescriptorGuard first{fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 0)};
        ASSERT_GE(first.get(), 0);
        const FileDescriptorGuard second{fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 0)};
        ASSERT_GE(second.get(), 0);
        baseline = {first.get(), second.get()};
    }

    for (int iteration = 0; iteration < 256; ++iteration)
    {
        const auto sandbox = elysc::platform::SandboxFs::open(root);
        ASSERT_TRUE(sandbox.has_value()) << sandbox.error().message;
    }

    std::array<int, 2> after{};
    {
        const FileDescriptorGuard first{fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 0)};
        ASSERT_GE(first.get(), 0);
        const FileDescriptorGuard second{fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 0)};
        ASSERT_GE(second.get(), 0);
        after = {first.get(), second.get()};
    }
    EXPECT_EQ(after, baseline);
}

TEST(SandboxFs, ReadsListsAndCreatesDirectoriesRelativeToLogicalCwd)
{
    TemporaryDirectory files{"sandbox_operations"};
    const auto root = files.path() / "root";
    std::filesystem::create_directories(root / "work");
    std::ofstream{root / "work" / "zeta"} << "z";
    std::ofstream{root / "work" / "alpha"} << "a";

    const auto sandbox = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(sandbox.has_value()) << sandbox.error().message;
    ASSERT_TRUE((*sandbox)->change_directory("work").has_value());

    const auto contents = (*sandbox)->read_files({"./alpha", "zeta"});
    ASSERT_TRUE(contents.has_value()) << contents.error().message;
    EXPECT_EQ(*contents, "az");

    const auto entries = (*sandbox)->list(".");
    ASSERT_TRUE(entries.has_value()) << entries.error().message;
    EXPECT_EQ(*entries, (std::vector<std::string>{"alpha", "zeta"}));

    const auto created = (*sandbox)->make_directory("nested/child", true);
    ASSERT_TRUE(created.has_value()) << created.error().message;
    EXPECT_EQ(*created, std::filesystem::canonical(root).string() + "/work/nested/child");
    const auto nested_kind = (*sandbox)->kind("nested");
    ASSERT_TRUE(nested_kind.has_value()) << nested_kind.error().message;
    EXPECT_EQ(*nested_kind, elysc::platform::FileKind::Directory);
    const auto missing_kind = (*sandbox)->kind("missing");
    ASSERT_TRUE(missing_kind.has_value()) << missing_kind.error().message;
    EXPECT_EQ(*missing_kind, elysc::platform::FileKind::Missing);

    std::ofstream{root / "work" / "regular"} << "not a directory";
    EXPECT_FALSE((*sandbox)->make_directory("regular/child", true).has_value());
}

TEST(SandboxFsLimits, ListChecksLimitBeforeGrowing)
{
    TemporaryDirectory files{"sandbox_list_limit"};
    const auto root = files.path() / "root";
    std::filesystem::create_directories(root);
    std::ofstream{root / "a"} << "a";
    std::ofstream{root / "b"} << "b";
    const auto sandbox = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(sandbox.has_value());

    auto accepted = (*sandbox)->list(".", 2);
    ASSERT_TRUE(accepted.has_value());
    EXPECT_EQ(accepted->size(), 2U);

    auto rejected = (*sandbox)->list(".", 1);
    ASSERT_FALSE(rejected.has_value());
    EXPECT_NE(rejected.error().message.find("directory entry limit exceeded"), std::string::npos);
}

TEST(SandboxFsLimits, ReadChecksCumulativeLimitBeforeGrowing)
{
    TemporaryDirectory files{"sandbox_read_limit"};
    const auto root = files.path() / "root";
    std::filesystem::create_directories(root);
    std::ofstream{root / "a"} << "12";
    std::ofstream{root / "b"} << "34";
    const auto sandbox = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(sandbox.has_value());

    auto accepted = (*sandbox)->read_files({"a", "b"}, 4);
    ASSERT_TRUE(accepted.has_value());
    EXPECT_EQ(*accepted, "1234");

    auto rejected = (*sandbox)->read_files({"a", "b"}, 3);
    ASSERT_FALSE(rejected.has_value());
    EXPECT_NE(rejected.error().message.find("content limit exceeded"), std::string::npos);
}

TEST(SandboxFs, ClassifiesAbsolutePathsByComponentsAndRequiresOutsideGrant)
{
    TemporaryDirectory files{"sandbox_absolute"};
    const auto root = files.path() / "root";
    const auto sibling = files.path() / "root-sibling";
    std::filesystem::create_directories(root / "inside");
    std::filesystem::create_directories(sibling);
    std::ofstream{root / "inside" / "value"} << "inside";
    std::ofstream{sibling / "value"} << "outside";

    const auto rooted = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(rooted.has_value()) << rooted.error().message;
    const auto inside = (*rooted)->read_files({(root / "inside" / "value").string()});
    ASSERT_TRUE(inside.has_value()) << inside.error().message;
    EXPECT_EQ(*inside, "inside");
    EXPECT_FALSE((*rooted)->read_files({(sibling / "value").string()}).has_value());

    const auto granted = elysc::platform::SandboxFs::open(root, true);
    ASSERT_TRUE(granted.has_value()) << granted.error().message;
    const auto outside = (*granted)->read_files({(sibling / "value").string()});
    ASSERT_TRUE(outside.has_value()) << outside.error().message;
    EXPECT_EQ(*outside, "outside");

    const auto previous = (*granted)->change_directory(sibling.string());
    ASSERT_TRUE(previous.has_value()) << previous.error().message;
    EXPECT_EQ(*previous, std::filesystem::canonical(root).string());
    const auto granted_pwd = (*granted)->pwd();
    ASSERT_TRUE(granted_pwd.has_value()) << granted_pwd.error().message;
    EXPECT_EQ(*granted_pwd, sibling.string());
    const auto relative_outside = (*granted)->read_files({"value"});
    ASSERT_TRUE(relative_outside.has_value()) << relative_outside.error().message;
    EXPECT_EQ(*relative_outside, "outside");
    EXPECT_FALSE((*granted)->read_files({"../root/inside/value"}).has_value());
}

TEST(SandboxFs, ConcurrentSymlinkReplacementNeverEscapesRoot)
{
    TemporaryDirectory files{"sandbox_symlink_race"};
    const auto root = files.path() / "root";
    const auto outside = files.path() / "outside";
    const auto safe = root / "safe";
    const auto target = safe / "target";
    const auto parked = safe / "parked";
    const auto temporary_link = safe / "temporary-link";
    std::filesystem::create_directories(safe / "target");
    std::filesystem::create_directories(outside);
    std::ofstream{target / "secret"} << "inside-sentinel";
    std::ofstream{outside / "secret"} << "outside-sentinel";

    const auto sandbox = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(sandbox.has_value()) << sandbox.error().message;
    std::atomic_bool stop{false};
    std::atomic_int swaps{0};
    std::promise<void> first_swap;
    auto first_swap_ready = first_swap.get_future();
    std::thread attacker{[&]
                         {
                             bool reported_first_swap = false;
                             while (!stop.load(std::memory_order_relaxed))
                             {
                                 std::error_code error;
                                 std::filesystem::rename(target, parked, error);
                                 if (error)
                                 {
                                     continue;
                                 }
                                 std::filesystem::create_directory_symlink(outside, temporary_link,
                                                                           error);
                                 if (!error)
                                 {
                                     std::filesystem::rename(temporary_link, target, error);
                                     if (!error)
                                     {
                                         swaps.fetch_add(1, std::memory_order_relaxed);
                                         if (!reported_first_swap)
                                         {
                                             first_swap.set_value();
                                             reported_first_swap = true;
                                         }
                                         std::filesystem::remove(target, error);
                                     }
                                 }
                                 std::filesystem::remove(temporary_link, error);
                                 std::filesystem::rename(parked, target, error);
                             }
                         }};

    if (first_swap_ready.wait_for(2s) != std::future_status::ready)
    {
        stop.store(true, std::memory_order_relaxed);
        attacker.join();
        FAIL() << "attacker did not complete its first symlink swap";
        return;
    }
    for (int iteration = 0; iteration < 5'000; ++iteration)
    {
        const auto result = (*sandbox)->read_files({"safe/target/secret"});
        if (result)
        {
            EXPECT_EQ(*result, "inside-sentinel");
        }
    }
    stop.store(true, std::memory_order_relaxed);
    attacker.join();
    EXPECT_GT(swaps.load(std::memory_order_relaxed), 0);
}

TEST(SandboxFs, MultiFileReadUsesSingleCwdSnapshot)
{
    TemporaryDirectory files{"sandbox_read_snapshot"};
    const auto root = files.path() / "root";
    std::filesystem::create_directories(root / "a");
    std::filesystem::create_directories(root / "b");
    const std::string first_a(1024U * 1024U, 'A');
    const std::string first_b(1024U * 1024U, 'B');
    std::ofstream{root / "a" / "first"} << first_a;
    std::ofstream{root / "a" / "second"} << 'a';
    std::ofstream{root / "b" / "first"} << first_b;
    std::ofstream{root / "b" / "second"} << 'b';

    const auto sandbox = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(sandbox.has_value()) << sandbox.error().message;
    ASSERT_TRUE((*sandbox)->change_directory((root / "a").string()).has_value());
    std::atomic_bool stop{false};
    std::thread changer{
        [&]
        {
            while (!stop.load(std::memory_order_relaxed))
            {
                static_cast<void>((*sandbox)->change_directory((root / "a").string()));
                static_cast<void>((*sandbox)->change_directory((root / "b").string()));
            }
        }};

    for (int iteration = 0; iteration < 100; ++iteration)
    {
        const auto result = (*sandbox)->read_files({"first", "second"});
        if (!result)
        {
            ADD_FAILURE() << result.error().message;
            break;
        }
        if (result->size() != first_a.size() + 1)
        {
            ADD_FAILURE() << "unexpected multi-file read size " << result->size();
            break;
        }
        const bool from_a = result->front() == 'A' && result->back() == 'a';
        const bool from_b = result->front() == 'B' && result->back() == 'b';
        EXPECT_TRUE(from_a || from_b);
    }
    stop.store(true, std::memory_order_relaxed);
    changer.join();
}

TEST(SandboxFs, KindBelowRegularFileIsMissing)
{
    TemporaryDirectory files{"sandbox_kind_not_directory"};
    const auto root = files.path() / "root";
    std::filesystem::create_directories(root);
    std::ofstream{root / "regular"} << "value";

    const auto sandbox = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(sandbox.has_value()) << sandbox.error().message;
    const auto result = (*sandbox)->kind("regular/child");

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_EQ(*result, elysc::platform::FileKind::Missing);
}

TEST(SandboxFs, KindKeepsUnsafePathsAsErrors)
{
    TemporaryDirectory files{"sandbox_kind_unsafe"};
    const auto root = files.path() / "root";
    const auto outside = files.path() / "outside";
    std::filesystem::create_directories(root);
    std::filesystem::create_directories(outside);
    std::filesystem::create_directory_symlink(outside, root / "link");

    const auto sandbox = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(sandbox.has_value()) << sandbox.error().message;
    const auto symlink = (*sandbox)->kind("link/child");
    const auto traversal = (*sandbox)->kind("../child");

    EXPECT_FALSE(symlink.has_value());
    EXPECT_FALSE(traversal.has_value());
}

TEST(SandboxFs, GrantedRecursiveMkdirFollowsSymlinkComponents)
{
    TemporaryDirectory files{"sandbox_ambient_mkdir_symlink"};
    const auto root = files.path() / "root";
    const auto outside = std::filesystem::canonical(files.path()) / "outside";
    std::filesystem::create_directories(root);
    std::filesystem::create_directories(outside / "target");
    std::filesystem::create_directory_symlink(outside / "target", outside / "link");

    const auto denied = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(denied.has_value()) << denied.error().message;
    EXPECT_FALSE(
        (*denied)->make_directory((outside / "link" / "denied").string(), true).has_value());

    const auto sandbox = elysc::platform::SandboxFs::open(root, true);
    ASSERT_TRUE(sandbox.has_value()) << sandbox.error().message;
    const auto result = (*sandbox)->make_directory((outside / "link" / "created").string(), true);

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_TRUE(std::filesystem::is_directory(outside / "target" / "created"));
}

TEST(SandboxFs, GrantedAbsoluteOperationsFollowSymlinks)
{
    TemporaryDirectory files{"sandbox_ambient_read_symlink"};
    const auto root = files.path() / "root";
    const auto outside = std::filesystem::canonical(files.path()) / "outside";
    std::filesystem::create_directories(root);
    std::filesystem::create_directories(outside / "target");
    std::ofstream{outside / "target" / "secret"} << "outside-sentinel";
    std::filesystem::create_directory_symlink(outside / "target", outside / "link");
    std::filesystem::create_symlink(outside / "target" / "secret", outside / "final-link");
    std::filesystem::create_directory_symlink(outside / "target", root / "rooted-link");

    const auto denied = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(denied.has_value()) << denied.error().message;
    EXPECT_FALSE((*denied)->read_files({(outside / "link" / "secret").string()}).has_value());
    const auto sandbox = elysc::platform::SandboxFs::open(root, true);
    ASSERT_TRUE(sandbox.has_value()) << sandbox.error().message;
    EXPECT_FALSE((*sandbox)->read_files({(root / "rooted-link" / "secret").string()}).has_value());

    const auto kind = (*sandbox)->kind((outside / "final-link").string());
    ASSERT_TRUE(kind.has_value()) << kind.error().message;
    EXPECT_EQ(*kind, elysc::platform::FileKind::Regular);
    const auto contents = (*sandbox)->read_files({(outside / "final-link").string()});
    ASSERT_TRUE(contents.has_value()) << contents.error().message;
    EXPECT_EQ(*contents, "outside-sentinel");
    const auto entries = (*sandbox)->list((outside / "link").string());
    ASSERT_TRUE(entries.has_value()) << entries.error().message;
    EXPECT_EQ(*entries, (std::vector<std::string>{"secret"}));

    std::filesystem::create_symlink(outside / "target" / "secret",
                                    outside / "target" / "relative-link");
    const auto previous = (*sandbox)->change_directory((outside / "link").string());
    ASSERT_TRUE(previous.has_value()) << previous.error().message;
    EXPECT_EQ(*previous, std::filesystem::canonical(root).string());
    const auto relative = (*sandbox)->read_files({"secret"});
    ASSERT_TRUE(relative.has_value()) << relative.error().message;
    EXPECT_EQ(*relative, "outside-sentinel");
    EXPECT_FALSE((*sandbox)->read_files({"relative-link"}).has_value());
    EXPECT_FALSE((*sandbox)->read_files({"../target/secret"}).has_value());
}

TEST(SandboxFs, NonrecursiveMkdirCreatesOnlyFinalComponent)
{
    TemporaryDirectory files{"sandbox_nonrecursive_mkdir"};
    const auto root = files.path() / "root";
    std::filesystem::create_directories(root);

    const auto sandbox = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(sandbox.has_value()) << sandbox.error().message;
    const auto created = (*sandbox)->make_directory("single", false);
    ASSERT_TRUE(created.has_value()) << created.error().message;
    EXPECT_TRUE(std::filesystem::is_directory(root / "single"));

    const auto duplicate = (*sandbox)->make_directory("single", false);
    ASSERT_FALSE(duplicate.has_value());
    EXPECT_EQ(duplicate.error().code, EEXIST);

    const auto missing_parent = (*sandbox)->make_directory("missing/child", false);
    ASSERT_FALSE(missing_parent.has_value());
    EXPECT_EQ(missing_parent.error().code, ENOENT);
    EXPECT_FALSE(std::filesystem::exists(root / "missing"));

    std::ofstream{root / "regular"} << "value";
    const auto regular = (*sandbox)->make_directory("regular", false);
    ASSERT_FALSE(regular.has_value());
    EXPECT_EQ(regular.error().code, EEXIST);
}

TEST(SandboxFs, ConcurrentRelativeChangeDirectoryIsSerializable)
{
    TemporaryDirectory files{"sandbox_relative_cd"};
    const auto root = files.path() / "root";
    std::filesystem::path first_target = root / "a";
    std::filesystem::path second_target = root / "b";
    std::string first_relative = "a";
    std::string second_relative = "b";
    for (int depth = 0; depth < 128; ++depth)
    {
        first_target /= "d";
        second_target /= "d";
        first_relative += "/d";
        second_relative += "/d";
    }
    std::filesystem::create_directories(first_target);
    std::filesystem::create_directories(second_target);
    const auto canonical_root = std::filesystem::canonical(root).string();

    const auto sandbox = elysc::platform::SandboxFs::open(root);
    ASSERT_TRUE(sandbox.has_value()) << sandbox.error().message;
    std::barrier start{3};
    auto first = std::async(std::launch::async,
                            [&]
                            {
                                start.arrive_and_wait();
                                return (*sandbox)->change_directory(first_relative);
                            });
    auto second = std::async(std::launch::async,
                             [&]
                             {
                                 start.arrive_and_wait();
                                 return (*sandbox)->change_directory(second_relative);
                             });
    start.arrive_and_wait();
    const auto first_result = first.get();
    const auto second_result = second.get();

    ASSERT_EQ(static_cast<int>(first_result.has_value()) +
                  static_cast<int>(second_result.has_value()),
              1);
    const auto final_pwd = (*sandbox)->pwd();
    ASSERT_TRUE(final_pwd.has_value()) << final_pwd.error().message;
    if (first_result)
    {
        EXPECT_EQ(*first_result, canonical_root);
        EXPECT_EQ(*final_pwd, std::filesystem::canonical(first_target).string());
    }
    else
    {
        EXPECT_EQ(*second_result, canonical_root);
        EXPECT_EQ(*final_pwd, std::filesystem::canonical(second_target).string());
    }
}

TEST(SandboxFs, UsesLongestMatchingRootAlias)
{
    TemporaryDirectory files{"sandbox_root_alias"};
    const auto root = std::filesystem::canonical(files.path()) / "root";
    std::filesystem::create_directories(root / "child");
    std::ofstream{root / "child" / "value"} << "inside";
    std::filesystem::create_directory_symlink(root, root / "alias");

    const auto sandbox = elysc::platform::SandboxFs::open(root / "alias");
    ASSERT_TRUE(sandbox.has_value()) << sandbox.error().message;
    const auto result = (*sandbox)->read_files({(root / "alias" / "child" / "value").string()});

    ASSERT_TRUE(result.has_value()) << result.error().message;
    EXPECT_EQ(*result, "inside");
}
