#include "driver/cli_options.hpp"
#include "driver/repl.hpp"
#include "driver/runner.hpp"

#include <iostream>
#include <span>
#include <string_view>
#include <vector>

int main(int argc, char* argv[])
{
    std::vector<std::string_view> arguments;
    arguments.reserve(static_cast<std::size_t>(argc > 0 ? argc - 1 : 0));
    for (int index = 1; index < argc; ++index)
    {
        arguments.emplace_back(argv[index]);
    }

    auto options = elysc::parse_command_line(std::span<const std::string_view>{arguments});
    if (!options)
    {
        std::cerr << "error: " << options.error() << '\n';
        std::cerr << elysc::command_line_help();
        return 1;
    }

    switch (options->mode)
    {
        case elysc::CommandMode::Help:
            std::cout << elysc::command_line_help();
            return 0;
        case elysc::CommandMode::Repl:
            elysc::run_repl(options->capabilities);
            return 0;
        case elysc::CommandMode::Evaluate:
            return elysc::run_source(options->argument, "<cmdline>", /*print_result=*/true, nullptr,
                                     options->capabilities);
        case elysc::CommandMode::File:
            return elysc::run_file(options->argument, /*print_result=*/false,
                                   options->capabilities);
    }
    return 1;
}
