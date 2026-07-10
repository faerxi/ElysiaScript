#include "driver/runner.hpp"
#include "driver/repl.hpp"

#include <iostream>
#include <string_view>

int main(int argc, char* argv[])
{
    if (argc == 1)
    {
        // No arguments → interactive REPL
        elysc::run_repl();
        return 0;
    }

    if (argc >= 2)
    {
        std::string_view arg1{argv[1]};

        if (arg1 == "--help" || arg1 == "-h")
        {
            std::cout << "Usage:\n"
                      << "  elysc               Launch interactive REPL\n"
                      << "  elysc <file.ely>    Execute a script file\n"
                      << "  elysc -e <code>     Evaluate an inline expression\n";
            return 0;
        }

        if (arg1 == "-e" && argc >= 3)
        {
            return elysc::run_source(argv[2], "<cmdline>", /*print_result=*/true);
        }

        return elysc::run_file(arg1, /*print_result=*/false);
    }

    std::cerr << "Usage: elysc [file.ely]\n";
    return 1;
}
