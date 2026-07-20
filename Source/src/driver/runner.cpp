#include "runner.hpp"

#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "lang/eval/intrinsic_registry.hpp"
#include "lang/module/module_loader.hpp"
#include "lang/module/module_registry.hpp"

#include <filesystem>
#include <iostream>
#include <memory>
#include <variant>

namespace elysc
{

namespace
{

int run_source_manager(std::shared_ptr<SourceManager> sm, bool print_result,
                       ModuleRegistry* module_reg, HostCapabilities capabilities,
                       std::filesystem::path host_root, SharedExecutionLimits limits)
{
    if (!limits)
    {
        limits = default_execution_limits();
    }
    ModuleRegistry default_module_reg;
    if (!module_reg)
    {
        default_module_reg.add_search_path(".");
        module_reg = &default_module_reg;
    }
    if (host_root.empty())
    {
        host_root = std::filesystem::current_path();
    }
    capabilities.stdout_limit = limits->process_stdout_bytes;
    capabilities.stderr_limit = limits->process_stderr_bytes;
    auto host = HostSession::create(capabilities, host_root);
    if (!host)
    {
        std::cerr << "error: " << host.error().message << '\n';
        return 1;
    }

    if (!sm || !sm->valid())
    {
        std::cerr << "error: " << (sm ? sm->error() : std::string_view{"source unavailable"})
                  << '\n';
        return 1;
    }
    DiagnosticEngine diag{limits};
    auto intrinsics = IntrinsicRegistry::from_standard_sources(diag);
    if (diag.has_errors())
    {
        diag.render(std::cerr, *sm);
        return 1;
    }
    ModuleLoader loader{*module_reg, intrinsics, nullptr, *host, limits};
    auto compiled = loader.compile_source_manager(sm, diag);
    if (!compiled || diag.has_errors())
    {
        diag.render(std::cerr, *sm);
        return 1;
    }

    auto result = loader.instantiate(compiled);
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
            diag.render(std::cerr, *sm);
        }
        return 2;
    }

    if (print_result && !result->value.is_nil())
    {
        std::cout << result->value.to_display() << '\n';
    }
    return 0;
}

} // namespace

int run_source(std::string_view source, std::string_view filename, bool print_result,
               ModuleRegistry* module_reg, HostCapabilities capabilities,
               std::filesystem::path host_root, SharedExecutionLimits limits)
{
    if (!limits)
    {
        limits = default_execution_limits();
    }
    auto sm = std::make_shared<SourceManager>(std::string{source}, std::string{filename}, limits);
    return run_source_manager(std::move(sm), print_result, module_reg, capabilities,
                              std::move(host_root), limits);
}

int run_file(std::string_view path, bool print_result, HostCapabilities capabilities,
             SharedExecutionLimits limits)
{
    if (!limits)
    {
        limits = default_execution_limits();
    }
    std::string err;
    auto sm = std::make_shared<SourceManager>(SourceManager::from_file(path, &err, limits));
    if (!err.empty())
    {
        std::cerr << "error: " << err << '\n';
        return 1;
    }
    // Set up a module registry with the file's directory as a search path
    ModuleRegistry mod_reg;
    namespace fs = std::filesystem;
    fs::path file_path{std::string{path}};
    fs::path host_root = file_path.parent_path();
    if (host_root.empty())
    {
        host_root = ".";
    }
    std::string dir = file_path.parent_path().string();
    if (!dir.empty()) mod_reg.add_search_path(dir);
    mod_reg.add_search_path(".");
    std::string package_error;
    if (!mod_reg.set_current_package_for_file(std::string{path}, &package_error))
    {
        std::cerr << "error: " << package_error << '\n';
        return 1;
    }

    return run_source_manager(std::move(sm), print_result, &mod_reg, capabilities, host_root,
                              limits);
}

} // namespace elysc
