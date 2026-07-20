#include "cli_options.hpp"

namespace elysc
{
std::string_view command_line_help() noexcept
{
    return "Usage:\n"
           "  elysc [flags]               Launch interactive REPL\n"
           "  elysc [flags] <file.ely>    Execute a script file\n"
           "  elysc [flags] -e <code>     Evaluate an inline expression\n"
           "\n"
           "Host access is denied by default. Available grants:\n"
           "  --allow-shell              Allow /bin/sh command execution\n"
           "  --allow-env                Allow environment variable reads\n"
           "  --allow-fs-outside-root    Allow filesystem access outside the session root\n";
}

std::expected<CommandLineOptions, std::string>
parse_command_line(std::span<const std::string_view> arguments)
{
    CommandLineOptions options;
    std::size_t index = 0;
    while (index < arguments.size())
    {
        const auto argument = arguments[index];
        if (argument == "--allow-shell")
        {
            options.capabilities.allow_shell = true;
        }
        else if (argument == "--allow-env")
        {
            options.capabilities.allow_environment = true;
        }
        else if (argument == "--allow-fs-outside-root")
        {
            options.capabilities.allow_fs_outside_root = true;
        }
        else
        {
            break;
        }
        ++index;
    }

    if (index == arguments.size())
    {
        return options;
    }

    const auto mode = arguments[index++];
    if (mode == "--help" || mode == "-h")
    {
        if (index != arguments.size())
        {
            return std::unexpected("unexpected argument after help");
        }
        options.mode = CommandMode::Help;
        return options;
    }
    if (mode == "-e")
    {
        if (index == arguments.size())
        {
            return std::unexpected("missing code after '-e'");
        }
        options.mode = CommandMode::Evaluate;
        options.argument = arguments[index++];
        if (index != arguments.size())
        {
            return std::unexpected("unexpected argument after evaluation code");
        }
        return options;
    }
    if (mode.starts_with('-'))
    {
        return std::unexpected("unknown option '" + std::string{mode} + "'");
    }
    options.mode = CommandMode::File;
    options.argument = mode;
    if (index != arguments.size())
    {
        return std::unexpected("unexpected argument after script path");
    }
    return options;
}
} // namespace elysc
