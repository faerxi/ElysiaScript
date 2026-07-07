#include "repl.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/parser/parser.hpp"
#include "lang/checker/checker.hpp"
#include "lang/eval/evaluator.hpp"
#include "diag/source_manager.hpp"
#include "diag/diagnostic.hpp"
#include "lang/ast/printer.hpp"
#include "lang/module/module_registry.hpp"

#include <iostream>
#include <string>
#include <variant>

namespace elysc {

void run_repl() {
    std::cout << "ElysiaScript REPL  (type :help for commands, :quit to exit)\n";

    DiagnosticEngine persistent_diag;
    ModuleRegistry module_reg;
    module_reg.add_search_path(".");
    Evaluator evaluator{persistent_diag};
    evaluator.set_module_registry(&module_reg);

    while (true) {
        std::cout << ">>> " << std::flush;

        std::string line;
        if (!std::getline(std::cin, line)) { break; }
        if (line.empty()) { continue; }

        // Meta-commands
        if (line == ":quit" || line == ":q") { break; }
        if (line == ":help") {
            std::cout << "  :quit  :q    exit\n"
                      << "  :ast   print AST of next expression\n"
                      << "  :type  print type of next expression\n";
            continue;
        }

        bool dump_ast  = false;
        bool show_type = false;
        if (line.starts_with(":ast "))  { dump_ast  = true; line = line.substr(5); }
        if (line.starts_with(":type ")) { show_type = true; line = line.substr(6); }

        // Multi-line: keep reading while last char is '{' or '\\'
        while (!line.empty() && (line.back() == '{' || line.back() == '\\')) {
            if (line.back() == '\\') { line.pop_back(); }
            std::cout << "... " << std::flush;
            std::string cont;
            if (!std::getline(std::cin, cont)) { break; }
            line += '\n' + cont;
        }

        SourceManager sm{line, "<repl>"};
        DiagnosticEngine diag;  // fresh per line
        Lexer  lexer{sm, diag};
        Parser parser{lexer, diag};

        auto program = parser.parse_program();

        if (diag.has_errors()) { diag.render(std::cerr, sm); continue; }

        if (dump_ast) {
            std::cout << ast::dump(program);
            continue;
        }

        // Type check (warnings only in REPL — don't abort on type errors)
        {
            DiagnosticEngine type_diag;
            TypeChecker checker{type_diag};
            checker.set_module_registry(&module_reg);
            if (!checker.check(program) || type_diag.has_errors()) {
                type_diag.render(std::cerr, sm);
                continue;
            }
        }

        auto result = evaluator.eval_program(std::move(program));
        // persistent_diag accumulates — render only new errors (none if succeeded)

        if (!result) {
            const auto& sig = result.error();
            if (std::holds_alternative<ThrowSignal>(sig)) {
                std::cerr << "error: " << std::get<ThrowSignal>(sig).error.to_display() << '\n';
            } else if (std::holds_alternative<RuntimeError>(sig)) {
                std::cerr << "error: " << std::get<RuntimeError>(sig).message << '\n';
            } else if (std::holds_alternative<ReturnSignal>(sig)) {
                std::cout << std::get<ReturnSignal>(sig).value.to_display() << '\n';
            }
            continue;
        }

        if (!result->is_nil()) {
            if (show_type) {
                std::cout << result->type_name() << '\n';
            } else {
                std::cout << result->to_display() << '\n';
            }
        }
    }
    std::cout << "\nBye!\n";
}

}  // namespace elysc
