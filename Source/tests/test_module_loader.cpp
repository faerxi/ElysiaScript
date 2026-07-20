#include "support/pipeline_harness.hpp"
#include "support/temp_module_graph.hpp"

#include <gtest/gtest.h>

using namespace elysc;

TEST(ModuleLoaderPipeline, SourceAndImportUseSameCompiledPath)
{
    test::TempModuleGraph files{"pipeline_module_loader"};
    files.write("App.Core", "module App.Core\nexport let answer = 42\n");

    test::PipelineHarness harness{"import App.Core.answer\nanswer\n", "<pipeline-main>"};
    harness.add_search_path(files.root());

    auto result = harness.run();

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->value.as_int(), 42);
    auto snapshot = harness.registry().snapshot("App.Core");
    ASSERT_TRUE(snapshot.has_value());
    EXPECT_EQ(snapshot->state, ModuleState::Loaded);
    EXPECT_TRUE(snapshot->exports.contains("answer"));
}

TEST(ModuleLoaderPipeline, ImportMismatchFailsBeforeEvaluation)
{
    test::TempModuleGraph files{"pipeline_module_mismatch"};
    files.write("App.Core", "module App.Other\nexport let answer = 42\n");

    test::PipelineHarness harness{"import App.Core.answer\nanswer\n", "<pipeline-main>"};
    harness.add_search_path(files.root());

    auto result = harness.run();

    EXPECT_FALSE(result.has_value());
    EXPECT_TRUE(harness.diagnostic().has_errors());
}
