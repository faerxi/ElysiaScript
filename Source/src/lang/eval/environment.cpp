#include "environment.hpp"

#include "environment_domain.hpp"

#include <atomic>
#include <ranges>

namespace elysc
{

namespace
{
std::atomic<std::size_t> live_environments{0};
} // namespace

Environment::Environment()
{
    live_environments.fetch_add(1, std::memory_order_relaxed);
}

Environment::~Environment()
{
    live_environments.fetch_sub(1, std::memory_order_relaxed);
}

std::size_t Environment::live_instance_count() noexcept
{
    return live_environments.load(std::memory_order_relaxed);
}

std::shared_ptr<Environment> Environment::make_root()
{
    return std::shared_ptr<Environment>(new Environment{});
}

std::shared_ptr<Environment> Environment::make_root(std::shared_ptr<EnvironmentDomain> domain)
{
    auto env = std::shared_ptr<Environment>(new Environment{});
    env->_domain = domain;
    if (domain)
    {
        domain->register_environment(env);
    }
    return env;
}

std::shared_ptr<Environment> Environment::make_child(std::shared_ptr<Environment> parent)
{
    auto domain = parent ? parent->domain() : nullptr;
    return make_child(std::move(parent), std::move(domain));
}

std::shared_ptr<Environment> Environment::make_child(std::shared_ptr<Environment> parent,
                                                     std::shared_ptr<EnvironmentDomain> domain)
{
    auto env = std::shared_ptr<Environment>(new Environment{});
    env->_parent = std::move(parent);
    env->_domain = domain;
    if (domain)
    {
        domain->register_environment(env);
    }
    return env;
}

void Environment::define_value_entity(std::string const& name, Value val, bool is_mut)
{
    auto slot = std::make_shared<Slot>(std::move(val), is_mut);
    std::scoped_lock lock(_mutex);
    _bindings.insert_or_assign(name, std::move(slot));
}

void Environment::define(std::string const& name, Value val, bool is_mut)
{
    define_value_entity(name, std::move(val), is_mut);
}

bool Environment::assign(std::string const& name, Value val)
{
    auto* env = this;
    while (env)
    {
        std::shared_ptr<Slot> slot;
        {
            std::scoped_lock lock(env->_mutex);
            if (auto it = env->_bindings.find(name); it != env->_bindings.end())
            {
                slot = it->second;
            }
        }
        if (slot)
        {
            std::scoped_lock lock(slot->mutex);
            if (!slot->is_mut)
            {
                return false;
            } // immutable binding
            slot->value = std::move(val);
            return true;
        }
        env = env->_parent.get();
    }
    return false;
}

bool Environment::define_alias(std::string const& local_name, Environment& source,
                               std::string const& source_name)
{
    auto* env = &source;
    while (env)
    {
        std::shared_ptr<Slot> slot;
        {
            std::scoped_lock lock(env->_mutex);
            if (auto it = env->_bindings.find(source_name); it != env->_bindings.end())
            {
                slot = it->second;
            }
        }
        if (slot)
        {
            {
                std::scoped_lock slot_lock(slot->mutex);
                if (!slot->is_mut)
                {
                    return false;
                }
            }
            std::scoped_lock lock(_mutex);
            _bindings.insert_or_assign(local_name, std::move(slot));
            return true;
        }
        env = env->_parent.get();
    }
    return false;
}

std::optional<Value> Environment::lookup(std::string const& name) const
{
    auto const* env = this;
    while (env)
    {
        std::shared_ptr<Slot> slot;
        {
            std::scoped_lock lock(env->_mutex);
            if (auto it = env->_bindings.find(name); it != env->_bindings.end())
            {
                slot = it->second;
            }
        }
        if (slot)
        {
            std::scoped_lock lock(slot->mutex);
            return slot->value;
        }
        env = env->_parent.get();
    }
    return std::nullopt;
}

bool Environment::has(std::string const& name) const
{
    auto const* env = this;
    while (env)
    {
        {
            std::scoped_lock lock(env->_mutex);
            if (env->_bindings.contains(name))
            {
                return true;
            }
        }
        env = env->_parent.get();
    }
    return false;
}

bool Environment::is_mutable_binding(std::string const& name) const
{
    auto const* env = this;
    while (env)
    {
        std::shared_ptr<Slot> slot;
        {
            std::scoped_lock lock(env->_mutex);
            if (auto it = env->_bindings.find(name); it != env->_bindings.end())
            {
                slot = it->second;
            }
        }
        if (slot)
        {
            std::scoped_lock lock(slot->mutex);
            return slot->is_mut;
        }
        env = env->_parent.get();
    }
    return false;
}

bool Environment::has_local(std::string const& name) const
{
    std::scoped_lock lock(_mutex);
    return _bindings.contains(name);
}

bool Environment::has_mutable_binding() const
{
    auto const* env = this;
    while (env)
    {
        std::vector<std::shared_ptr<Slot>> slots;
        {
            std::scoped_lock lock(env->_mutex);
            slots.reserve(env->_bindings.size());
            for (auto const& slot : env->_bindings | std::views::values)
            {
                slots.push_back(slot);
            }
        }
        for (auto const& slot : slots)
        {
            std::scoped_lock lock(slot->mutex);
            if (slot->is_mut)
            {
                return true;
            }
        }
        env = env->_parent.get();
    }
    return false;
}

void Environment::clear_for_teardown()
{
    std::scoped_lock lock(_mutex);
    _bindings.clear();
    _parent.reset();
}

} // namespace elysc
