#pragma once

#include "value.hpp"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace elysc
{

/// Lexical scope chain.  Each Environment has an optional parent pointer;
/// name lookup walks the chain toward the root.
class Environment : public std::enable_shared_from_this<Environment>
{
  public:
    /// Create a root environment (no parent).
    static std::shared_ptr<Environment> make_root();

    /// Create a child environment.
    static std::shared_ptr<Environment> make_child(std::shared_ptr<Environment> parent);

    // ── Binding API ───────────────────────────────────────────────────────────
    /// Define a runtime value entity in THIS scope.
    void define_value_entity(const std::string& name, Value val, bool is_mut = false);

    /// Define a new binding in THIS scope (errors if already defined here).
    void define(const std::string& name, Value val, bool is_mut = false);

    /// Assign to an existing binding anywhere in the chain.
    /// Returns false if the name is not found or if the binding is not mutable.
    bool assign(const std::string& name, Value val);

    /// Define a local alias to a mutable binding in another environment.
    /// Used to implement `ref` parameters as shared writable slots.
    bool define_alias(const std::string& local_name, Environment& source,
                      const std::string& source_name);

    /// Look up a name; returns nullopt if not found anywhere in the chain.
    [[nodiscard]] std::optional<Value> lookup(const std::string& name) const;

    /// True if name is bound anywhere in the chain.
    [[nodiscard]] bool has(const std::string& name) const;

    /// True if name is bound anywhere in the chain and the binding is mutable.
    [[nodiscard]] bool is_mutable_binding(const std::string& name) const;

    /// True if name is defined in THIS scope (not parent).
    [[nodiscard]] bool has_local(const std::string& name) const;

    /// True if this environment chain contains any mutable binding.
    [[nodiscard]] bool has_mutable_binding() const;

    [[nodiscard]] std::shared_ptr<Environment> parent() const { return _parent; }

  private:
    Environment() = default;

    struct Slot
    {
        Slot(Value val, bool mut) : value(std::move(val)), is_mut(mut) {}

        Value value;
        bool is_mut{false};
        mutable std::mutex mutex;
    };

    std::map<std::string, std::shared_ptr<Slot>, std::less<>> _bindings;
    std::shared_ptr<Environment> _parent;
    mutable std::mutex _mutex;
};

} // namespace elysc
