#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "platform/process.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <optional>
#include <poll.h>
#include <pthread.h>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <sys/syscall.h>
#endif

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
            // Never retry close after EINTR: the descriptor may already have
            // been closed and reused by another thread.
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
            reset();
            fd_ = std::exchange(other.fd_, -1);
        }
        return *this;
    }

    [[nodiscard]] int get() const { return fd_; }
    [[nodiscard]] bool is_open() const { return fd_ >= 0; }

    void reset(int fd = -1)
    {
        if (fd_ >= 0)
        {
            // Never retry close after EINTR: see the destructor.
            close(fd_);
        }
        fd_ = fd;
    }

  private:
    int fd_{-1};
};

struct Pipe
{
    UniqueFd read_end;
    UniqueFd write_end;
};

pthread_mutex_t spawn_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_once_t spawn_atfork_once = PTHREAD_ONCE_INIT;
int spawn_atfork_error = 0;

void lock_spawn_mutex()
{
    static_cast<void>(pthread_mutex_lock(&spawn_mutex));
}

void unlock_spawn_mutex()
{
    static_cast<void>(pthread_mutex_unlock(&spawn_mutex));
}

void register_spawn_atfork_handlers()
{
    spawn_atfork_error = pthread_atfork(lock_spawn_mutex, unlock_spawn_mutex, unlock_spawn_mutex);
}

class SpawnMutexGuard
{
  public:
    SpawnMutexGuard() = default;
    ~SpawnMutexGuard()
    {
        if (locked_)
        {
            unlock_spawn_mutex();
        }
    }

    SpawnMutexGuard(const SpawnMutexGuard&) = delete;
    SpawnMutexGuard& operator=(const SpawnMutexGuard&) = delete;

    void mark_locked() noexcept { locked_ = true; }
    void unlock() noexcept
    {
        if (locked_)
        {
            unlock_spawn_mutex();
            locked_ = false;
        }
    }

  private:
    bool locked_{false};
};

ProcessError system_error(std::string_view operation, int error)
{
    return {
        .message = std::string{operation} + ": " +
                   std::error_code{error, std::generic_category()}.message(),
        .code = error,
    };
}

std::expected<Pipe, ProcessError> make_cloexec_pipe()
{
    std::array<int, 2> fds{};
#if defined(__linux__)
    if (pipe2(fds.data(), O_CLOEXEC) != 0)
#else
    // The macOS 26.4 SDK exposes neither pipe2 nor SOCK_CLOEXEC. The surrounding
    // spawn_mutex transaction sets CLOEXEC before releasing the descriptors,
    // while pthread_atfork takes that same mutex around every libc fork.
    if (pipe(fds.data()) != 0)
#endif
    {
        return std::unexpected(system_error("pipe failed", errno));
    }

    Pipe result{.read_end = UniqueFd{fds[0]}, .write_end = UniqueFd{fds[1]}};
    for (UniqueFd* const descriptor : {&result.read_end, &result.write_end})
    {
        if (descriptor->get() <= STDERR_FILENO)
        {
            const int moved_fd = fcntl(descriptor->get(), F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
            if (moved_fd < 0)
            {
                return std::unexpected(system_error("fcntl(F_DUPFD_CLOEXEC) failed", errno));
            }
            descriptor->reset(moved_fd);
            continue;
        }

#if !defined(__linux__)
        const int flags = fcntl(descriptor->get(), F_GETFD);
        if (flags < 0 || fcntl(descriptor->get(), F_SETFD, flags | FD_CLOEXEC) < 0)
        {
            return std::unexpected(system_error("fcntl(FD_CLOEXEC) failed", errno));
        }
#endif
    }
    return result;
}

std::expected<void, ProcessError> make_nonblocking(int fd)
{
    const int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
    {
        return std::unexpected(system_error("fcntl(O_NONBLOCK) failed", errno));
    }
    return {};
}

std::expected<bool, ProcessError> signal_process_group(pid_t child, int signal)
{
    if (kill(-child, signal) == 0)
    {
        return true;
    }
    if (errno == ESRCH)
    {
        return false;
    }
    return std::unexpected(system_error("kill process group failed", errno));
}

std::expected<int, ProcessError> wait_for_child(pid_t child)
{
    int status = 0;
    pid_t waited = -1;
    do
    {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);

    if (waited < 0)
    {
        return std::unexpected(system_error("waitpid failed", errno));
    }
    return status;
}

std::expected<bool, ProcessError> has_child_exited(pid_t child)
{
    siginfo_t child_info{};
    if (waitid(P_PID, static_cast<id_t>(child), &child_info, WEXITED | WNOHANG | WNOWAIT) != 0)
    {
        if (errno == EINTR)
        {
            return false;
        }
        return std::unexpected(system_error("waitid failed", errno));
    }
    return child_info.si_pid != 0;
}

bool reap_without_blocking(pid_t child) noexcept
{
    int status = 0;
    pid_t waited = -1;
    do
    {
        waited = waitpid(child, &status, WNOHANG);
    } while (waited < 0 && errno == EINTR);
    return waited == child || (waited < 0 && errno == ECHILD);
}

void wait_bounded(pid_t child, std::chrono::milliseconds timeout) noexcept
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!reap_without_blocking(child) && std::chrono::steady_clock::now() < deadline)
    {
        poll(nullptr, 0, 10);
    }
}

