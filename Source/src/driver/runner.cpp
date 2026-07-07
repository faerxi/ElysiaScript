#include "runner.hpp"

#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "lang/checker/checker.hpp"
#include "lang/eval/evaluator.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/module/module_registry.hpp"
#include "lang/parser/parser.hpp"

#include <filesystem>
#include <iostream>
#include <variant>

namespace elysc
{

int run_source(std::string_view source, std::string_view filename, bool print_result,
               ModuleRegistry* module_reg)
{
    ModuleRegistry default_module_reg;
    if (!module_reg)
    {
        default_module_reg.add_search_path(".");
        module_reg = &default_module_reg;
    }

    SourceManager sm{std::string{source}, std::string{filename}};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};

    auto program = parser.parse_program();
    if (diag.has_errors())
    {
        diag.render(std::cerr, sm);
        return 1;
    }

    // ── Type-checking phase ───────────────────────────────────────────────────
    TypeChecker checker{diag};
    checker.set_module_registry(module_reg);
    if (!checker.check(program) || diag.has_errors())
    {
        diag.render(std::cerr, sm);
        return 1;
    }

    // ── Evaluation phase ──────────────────────────────────────────────────────
    Evaluator eval{diag};
    eval.set_module_registry(module_reg);
    auto result = eval.eval_program(std::move(program));

    if (diag.has_errors())
    {
        diag.render(std::cerr, sm);
        return 1;
    }

    if (!result)
    {
        const auto& sig = result.error();
        if (std::holds_alternative<ThrowSignal>(sig))
        {
            std::cerr << "uncaught error: " << std::get<ThrowSignal>(sig).error.to_display()
                      << '\n';
        }
        else if (std::holds_alternative<RuntimeError>(sig))
        {
            const auto& re = std::get<RuntimeError>(sig);
            diag.error(re.span, re.message);
            diag.render(std::cerr, sm);
        }
        return 2;
    }

    if (print_result && !result->is_nil())
    {
        std::cout << result->to_display() << '\n';
    }
    return 0;
}

int run_file(std::string_view path, bool print_result)
{
    std::string err;
    auto sm = SourceManager::from_file(path, &err);
    if (!err.empty())
    {
        std::cerr << "error: " << err << '\n';
        return 1;
    }
    // Set up a module registry with the file's directory as a search path
    ModuleRegistry mod_reg;
    namespace fs = std::filesystem;
    fs::path file_path{std::string{path}};
    std::string dir = file_path.parent_path().string();
    if (!dir.empty()) mod_reg.add_search_path(dir);
    mod_reg.add_search_path(".");
    std::string package_error;
    if (!mod_reg.set_current_package_for_file(std::string{path}, &package_error))
    {
        std::cerr << "error: " << package_error << '\n';
        return 1;
    }

    return run_source(sm.source(), path, print_result, &mod_reg);
}

} // namespace elysc
