#pragma once

#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace elysc::platform
{
struct ProcessRequest
{
    std::string command;
    // Borrowed descriptor; run_process never closes it in the calling process.
    int working_directory_fd{-1};
    std::size_t stdout_limit{16U * 1024U * 1024U};
    std::size_t stderr_limit{16U * 1024U * 1024U};
    std::string shell_path{"/bin/sh"};
    std::optional<std::vector<std::string>> environment{std::nullopt};
};

struct ProcessResult
{
    std::string stdout_text;
    std::string stderr_text;
    int exit_code{0};
};

struct ProcessError
{
    std::string message;
    int code{0};
};

using ProcessRunResult = std::expected<ProcessResult, ProcessError>;

// Host-process contract:
// - run_process exclusively owns and reaps its direct child. Callers must not
//   install SA_NOCLDWAIT or concurrently reap that child (including waitpid(-1)).
//   If ownership is already lost and ECHILD is observable, run_process returns
//   an error without sending cleanup signals; portable POSIX has no atomic
//   "verify ownership and signal" operation for a competing external reaper.
// - On Darwin, libc fork is coordinated with run_process through pthread_atfork.
//   Code using spawn mechanisms that bypass pthread_atfork (including
//   posix_spawn) must not run concurrently with run_process because the public
//   macOS SDK has no atomic pipe-with-CLOEXEC creation API.
// - Operational failures are returned as ProcessError. std::bad_alloc may
//   propagate because ProcessResult and ProcessError own std::string values.
//   If allocation fails after fork, the armed child lifecycle guard still
//   terminates and reaps the child while the exception unwinds.
[[nodiscard]] ProcessRunResult run_process(const ProcessRequest& request);
} // namespace elysc::platform