void pause_bounded(std::chrono::milliseconds timeout) noexcept
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        poll(nullptr, 0, 10);
    }
}

class ChildLifecycleGuard
{
  public:
    explicit ChildLifecycleGuard(pid_t child) noexcept : child_{child} {}

    ~ChildLifecycleGuard() noexcept
    {
        if (child_ <= 0)
        {
            return;
        }

        if (ownership_state() == OwnershipState::Lost)
        {
            return;
        }
        // Signal both the group and its leader: the latter covers the narrow
        // interval before setpgid has completed. Reaping uses finite polling,
        // so exception cleanup cannot wait forever on a broken child.
        static_cast<void>(kill(-child_, SIGTERM));
        static_cast<void>(kill(child_, SIGTERM));
        // Keep the leader waitable during the grace period so its process-group
        // ID cannot be recycled before escalation reaches all descendants.
        pause_bounded(std::chrono::milliseconds{250});
        if (ownership_state() == OwnershipState::Lost)
        {
            return;
        }
        static_cast<void>(kill(-child_, SIGKILL));
        static_cast<void>(kill(child_, SIGKILL));
        wait_bounded(child_, std::chrono::seconds{2});
    }

    ChildLifecycleGuard(const ChildLifecycleGuard&) = delete;
    ChildLifecycleGuard& operator=(const ChildLifecycleGuard&) = delete;

    void disarm() noexcept { child_ = -1; }

  private:
    enum class OwnershipState
    {
        Running,
        ExitedWaitable,
        Lost,
    };

    [[nodiscard]] OwnershipState ownership_state() noexcept
    {
        siginfo_t child_info{};
        int result = -1;
        do
        {
            result =
                waitid(P_PID, static_cast<id_t>(child_), &child_info, WEXITED | WNOHANG | WNOWAIT);
        } while (result != 0 && errno == EINTR);

        if (result == 0)
        {
            return child_info.si_pid == 0 ? OwnershipState::Running
                                          : OwnershipState::ExitedWaitable;
        }
        child_ = -1;
        return OwnershipState::Lost;
    }

    pid_t child_;
};

[[noreturn]] void child_fail(int error_fd, int error)
{
    const auto* bytes = reinterpret_cast<const unsigned char*>(&error);
    std::size_t written = 0;
    while (written < sizeof(error))
    {
        const ssize_t result = write(error_fd, bytes + written, sizeof(error) - written);
        if (result > 0)
        {
            written += static_cast<std::size_t>(result);
            continue;
        }
        if (result < 0 && errno == EINTR)
        {
            continue;
        }
        break;
    }
    _exit(127);
}

void close_in_child(int fd)
{
    if (fd >= 0)
    {
        static_cast<void>(close(fd));
    }
}

void close_from_in_child(int first_fd, int descriptor_limit, int preserved_fd)
{
#if defined(__linux__) && defined(SYS_close_range)
    const bool closed_before =
        preserved_fd <= first_fd ||
        syscall(SYS_close_range, static_cast<unsigned int>(first_fd),
                static_cast<unsigned int>(preserved_fd - 1), 0U) == 0;
    const bool closed_after =
        preserved_fd >= descriptor_limit - 1 ||
        syscall(SYS_close_range, static_cast<unsigned int>(preserved_fd + 1), ~0U, 0U) == 0;
    if (closed_before && closed_after)
    {
        return;
    }
    // Closing individually is safe even after a partial kernel close.
#endif
    for (int fd = first_fd; fd < descriptor_limit; ++fd)
    {
        if (fd != preserved_fd)
        {
            static_cast<void>(close(fd));
        }
    }
}

