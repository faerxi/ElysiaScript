#pragma once

#include "runtime/host_capabilities.hpp"

#include <expected>
#include <span>
#include <string>
#include <string_view>

namespace elysc
{
enum class CommandMode
{
    Repl,
    File,
    Evaluate,
    Help,
};

struct CommandLineOptions
{
    CommandMode mode{CommandMode::Repl};
    HostCapabilities capabilities;
    std::string argument;
};

[[nodiscard]] std::expected<CommandLineOptions, std::string>
parse_command_line(std::span<const std::string_view> arguments);
[[nodiscard]] std::string_view command_line_help() noexcept;
} // namespace elysc
