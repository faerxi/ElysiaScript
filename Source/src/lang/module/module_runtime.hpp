#pragma once

#include "runtime/execution_limits.hpp"
#include "runtime/host_capabilities.hpp"

#include <condition_variable>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace elysc
{

class DiagnosticEngine;
class Environment;
class EnvironmentDomain;
class Evaluator;
class ModuleLoader;
class ModuleRuntime;
struct RuntimeLifetimeToken;

class ActiveRuntimeCall
{
  public:
    ActiveRuntimeCall() = default;
    ~ActiveRuntimeCall();
    ActiveRuntimeCall(const ActiveRuntimeCall&) = delete;
    ActiveRuntimeCall& operator=(const ActiveRuntimeCall&) = delete;
    ActiveRuntimeCall(ActiveRuntimeCall&& other) noexcept;
    ActiveRuntimeCall& operator=(ActiveRuntimeCall&& other) noexcept;

    [[nodiscard]] explicit operator bool() const noexcept { return _evaluator != nullptr; }
    [[nodiscard]] Evaluator* evaluator() const noexcept { return _evaluator; }

  private:
    friend struct RuntimeLifetimeToken;
    ActiveRuntimeCall(std::shared_ptr<RuntimeLifetimeToken> token,
                      std::shared_ptr<ModuleRuntime> runtime, Evaluator* evaluator,
                      std::thread::id acquiring_thread);

    std::shared_ptr<RuntimeLifetimeToken> _token;
    std::shared_ptr<ModuleRuntime> _runtime;
    Evaluator* _evaluator{nullptr};
    std::thread::id _acquiring_thread;
};

struct RuntimeLifetimeToken : std::enable_shared_from_this<RuntimeLifetimeToken>
{
    [[nodiscard]] ActiveRuntimeCall try_acquire();

  private:
    friend class ActiveRuntimeCall;
    friend class Evaluator;
    friend class ModuleRuntime;

    void release(std::thread::id acquiring_thread);

    std::mutex mutex;
    std::condition_variable cv;
    std::size_t active_calls{0};
    std::map<std::thread::id, std::size_t> active_threads;
    std::weak_ptr<ModuleRuntime> runtime;
    bool runtime_managed{false};
    bool accepting{true};
    Evaluator* evaluator{nullptr};
};

enum class ModuleRuntimeState
{
    Running,
    Closing,
    Closed,
};

class ModuleRuntime : public std::enable_shared_from_this<ModuleRuntime>
{
  public:
    using Detach = std::function<void(const std::string&, const ModuleRuntime*)>;

    [[nodiscard]] static std::shared_ptr<ModuleRuntime>
    create_detached(std::string module_path, Detach detach = {},
                    std::shared_ptr<HostSession> host = {}, SharedExecutionLimits limits = {});
    ~ModuleRuntime();

    ModuleRuntime(const ModuleRuntime&) = delete;
    ModuleRuntime& operator=(const ModuleRuntime&) = delete;

    void close();
    void set_module_loader(ModuleLoader* loader);
    void clear_module_loader(const ModuleLoader* expected);
    [[nodiscard]] ModuleRuntimeState state() const;
    [[nodiscard]] const std::shared_ptr<Environment>& environment() const noexcept;
    [[nodiscard]] Evaluator* evaluator() const noexcept;
    [[nodiscard]] std::weak_ptr<RuntimeLifetimeToken> weak_token() const noexcept;
    [[nodiscard]] static std::size_t live_instance_count() noexcept;

  private:
    ModuleRuntime(std::string module_path, Detach detach, std::shared_ptr<HostSession> host,
                  SharedExecutionLimits limits);

    std::string _module_path;
    Detach _detach;
    std::shared_ptr<RuntimeLifetimeToken> _token;
    mutable std::mutex _state_mutex;
    std::condition_variable _state_cv;
    ModuleRuntimeState _state{ModuleRuntimeState::Running};
    std::unique_ptr<DiagnosticEngine> _diagnostic;
    std::shared_ptr<EnvironmentDomain> _environment_domain;
    std::shared_ptr<Environment> _environment;
    std::unique_ptr<Evaluator> _evaluator;
};

} // namespace elysc
