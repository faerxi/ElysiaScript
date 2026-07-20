#include "driver/runner.hpp"
#include "support/temp_module_graph.hpp"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>

using namespace elysc;

TEST(RunnerPipeline, RunFileUsesMainFileDirectoryForImports)
{
    test::TempModuleGraph files{"runner_pipeline_import"};
    files.write("App.Core", "module App.Core\nexport let answer = 42\n");
    const auto main_path = files.root() / "main.ely";
    std::ofstream{main_path} << "import App.Core.answer\nanswer\n";

    EXPECT_EQ(run_file(main_path.string()), 0);
}

TEST(RunnerPipeline, RunSourceAndRunFileBothRejectBadImportDeclaration)
{
    test::TempModuleGraph files{"runner_pipeline_mismatch"};
    files.write("App.Core", "module App.Other\nexport let answer = 42\n");
    const auto main_path = files.root() / "main.ely";
    std::ofstream{main_path} << "import App.Core.answer\nanswer\n";

    EXPECT_NE(run_file(main_path.string()), 0);

    ModuleRegistry registry;
    registry.add_search_path(files.root().string());
    EXPECT_NE(run_source("import App.Core.answer\nanswer\n", "<runner-source>", false, &registry),
              0);
}
