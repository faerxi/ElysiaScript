#include "evaluator.hpp"

#include <algorithm>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace elysc
{

void Evaluator::shutdown_async()
{
    if (_async_executor)
    {
        _async_executor->shutdown();
        _async_executor.reset();
    }
}

EvalResult Evaluator::AsyncExecutorContext::execute(AsyncTaskPayload payload,
                                                    std::shared_ptr<AsyncTaskTerminal> terminal,
                                                    SourceSpan span)
{
    Evaluator* owner = nullptr;
    {
        std::scoped_lock lock(mutex);
        owner = evaluator;
    }
    if (!owner)
    {
        if (terminal)
        {
            std::scoped_lock lock(terminal->mutex);
            terminal->value_is_runtime_error = true;
            terminal->runtime_error_message = "async executor stopped";
            terminal->runtime_error_span = span;
            terminal->completed = true;
        }
        return runtime_err("async executor stopped", span);
    }
    return owner->execute_async_task_body(std::move(payload), std::move(terminal), span);
}

void Evaluator::AsyncExecutorContext::register_task(std::shared_ptr<AsyncTaskHandle> task)
{
    std::scoped_lock lock(mutex);
    prune_expired_tasks_locked();
    tasks.push_back(task);
}

void Evaluator::AsyncExecutorContext::prune_expired_tasks_locked()
{
    std::erase_if(tasks, [](const std::weak_ptr<AsyncTaskHandle>& task) { return task.expired(); });
}

void Evaluator::AsyncExecutorContext::shutdown()
{
    std::vector<std::shared_ptr<AsyncTaskHandle>> pending;
    {
        std::scoped_lock lock(mutex);
        pending.reserve(tasks.size());
        for (const auto& task : tasks)
        {
            if (auto handle = task.lock())
            {
                pending.push_back(std::move(handle));
            }
        }
        tasks.clear();
    }
    for (const auto& task : pending)
    {
        if (task)
        {
            task->wait();
        }
    }
    pending.clear();
    {
        std::scoped_lock lock(mutex);
        evaluator = nullptr;
    }
}

EvalResult Evaluator::force_async(Value& value, SourceSpan span)
{
    if (value.kind() != ValueKind::Async)
    {
        return ok(value);
    }
    auto& async = value.as_async();
    bool wait_for_running_task = false;
    {
        std::scoped_lock lock(async.task_mutex);
        if (async.state == AsyncState::Running && async.host_task)
        {
            wait_for_running_task = true;
        }
    }
    if (wait_for_running_task)
    {
        return await_async_task(async, span);
    }
    {
        std::scoped_lock lock(async.task_mutex);
        if (async.value_is_runtime_error)
        {
            return runtime_err(async.runtime_error_message, async.runtime_error_span);
        }
        if (async.value)
        {
            if (async.value_is_throw)
            {
                return throw_err(*async.value);
            }
            return ok(*async.value);
        }
        if (!async.callable || async.callable->kind() != ValueKind::Closure)
        {
            return ok(Value::nil());
        }
    }
    return dispatch_async_task(async, span, true);
}

AsyncRunPolicy Evaluator::select_async_run_policy(const AsyncVal& async) const
{
    if (std::any_of(async.ref_sources.begin(), async.ref_sources.end(),
                    [](const std::string& source) { return !source.empty(); }))
    {
        return AsyncRunPolicy::InlineOnly;
    }
    if (async.callable && async.callable->kind() == ValueKind::Closure)
    {
        const auto& closure = async.callable->as_closure();
        if (closure.env && closure.env->has_mutable_binding())
        {
            return AsyncRunPolicy::InlineOnly;
        }
    }
    return AsyncRunPolicy::HostWorkerEligible;
}

EvalResult Evaluator::dispatch_async_task(AsyncVal& async, SourceSpan span, bool wait)
{
    async.run_policy = select_async_run_policy(async);
    switch (async.run_policy)
    {
        case AsyncRunPolicy::InlineOnly:
            return run_async_task_inline(async, span);
        case AsyncRunPolicy::HostWorkerEligible:
            return start_async_task_host_worker(async, span, wait);
    }
    return run_async_task_inline(async, span);
}

EvalResult Evaluator::run_async_task_inline(AsyncVal& async, SourceSpan span)
{
    {
        std::scoped_lock lock(async.task_mutex);
        if (async.state == AsyncState::Running)
        {
            return runtime_err("recursive async await", span);
        }
        async.state = AsyncState::Running;
    }
    return execute_async_task_body(async, span);
}

EvalResult Evaluator::start_async_task_host_worker(AsyncVal& async, SourceSpan span, bool wait)
{
    bool should_await = false;
    {
        std::scoped_lock lock(async.task_mutex);
        if (async.state == AsyncState::Running)
        {
            should_await = wait;
        }
        else if (async.state == AsyncState::Ready)
        {
            should_await = wait;
        }
        else
        {
            if (!async.callable || async.callable->kind() != ValueKind::Closure)
            {
                async.value = std::make_shared<Value>(Value::nil());
                async.state = AsyncState::Ready;
                should_await = wait;
                return should_await ? await_async_task(async, span) : ok(Value::nil());
            }
            AsyncTaskPayload payload{.callable = std::move(*async.callable),
                                     .args = std::move(async.args),
                                     .arg_names = std::move(async.arg_names),
                                     .call_site = async.call_site,
                                     .caller_env = std::move(async.caller_env),
                                     .ref_sources = std::move(async.ref_sources)};
            async.callable.reset();
            async.state = AsyncState::Running;
            auto task = std::make_shared<AsyncTaskHandle>();
            task->terminal = std::make_shared<AsyncTaskTerminal>();
            auto terminal = task->terminal;
            auto executor = _async_executor;
            task->task =
                std::async(std::launch::async,
                           [executor, payload = std::move(payload), terminal, span]() mutable
                           { (void)executor->execute(std::move(payload), terminal, span); });
            async.host_task = task;
            executor->register_task(std::move(task));
            should_await = wait;
        }
    }
    return should_await ? await_async_task(async, span) : ok(Value::nil());
}

EvalResult Evaluator::await_async_task(AsyncVal& async, SourceSpan span)
{
    std::shared_ptr<AsyncTaskHandle> task;
    {
        std::scoped_lock lock(async.task_mutex);
        if (async.host_task)
        {
            task = std::move(async.host_task);
        }
    }
    if (task)
    {
        task->wait();
        apply_async_terminal(async, task->terminal);
    }
    {
        std::scoped_lock lock(async.task_mutex);
        if (async.value_is_runtime_error)
        {
            return runtime_err(async.runtime_error_message, async.runtime_error_span);
        }
        if (async.value)
        {
            if (async.value_is_throw)
            {
                return throw_err(*async.value);
            }
            return ok(*async.value);
        }
    }
    return runtime_err("async task did not complete", span);
}

void Evaluator::apply_async_terminal(AsyncVal& async,
                                     const std::shared_ptr<AsyncTaskTerminal>& terminal)
{
    if (!terminal)
    {
        return;
    }
    std::shared_ptr<Value> value;
    bool completed = false;
    bool value_is_throw = false;
    bool value_is_runtime_error = false;
    std::string runtime_error_message;
    SourceSpan runtime_error_span;
    {
        std::scoped_lock terminal_lock(terminal->mutex);
        completed = terminal->completed;
        value = terminal->value;
        value_is_throw = terminal->value_is_throw;
        value_is_runtime_error = terminal->value_is_runtime_error;
        runtime_error_message = terminal->runtime_error_message;
        runtime_error_span = terminal->runtime_error_span;
    }
    if (!completed)
    {
        return;
    }
    std::scoped_lock async_lock(async.task_mutex);
    async.value = std::move(value);
    async.value_is_throw = value_is_throw;
    async.value_is_runtime_error = value_is_runtime_error;
    async.runtime_error_message = std::move(runtime_error_message);
    async.runtime_error_span = runtime_error_span;
    async.state = AsyncState::Ready;
}

EvalResult Evaluator::execute_async_task_body(AsyncVal& async, SourceSpan span)
{
    Value callable;
    std::vector<Value> args;
    std::vector<std::string> arg_names;
    SourceSpan call_site;
    std::shared_ptr<Environment> caller_env;
    std::vector<std::string> ref_sources;
    {
        std::scoped_lock lock(async.task_mutex);
        if (!async.callable || async.callable->kind() != ValueKind::Closure)
        {
            async.value = std::make_shared<Value>(Value::nil());
            async.state = AsyncState::Ready;
            return ok(*async.value);
        }
        callable = std::move(*async.callable);
        async.callable.reset();
        args = std::move(async.args);
        arg_names = std::move(async.arg_names);
        call_site = async.call_site;
        caller_env = std::move(async.caller_env);
        ref_sources = std::move(async.ref_sources);
    }
    auto result = call_closure(callable.as_closure(), std::move(args), std::move(arg_names),
                               call_site, caller_env.get(), std::move(ref_sources), true);
    std::scoped_lock lock(async.task_mutex);
    if (!result)
    {
        if (std::holds_alternative<ThrowSignal>(result.error()))
        {
            async.value = std::make_shared<Value>(std::get<ThrowSignal>(result.error()).error);
            async.value_is_throw = true;
            async.state = AsyncState::Ready;
            async.callable.reset();
        }
        else if (std::holds_alternative<RuntimeError>(result.error()))
        {
            const auto& err = std::get<RuntimeError>(result.error());
            async.value_is_runtime_error = true;
            async.runtime_error_message = err.message;
            async.runtime_error_span = err.span;
            async.state = AsyncState::Ready;
            async.callable.reset();
        }
        return result;
    }
    Value ready = std::move(*result);
    if (ready.kind() == ValueKind::Async)
    {
        auto forced = force_async(ready, span);
        if (!forced)
        {
            return forced;
        }
        ready = std::move(*forced);
    }
    async.value = std::make_shared<Value>(std::move(ready));
    async.state = AsyncState::Ready;
    async.callable.reset();
    return ok(*async.value);
}

EvalResult Evaluator::execute_async_task_body(AsyncTaskPayload payload,
                                              std::shared_ptr<AsyncTaskTerminal> terminal,
                                              SourceSpan span)
{
    if (!terminal)
    {
        return runtime_err("async task terminal missing", span);
    }
    auto finish_runtime_error = [&](std::string message, SourceSpan error_span) -> EvalResult
    {
        std::scoped_lock lock(terminal->mutex);
        terminal->value_is_runtime_error = true;
        terminal->runtime_error_message = std::move(message);
        terminal->runtime_error_span = error_span;
        terminal->completed = true;
        return runtime_err(terminal->runtime_error_message, terminal->runtime_error_span);
    };
    auto finish_throw = [&](Value error) -> EvalResult
    {
        std::scoped_lock lock(terminal->mutex);
        terminal->value = std::make_shared<Value>(std::move(error));
        terminal->value_is_throw = true;
        terminal->completed = true;
        return throw_err(*terminal->value);
    };
    auto finish_value = [&](Value value) -> EvalResult
    {
        std::scoped_lock lock(terminal->mutex);
        terminal->value = std::make_shared<Value>(std::move(value));
        terminal->completed = true;
        return ok(*terminal->value);
    };

    if (payload.callable.kind() != ValueKind::Closure)
    {
        return finish_value(Value::nil());
    }
    auto result = call_closure(payload.callable.as_closure(), std::move(payload.args),
                               std::move(payload.arg_names), payload.call_site,
                               payload.caller_env.get(), std::move(payload.ref_sources), true);
    if (!result)
    {
        if (std::holds_alternative<ThrowSignal>(result.error()))
        {
            return finish_throw(std::get<ThrowSignal>(result.error()).error);
        }
        if (std::holds_alternative<RuntimeError>(result.error()))
        {
            const auto& err = std::get<RuntimeError>(result.error());
            return finish_runtime_error(err.message, err.span);
        }
        return result;
    }
    Value ready = std::move(*result);
    if (ready.kind() == ValueKind::Async)
    {
        auto forced = force_async(ready, span);
        if (!forced)
        {
            if (std::holds_alternative<ThrowSignal>(forced.error()))
            {
                return finish_throw(std::get<ThrowSignal>(forced.error()).error);
            }
            if (std::holds_alternative<RuntimeError>(forced.error()))
            {
                const auto& err = std::get<RuntimeError>(forced.error());
                return finish_runtime_error(err.message, err.span);
            }
            return forced;
        }
        ready = std::move(*forced);
    }
    return finish_value(std::move(ready));
}

EvalResult Evaluator::launch_async(Value& value, SourceSpan span)
{
    if (value.kind() != ValueKind::Async)
    {
        return ok(value);
    }
    auto& async = value.as_async();
    if (async.state != AsyncState::Pending)
    {
        return ok(value);
    }
    auto result = dispatch_async_task(async, span, false);
    if (!result && std::holds_alternative<ThrowSignal>(result.error()))
    {
        return ok(value);
    }
    if (!result)
    {
        return result;
    }
    return ok(value);
}

} // namespace elysc
