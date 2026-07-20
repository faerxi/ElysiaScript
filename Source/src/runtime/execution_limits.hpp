#pragma once

#include <cstddef>
#include <memory>

namespace elysc
{

struct ExecutionLimits
{
    static constexpr std::size_t default_process_stdout_bytes{16U * 1024U * 1024U};
    static constexpr std::size_t default_process_stderr_bytes{16U * 1024U * 1024U};

    std::size_t source_bytes{64U * 1024U * 1024U};
    std::size_t line_bytes{1U * 1024U * 1024U};
    std::size_t diagnostics{200U};
    std::size_t parser_recursion{256U};
    std::size_t checker_recursion{256U};
    std::size_t evaluator_recursion{256U};
    std::size_t ast_nodes{1'000'000U};
    std::size_t import_depth{64U};
    std::size_t modules_per_run{1'024U};
    std::size_t collection_elements{1'000'000U};
    std::size_t directory_entries{100'000U};
    std::size_t content_bytes{64U * 1024U * 1024U};
    std::size_t process_stdout_bytes{default_process_stdout_bytes};
    std::size_t process_stderr_bytes{default_process_stderr_bytes};
};

using SharedExecutionLimits = std::shared_ptr<const ExecutionLimits>;

[[nodiscard]] inline SharedExecutionLimits default_execution_limits()
{
    static const auto limits = std::make_shared<const ExecutionLimits>();
    return limits;
}

class RecursionGuard
{
  public:
    RecursionGuard(std::size_t& depth, std::size_t limit) noexcept : depth_(&depth)
    {
        if (depth < limit)
        {
            ++depth;
            entered_ = true;
        }
    }

    ~RecursionGuard()
    {
        if (entered_)
        {
            --*depth_;
        }
    }

    RecursionGuard(const RecursionGuard&) = delete;
    RecursionGuard& operator=(const RecursionGuard&) = delete;

    [[nodiscard]] explicit operator bool() const noexcept { return entered_; }

  private:
    std::size_t* depth_;
    bool entered_{false};
};

} // namespace elysc