int deadline_timeout(std::chrono::steady_clock::time_point deadline)
{
    const auto remaining = deadline - std::chrono::steady_clock::now();
    if (remaining <= std::chrono::steady_clock::duration::zero())
    {
        return 0;
    }

    const auto milliseconds = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
    if (milliseconds > static_cast<std::chrono::milliseconds::rep>(std::numeric_limits<int>::max()))
    {
        return std::numeric_limits<int>::max();
    }
    return static_cast<int>(milliseconds);
}

enum class DrainResult
{
    Open,
    Closed,
    Failed,
};

DrainResult drain_stream(UniqueFd& fd, std::string& output, std::size_t limit,
                         std::string_view stream_name, std::optional<ProcessError>& error)
{
    constexpr std::size_t drain_budget = 256U * 1024U;
    std::array<char, 16384> buffer{};
    std::size_t drained = 0;
    while (drained < drain_budget)
    {
        ssize_t count = -1;
        do
        {
            count = read(fd.get(), buffer.data(), buffer.size());
        } while (count < 0 && errno == EINTR);

        if (count > 0)
        {
            const std::size_t byte_count = static_cast<std::size_t>(count);
            drained += byte_count;
            if (!error && byte_count > limit - std::min(output.size(), limit))
            {
                error = ProcessError{
                    .message = std::string{stream_name} + " output limit exceeded",
                    .code = EFBIG,
                };
                return DrainResult::Open;
            }
            if (!error)
            {
                output.append(buffer.data(), byte_count);
            }
            continue;
        }
        if (count == 0)
        {
            fd.reset();
            return DrainResult::Closed;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK)
        {
            return DrainResult::Open;
        }

        if (!error)
        {
            error =
                system_error(std::string{"read "} + std::string{stream_name} + " failed", errno);
        }
        return DrainResult::Failed;
    }
    return DrainResult::Open;
}
} // namespace

