#include "module_runtime.hpp"

#include "diag/diagnostic.hpp"
#include "lang/eval/environment.hpp"
#include "lang/eval/environment_domain.hpp"
#include "lang/eval/evaluator.hpp"
#include "lang/module/module_loader.hpp"
#include "runtime/host_capabilities.hpp"

#include <atomic>
#include <utility>

namespace elysc
{

namespace
{
std::atomic<std::size_t> live_module_runtimes{0};
} // namespace

ActiveRuntimeCall::ActiveRuntimeCall(std::shared_ptr<RuntimeLifetimeToken> token,
                                     std::shared_ptr<ModuleRuntime> runtime, Evaluator* evaluator,
                                     std::thread::id acquiring_thread)
    : _token(std::move(token)), _runtime(std::move(runtime)), _evaluator(evaluator),
      _acquiring_thread(acquiring_thread)
{
}

ActiveRuntimeCall::~ActiveRuntimeCall()
{
    if (_token)
    {
        _token->release(_acquiring_thread);
    }
}

ActiveRuntimeCall::ActiveRuntimeCall(ActiveRuntimeCall&& other) noexcept
    : _token(std::exchange(other._token, {})), _runtime(std::exchange(other._runtime, {})),
      _evaluator(std::exchange(other._evaluator, nullptr)),
      _acquiring_thread(std::exchange(other._acquiring_thread, {}))
{
}

ActiveRuntimeCall& ActiveRuntimeCall::operator=(ActiveRuntimeCall&& other) noexcept
{
    if (this == &other)
    {
        return *this;
    }
    if (_token)
    {
        _token->release(_acquiring_thread);
    }
    _token = std::exchange(other._token, {});
    _runtime = std::exchange(other._runtime, {});
    _evaluator = std::exchange(other._evaluator, nullptr);
    _acquiring_thread = std::exchange(other._acquiring_thread, {});
    return *this;
}

ActiveRuntimeCall RuntimeLifetimeToken::try_acquire()
{
    std::scoped_lock lock{mutex};
    if (!accepting || evaluator == nullptr)
    {
        return {};
    }
    auto runtime_owner = runtime.lock();
    if (runtime_managed && !runtime_owner)
    {
        return {};
    }
    const auto acquiring_thread = std::this_thread::get_id();
    ++active_calls;
    ++active_threads[acquiring_thread];
    return ActiveRuntimeCall{shared_from_this(), std::move(runtime_owner), evaluator,
                             acquiring_thread};
}

void RuntimeLifetimeToken::release(std::thread::id acquiring_thread)
{
    std::scoped_lock lock{mutex};
    if (active_calls > 0)
    {
        --active_calls;
    }
    auto thread = active_threads.find(acquiring_thread);
    if (thread != active_threads.end() && --thread->second == 0)
    {
        active_threads.erase(thread);
    }
    if (active_calls == 0)
    {
        cv.notify_all();
    }
}

std::shared_ptr<ModuleRuntime> ModuleRuntime::create_detached(std::string module_path,
                                                              Detach detach,
                                                              std::shared_ptr<HostSession> host,
                                                              SharedExecutionLimits limits)
{
    auto runtime = std::shared_ptr<ModuleRuntime>{new ModuleRuntime{
        std::move(module_path), std::move(detach), std::move(host), std::move(limits)}};
    {
        std::scoped_lock lock{runtime->_token->mutex};
        runtime->_token->runtime = runtime;
        runtime->_token->runtime_managed = true;
    }
    return runtime;
}

ModuleRuntime::ModuleRuntime(std::string module_path, Detach detach,
                             std::shared_ptr<HostSession> host, SharedExecutionLimits limits)
    : _module_path(std::move(module_path)), _detach(std::move(detach)),
      _token(std::make_shared<RuntimeLifetimeToken>()),
      _diagnostic(std::make_unique<DiagnosticEngine>()),
      _environment_domain(std::make_shared<EnvironmentDomain>()),
      _environment(Environment::make_root(_environment_domain)),
      _evaluator(std::make_unique<Evaluator>(*_diagnostic, _environment, _token,
                                             _environment_domain, std::move(host),
                                             std::move(limits)))
{
    live_module_runtimes.fetch_add(1, std::memory_order_relaxed);
    std::scoped_lock lock{_token->mutex};
    _token->evaluator = _evaluator.get();
}

ModuleRuntime::~ModuleRuntime()
{
    close();
    live_module_runtimes.fetch_sub(1, std::memory_order_relaxed);
}

void ModuleRuntime::set_module_loader(ModuleLoader* loader)
{
    if (_evaluator)
    {
        _evaluator->set_module_loader(loader);
    }
    if (loader)
    {
        loader->attach_runtime(shared_from_this());
    }
}

void ModuleRuntime::clear_module_loader(const ModuleLoader* expected)
{
    if (_evaluator)
    {
        _evaluator->clear_module_loader(expected);
    }
}

void ModuleRuntime::close()
{
    [[maybe_unused]] auto keep_alive = weak_from_this().lock();
    {
        std::scoped_lock lock{_token->mutex};
        if (_token->active_threads.contains(std::this_thread::get_id()))
        {
            return;
        }
    }
    {
        std::unique_lock lock{_state_mutex};
        if (_state == ModuleRuntimeState::Closed)
        {
            return;
        }
        if (_state == ModuleRuntimeState::Closing)
        {
            _state_cv.wait(lock, [this] { return _state == ModuleRuntimeState::Closed; });
            return;
        }
        _state = ModuleRuntimeState::Closing;
    }

    {
        std::unique_lock lock{_token->mutex};
        _token->accepting = false;
        _token->cv.wait(lock, [this] { return _token->active_calls == 0; });
    }

    if (_evaluator)
    {
        _evaluator->shutdown_async();
    }
    if (_detach)
    {
        _detach(_module_path, this);
    }
    if (_environment_domain)
    {
        _environment_domain->teardown();
    }
    {
        std::scoped_lock lock{_token->mutex};
        _token->evaluator = nullptr;
    }

    _evaluator.reset();
    _environment.reset();
    _environment_domain.reset();
    _diagnostic.reset();

    {
        std::scoped_lock lock{_state_mutex};
        _state = ModuleRuntimeState::Closed;
    }
    _state_cv.notify_all();
}

ModuleRuntimeState ModuleRuntime::state() const
{
    std::scoped_lock lock{_state_mutex};
    return _state;
}

const std::shared_ptr<Environment>& ModuleRuntime::environment() const noexcept
{
    return _environment;
}

Evaluator* ModuleRuntime::evaluator() const noexcept
{
    return _evaluator.get();
}

std::weak_ptr<RuntimeLifetimeToken> ModuleRuntime::weak_token() const noexcept
{
    return _token;
}

std::size_t ModuleRuntime::live_instance_count() noexcept
{
    return live_module_runtimes.load(std::memory_order_relaxed);
}

} // namespace elysc
