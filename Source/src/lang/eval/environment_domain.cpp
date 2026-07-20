#include "environment_domain.hpp"

#include "environment.hpp"

#include <algorithm>

namespace elysc
{

void EnvironmentDomain::register_environment(const std::shared_ptr<Environment>& environment)
{
    if (!environment)
    {
        return;
    }
    std::scoped_lock lock{_mutex};
    if (_torn_down)
    {
        environment->clear_for_teardown();
        return;
    }
    std::erase_if(_environments, [](const auto& weak) { return weak.expired(); });
    _environments.emplace_back(environment);
}

void EnvironmentDomain::teardown()
{
    std::vector<std::shared_ptr<Environment>> environments;
    {
        std::scoped_lock lock{_mutex};
        if (_torn_down)
        {
            return;
        }
        _torn_down = true;
        environments.reserve(_environments.size());
        for (const auto& weak : _environments)
        {
            if (auto environment = weak.lock())
            {
                environments.push_back(std::move(environment));
            }
        }
        _environments.clear();
    }
    for (const auto& environment : environments)
    {
        environment->clear_for_teardown();
    }
}

} // namespace elysc