ProcessRunResult run_process(const ProcessRequest& request)
{
    constexpr std::size_t initial_output_reserve = 64U * 1024U;
    ProcessResult result{.stdout_text = {}, .stderr_text = {}, .exit_code = 0};
    result.stdout_text.reserve(std::min(request.stdout_limit, initial_output_reserve));
    result.stderr_text.reserve(std::min(request.stderr_limit, initial_output_reserve));

    const int once_error = pthread_once(&spawn_atfork_once, register_spawn_atfork_handlers);
    if (once_error != 0)
    {
        return std::unexpected(system_error("pthread_once failed", once_error));
    }
    if (spawn_atfork_error != 0)
    {
        return std::unexpected(system_error("pthread_atfork failed", spawn_atfork_error));
    }
    const int lock_error = pthread_mutex_lock(&spawn_mutex);
    if (lock_error != 0)
    {
        return std::unexpected(system_error("process spawn mutex lock failed", lock_error));
    }
    SpawnMutexGuard spawn_lock;
    spawn_lock.mark_locked();
    auto stdout_pipe_result = make_cloexec_pipe();
    if (!stdout_pipe_result)
    {
        return std::unexpected(std::move(stdout_pipe_result.error()));
    }
    auto stderr_pipe_result = make_cloexec_pipe();
    if (!stderr_pipe_result)
    {
        return std::unexpected(std::move(stderr_pipe_result.error()));
    }
    auto error_pipe_result = make_cloexec_pipe();
    if (!error_pipe_result)
    {
        return std::unexpected(std::move(error_pipe_result.error()));
    }
    auto lifecycle_pipe_result = make_cloexec_pipe();
    if (!lifecycle_pipe_result)
    {
        return std::unexpected(std::move(lifecycle_pipe_result.error()));
    }
    spawn_lock.unlock();

    Pipe stdout_pipe = std::move(*stdout_pipe_result);
    Pipe stderr_pipe = std::move(*stderr_pipe_result);
    Pipe error_pipe = std::move(*error_pipe_result);
    Pipe lifecycle_pipe = std::move(*lifecycle_pipe_result);
    UniqueFd child_working_directory;
    if (request.working_directory_fd >= 0 && request.working_directory_fd != AT_FDCWD)
    {
        const int duplicated_fd =
            fcntl(request.working_directory_fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
        if (duplicated_fd < 0)
        {
            return std::unexpected(system_error("duplicate working directory fd failed", errno));
        }
        child_working_directory.reset(duplicated_fd);
    }
    char* const arguments[] = {
        const_cast<char*>(request.shell_path.c_str()),
        const_cast<char*>("-c"),
        const_cast<char*>(request.command.c_str()),
        nullptr,
    };
    std::vector<char*> environment_pointers;
    if (request.environment)
    {
        environment_pointers.reserve(request.environment->size() + 1);
        for (const auto& entry : *request.environment)
        {
            environment_pointers.push_back(const_cast<char*>(entry.c_str()));
        }
        environment_pointers.push_back(nullptr);
    }
    const char* const shell_path = request.shell_path.c_str();
    const int borrowed_working_directory_fd = request.working_directory_fd;
    const int working_directory_fd = child_working_directory.get();
    const int stdout_read_fd = stdout_pipe.read_end.get();
    const int stdout_write_fd = stdout_pipe.write_end.get();
    const int stderr_read_fd = stderr_pipe.read_end.get();
    const int stderr_write_fd = stderr_pipe.write_end.get();
    const int error_read_fd = error_pipe.read_end.get();
    const int error_write_fd = error_pipe.write_end.get();
    const int lifecycle_read_fd = lifecycle_pipe.read_end.get();
    const int lifecycle_write_fd = lifecycle_pipe.write_end.get();
    const long configured_descriptor_limit = sysconf(_SC_OPEN_MAX);
    const int descriptor_limit =
        configured_descriptor_limit > STDERR_FILENO &&
                configured_descriptor_limit <= std::numeric_limits<int>::max()
            ? static_cast<int>(configured_descriptor_limit)
            : 65536;

    const pid_t child = fork();
    // Keep this guard armed across every parent-side operation after fork that
    // can allocate or otherwise throw. It is disarmed only after reaping the
    // child or after an ECHILD result proves that ownership has been lost.
    ChildLifecycleGuard child_guard{child};
    if (child < 0)
    {
        return std::unexpected(system_error("fork failed", errno));
    }

    if (child == 0)
    {
        close_in_child(stdout_read_fd);
        close_in_child(stderr_read_fd);
        close_in_child(error_read_fd);
        close_in_child(lifecycle_read_fd);

        if (setpgid(0, 0) != 0)
        {
            child_fail(error_write_fd, errno);
        }
        if (dup2(stdout_write_fd, STDOUT_FILENO) < 0)
        {
            child_fail(error_write_fd, errno);
        }
        if (dup2(stderr_write_fd, STDERR_FILENO) < 0)
        {
            child_fail(error_write_fd, errno);
        }
        close_in_child(stdout_write_fd);
        close_in_child(stderr_write_fd);

        if (working_directory_fd >= 0)
        {
            if (fchdir(working_directory_fd) != 0)
            {
                child_fail(error_write_fd, errno);
            }
            close_in_child(working_directory_fd);
            if (borrowed_working_directory_fd == STDIN_FILENO)
            {
                close_in_child(STDIN_FILENO);
                const int null_fd = open("/dev/null", O_RDONLY);
                if (null_fd < 0)
                {
                    child_fail(error_write_fd, errno);
                }
                if (null_fd != STDIN_FILENO)
                {
                    if (dup2(null_fd, STDIN_FILENO) < 0)
                    {
                        child_fail(error_write_fd, errno);
                    }
                    close_in_child(null_fd);
                }
            }
        }

        constexpr int normalized_error_fd = STDERR_FILENO + 1;
        if (error_write_fd != normalized_error_fd)
        {
            if (dup2(error_write_fd, normalized_error_fd) < 0)
            {
                child_fail(error_write_fd, errno);
            }
            close_in_child(error_write_fd);
        }
        if (fcntl(normalized_error_fd, F_SETFD, FD_CLOEXEC) < 0)
        {
            child_fail(normalized_error_fd, errno);
        }
        const int lifecycle_flags = fcntl(lifecycle_write_fd, F_GETFD);
        if (lifecycle_flags < 0 ||
            fcntl(lifecycle_write_fd, F_SETFD, lifecycle_flags & ~FD_CLOEXEC) < 0)
        {
            child_fail(normalized_error_fd, errno);
        }
        close_from_in_child(normalized_error_fd + 1, descriptor_limit, lifecycle_write_fd);
        if (request.environment)
        {
            execve(shell_path, arguments, environment_pointers.data());
        }
        else
        {
            execv(shell_path, arguments);
        }
        child_fail(normalized_error_fd, errno);
    }

    stdout_pipe.write_end.reset();
    stderr_pipe.write_end.reset();
    error_pipe.write_end.reset();
    lifecycle_pipe.write_end.reset();
    child_working_directory.reset();

    for (const int fd :
         {stdout_pipe.read_end.get(), stderr_pipe.read_end.get(), error_pipe.read_end.get(),
          lifecycle_pipe.read_end.get()})
    {
        auto nonblocking_result = make_nonblocking(fd);
        if (!nonblocking_result)
        {
            return std::unexpected(std::move(nonblocking_result.error()));
        }
    }

    std::optional<ProcessError> primary_failure;
    std::optional<ProcessError> cleanup_failure;
    std::array<unsigned char, sizeof(int)> child_error_bytes{};
    std::size_t child_error_size = 0;
    bool terminating = false;
    auto termination_deadline = std::chrono::steady_clock::time_point::max();
    bool child_exited = false;
    bool ownership_lost = false;
    std::optional<int> child_status;
    auto signal_group_with_zombie_retry = [&](int signal) -> std::expected<bool, ProcessError>
    {
        auto signal_result = signal_process_group(child, signal);
#if defined(__APPLE__)
        // Darwin returns EPERM for a group containing only its waitable zombie
        // leader. Keep that leader waitable until the final waitpid rather than
        // reaping and retrying a process-group ID that could then be recycled.
        if (!signal_result && signal_result.error().code == EPERM && child_exited)
        {
            return false;
        }
#endif
        return signal_result;
    };
    auto begin_termination = [&]
    {
        if (terminating)
        {
            return;
        }
        terminating = true;
        termination_deadline =
            lifecycle_pipe.read_end.is_open()
                ? std::chrono::steady_clock::now() + std::chrono::milliseconds{250}
                : std::chrono::steady_clock::now();
        auto signal_result = signal_group_with_zombie_retry(SIGTERM);
        if (!signal_result && !cleanup_failure)
        {
            cleanup_failure = std::move(signal_result.error());
        }
        else if (signal_result && !*signal_result)
        {
            terminating = false;
            termination_deadline = std::chrono::steady_clock::time_point::max();
        }
    };

    while (!child_exited || stdout_pipe.read_end.is_open() || stderr_pipe.read_end.is_open() ||
           error_pipe.read_end.is_open() || lifecycle_pipe.read_end.is_open() || terminating)
    {
        if (!child_exited)
        {
            auto child_exit_result = has_child_exited(child);
            if (!child_exit_result)
            {
                if (child_exit_result.error().code == ECHILD)
                {
                    child_guard.disarm();
                    ownership_lost = true;
                    primary_failure = std::move(child_exit_result.error());
                    stdout_pipe.read_end.reset();
                    stderr_pipe.read_end.reset();
                    error_pipe.read_end.reset();
                    lifecycle_pipe.read_end.reset();
                    break;
                }
                if (!primary_failure)
                {
                    primary_failure = std::move(child_exit_result.error());
                }
            }
            else if (*child_exit_result)
            {
                child_exited = true;
                begin_termination();
            }
        }
        if (primary_failure && !terminating)
        {
            begin_termination();
        }
        if (terminating && std::chrono::steady_clock::now() >= termination_deadline)
        {
            stdout_pipe.read_end.reset();
            stderr_pipe.read_end.reset();
            error_pipe.read_end.reset();
            lifecycle_pipe.read_end.reset();
            break;
        }

        std::array<pollfd, 4> poll_fds{{
            {.fd = stdout_pipe.read_end.get(), .events = POLLIN, .revents = 0},
            {.fd = stderr_pipe.read_end.get(), .events = POLLIN, .revents = 0},
            {.fd = error_pipe.read_end.get(), .events = POLLIN, .revents = 0},
            {.fd = lifecycle_pipe.read_end.get(), .events = POLLIN, .revents = 0},
        }};

        constexpr int child_observation_interval_ms = 50;
        int timeout = child_observation_interval_ms;
        if (terminating)
        {
            timeout = std::min(timeout, deadline_timeout(termination_deadline));
        }
        const int poll_result = poll(poll_fds.data(), poll_fds.size(), timeout);

        if (poll_result < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            if (!primary_failure)
            {
                primary_failure = system_error("poll failed", errno);
            }
            terminating = true;
            termination_deadline = std::chrono::steady_clock::now();
            stdout_pipe.read_end.reset();
            stderr_pipe.read_end.reset();
            error_pipe.read_end.reset();
            lifecycle_pipe.read_end.reset();
            break;
        }
        if (poll_result == 0)
        {
            continue;
        }

        const std::array<short, 4> events{
            poll_fds[0].revents,
            poll_fds[1].revents,
            poll_fds[2].revents,
            poll_fds[3].revents,
        };
        const short readable_events = POLLIN | POLLHUP | POLLERR;

        if (stdout_pipe.read_end.is_open() && (events[0] & readable_events) != 0)
        {
            static_cast<void>(drain_stream(stdout_pipe.read_end, result.stdout_text,
                                           request.stdout_limit, "stdout", primary_failure));
            if (primary_failure)
            {
                begin_termination();
            }
        }
        if (stderr_pipe.read_end.is_open() && (events[1] & readable_events) != 0)
        {
            static_cast<void>(drain_stream(stderr_pipe.read_end, result.stderr_text,
                                           request.stderr_limit, "stderr", primary_failure));
            if (primary_failure)
            {
                begin_termination();
            }
        }
        if (error_pipe.read_end.is_open() && (events[2] & readable_events) != 0)
        {
            const std::size_t remaining = child_error_bytes.size() - child_error_size;
            ssize_t count = -1;
            do
            {
                count = read(error_pipe.read_end.get(), child_error_bytes.data() + child_error_size,
                             remaining);
            } while (count < 0 && errno == EINTR);

            if (count > 0)
            {
                child_error_size += static_cast<std::size_t>(count);
            }
            else if (count == 0)
            {
                error_pipe.read_end.reset();
            }
            else if (errno != EAGAIN && errno != EWOULDBLOCK)
            {
                if (!primary_failure)
                {
                    primary_failure = system_error("read child exec status failed", errno);
                }
                begin_termination();
            }
        }
        if (lifecycle_pipe.read_end.is_open() && (events[3] & readable_events) != 0)
        {
            std::array<char, 1> ignored{};
            const ssize_t count = read(lifecycle_pipe.read_end.get(), ignored.data(), ignored.size());
            if (count == 0)
            {
                lifecycle_pipe.read_end.reset();
                if (terminating)
                {
                    termination_deadline = std::chrono::steady_clock::now();
                }
            }
            else if (count < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
            {
                lifecycle_pipe.read_end.reset();
                if (!primary_failure)
                {
                    primary_failure = system_error("read child lifecycle failed", errno);
                }
                begin_termination();
            }
        }
    }

    if (terminating)
    {
        while (std::chrono::steady_clock::now() < termination_deadline)
        {
            const int timeout = deadline_timeout(termination_deadline);
            if (poll(nullptr, 0, timeout) >= 0 || errno != EINTR)
            {
                break;
            }
        }
        auto signal_result = signal_group_with_zombie_retry(SIGKILL);
        if (!signal_result)
        {
            if (!cleanup_failure)
            {
                cleanup_failure = std::move(signal_result.error());
            }
        }
    }

    if (!child_status && !ownership_lost)
    {
        auto wait_result = wait_for_child(child);
        if (!wait_result)
        {
            if (wait_result.error().code == ECHILD)
            {
                child_guard.disarm();
            }
            if (!cleanup_failure)
            {
                cleanup_failure = std::move(wait_result.error());
            }
        }
        else
        {
            child_status = *wait_result;
            child_guard.disarm();
        }
    }

    if (child_error_size == sizeof(int))
    {
        int child_error = 0;
        std::memcpy(&child_error, child_error_bytes.data(), sizeof(child_error));
        return std::unexpected(system_error("child setup/exec failed", child_error));
    }
    if (primary_failure)
    {
        return std::unexpected(std::move(*primary_failure));
    }
    if (cleanup_failure)
    {
        return std::unexpected(std::move(*cleanup_failure));
    }

    const int status = *child_status;
    if (WIFEXITED(status))
    {
        result.exit_code = WEXITSTATUS(status);
    }
    else if (WIFSIGNALED(status))
    {
        result.exit_code = 128 + WTERMSIG(status);
    }
    else
    {
        return std::unexpected(ProcessError{
            .message = "child exited with an unsupported wait status",
            .code = ECHILD,
        });
    }
    return result;
}
} // namespace elysc::platform
