#include "lang/module/module_runtime.hpp"
#include "lang/eval/environment.hpp"

#include <gtest/gtest.h>

using namespace elysc;

TEST(RuntimeLifecycle, RepeatedCreateDestroyDoesNotLeakLiveRuntimes)
{
    const auto baseline = ModuleRuntime::live_instance_count();
    const auto environment_baseline = Environment::live_instance_count();
    for (int iteration = 0; iteration < 1000; ++iteration)
    {
        auto runtime = ModuleRuntime::create_detached("Lifecycle.Test");
        std::weak_ptr<Environment> weak_environment = runtime->environment();
        ASSERT_EQ(ModuleRuntime::live_instance_count(), baseline + 1);
        ASSERT_GT(Environment::live_instance_count(), environment_baseline);
        ASSERT_FALSE(weak_environment.expired());
        runtime->close();
        runtime.reset();
        ASSERT_EQ(ModuleRuntime::live_instance_count(), baseline);
        ASSERT_EQ(Environment::live_instance_count(), environment_baseline);
        ASSERT_TRUE(weak_environment.expired());
    }
    EXPECT_EQ(ModuleRuntime::live_instance_count(), baseline);
    EXPECT_EQ(Environment::live_instance_count(), environment_baseline);
}
