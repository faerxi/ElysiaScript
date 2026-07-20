#pragma once

#include <memory>
#include <mutex>
#include <vector>

namespace elysc
{

class Environment;

class EnvironmentDomain : public std::enable_shared_from_this<EnvironmentDomain>
{
  public:
    void register_environment(const std::shared_ptr<Environment>& environment);
    void teardown();

  private:
    std::mutex _mutex;
    std::vector<std::weak_ptr<Environment>> _environments;
    bool _torn_down{false};
};

} // namespace elysc
