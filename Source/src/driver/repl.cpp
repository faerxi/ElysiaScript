#include "repl.hpp"

#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "lang/ast/printer.hpp"
#include "lang/eval/intrinsic_registry.hpp"
#include "lang/module/module_loader.hpp"
#include "lang/module/module_registry.hpp"
#include "lang/module/module_runtime.hpp"

#include <iostream>
#include <string>
#include <variant>

namespace elysc
{

void run_repl(HostCapabilities capabilities, std::filesystem::path host_root,
              SharedExecutionLimits limits)
{
    std::cout << "ElysiaScript REPL  (type :help for commands, :quit to exit)\n";

    if (host_root.empty())
    {
        host_root = std::filesystem::current_path();
    }
    auto host = HostSession::create(capabilities, host_root);
    if (!host)
    {
        std::cerr << "error: " << host.error().message << '\n';
        return;
    }

    ModuleRegistry module_reg;
    module_reg.add_search_path(".");
    DiagnosticEngine setup_diag;
    auto intrinsics = IntrinsicRegistry::from_standard_sources(setup_diag);
    if (setup_diag.has_errors())
    {
        std::cerr << "error: failed to initialize standard intrinsics\n";
        return;
    }
    ModuleLoader loader{module_reg, intrinsics, nullptr, *host, limits};
    auto session = ModuleRuntime::create_detached("<repl>", {}, *host, limits);
    session->set_module_loader(&loader);
    std::size_t entry_number = 0;

    while (true)
    {
        std::cout << ">>> " << std::flush;

        std::string line;
        if (!std::getline(std::cin, line))
        {
            break;
        }
        if (line.empty())
        {
            continue;
        }

        // Meta-commands
        if (line == ":quit" || line == ":q")
        {
            break;
        }
        if (line == ":help")
        {
            std::cout << "  :quit  :q    exit\n"
                      << "  :ast   print AST of next expression\n"
                      << "  :type  print type of next expression\n"
                      << "  :unload <module>  unload an imported module runtime\n"
                      << "  :clear_session    clear imported module runtimes and REPL state\n";
            continue;
        }
        if (line.starts_with(":unload "))
        {
            auto module_path = line.substr(8);
            if (loader.unload(module_path))
            {
                std::cout << "unloaded " << module_path << '\n';
            }
            else
            {
                std::cout << "module not loaded: " << module_path << '\n';
            }
            continue;
        }
        if (line == ":clear_session")
        {
            loader.clear_session();
            session->close();
            session = ModuleRuntime::create_detached("<repl>", {}, *host, limits);
            session->set_module_loader(&loader);
            std::cout << "session cleared\n";
            continue;
        }

        bool dump_ast = false;
        bool show_type = false;
        if (line.starts_with(":ast "))
        {
            dump_ast = true;
            line = line.substr(5);
        }
        if (line.starts_with(":type "))
        {
            show_type = true;
            line = line.substr(6);
        }

        // Multi-line: keep reading while last char is '{' or '\\'
        while (!line.empty() && (line.back() == '{' || line.back() == '\\'))
        {
            if (line.back() == '\\')
            {
                line.pop_back();
            }
            std::cout << "... " << std::flush;
            std::string cont;
            if (!std::getline(std::cin, cont))
            {
                break;
            }
            line += '\n' + cont;
        }

        SourceManager sm{line, "<repl>"};
        DiagnosticEngine diag; // fresh per line
        auto entry_name = "<repl:" + std::to_string(++entry_number) + ">";
        auto compiled = loader.compile_source(line, entry_name, diag);
        if (!compiled || diag.has_errors())
        {
            diag.render(std::cerr, sm);
            continue;
        }

        if (dump_ast)
        {
            std::cout << ast::dump(*compiled->expanded_program);
            continue;
        }

        auto result = loader.evaluate_in(compiled, *session);

        if (!result)
        {
            const auto& sig = result.error();
            if (std::holds_alternative<ThrowSignal>(sig))
            {
                std::cerr << "error: " << std::get<ThrowSignal>(sig).error.to_display() << '\n';
            }
            else if (std::holds_alternative<RuntimeError>(sig))
            {
                std::cerr << "error: " << std::get<RuntimeError>(sig).message << '\n';
            }
            else if (std::holds_alternative<ReturnSignal>(sig))
            {
                std::cout << std::get<ReturnSignal>(sig).value.to_display() << '\n';
            }
            continue;
        }

        if (!result->is_nil())
        {
            if (show_type)
            {
                std::cout << result->type_name() << '\n';
            }
            else
            {
                std::cout << result->to_display() << '\n';
            }
        }
    }
    session->close();
    std::cout << "\nBye!\n";
}

} // namespace elysc
