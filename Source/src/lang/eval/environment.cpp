#include "environment.hpp"

namespace elysc
{

std::shared_ptr<Environment> Environment::make_root()
{
    return std::shared_ptr<Environment>(new Environment{});
}

std::shared_ptr<Environment> Environment::make_child(std::shared_ptr<Environment> parent)
{
    auto env = std::shared_ptr<Environment>(new Environment{});
    env->_parent = std::move(parent);
    return env;
}

void Environment::define_value_entity(const std::string& name, Value val, bool is_mut)
{
    auto slot = std::make_shared<Slot>(std::move(val), is_mut);
    std::scoped_lock lock(_mutex);
    _bindings.insert_or_assign(name, std::move(slot));
}

void Environment::define(const std::string& name, Value val, bool is_mut)
{
    define_value_entity(name, std::move(val), is_mut);
}

bool Environment::assign(const std::string& name, Value val)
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

bool Environment::define_alias(const std::string& local_name, Environment& source,
                               const std::string& source_name)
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

std::optional<Value> Environment::lookup(const std::string& name) const
{
    const auto* env = this;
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
            return slot->value.deep_clone();
        }
        env = env->_parent.get();
    }
    return std::nullopt;
}

bool Environment::has(const std::string& name) const
{
    const auto* env = this;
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

bool Environment::is_mutable_binding(const std::string& name) const
{
    const auto* env = this;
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

bool Environment::has_local(const std::string& name) const
{
    std::scoped_lock lock(_mutex);
    return _bindings.contains(name);
}

bool Environment::has_mutable_binding() const
{
    const auto* env = this;
    while (env)
    {
        std::vector<std::shared_ptr<Slot>> slots;
        {
            std::scoped_lock lock(env->_mutex);
            slots.reserve(env->_bindings.size());
            for (const auto& [_, slot] : env->_bindings)
            {
                slots.push_back(slot);
            }
        }
        for (const auto& slot : slots)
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

} // namespace elysc
