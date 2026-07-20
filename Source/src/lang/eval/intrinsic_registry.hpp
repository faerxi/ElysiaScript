#pragma once

#include "value.hpp"

#include <compare>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace elysc
{

class DiagnosticEngine;
class Environment;
struct RuntimeLifetimeToken;

namespace ast
{
struct Node;
}

enum class IntrinsicStatus
{
    Linked,
    Unsupported,
};

struct IntrinsicKey
{
    std::string module;
    std::string symbol;

    auto operator<=>(const IntrinsicKey&) const = default;
};

using NativeBindingFactory = std::function<std::expected<Value, std::string>(
    Environment&, std::weak_ptr<RuntimeLifetimeToken>)>;
using NativeFactoryMap = std::map<IntrinsicKey, NativeBindingFactory>;

struct IntrinsicEntry
{
    IntrinsicKey key;
    IntrinsicStatus status{IntrinsicStatus::Linked};
    std::shared_ptr<const ast::Node> type_annotation;
    NativeBindingFactory factory;
    std::string reason;
    bool prelude{false};
};

class IntrinsicRegistry
{
  public:
    [[nodiscard]] static IntrinsicRegistry from_standard_sources(DiagnosticEngine& diag);

    [[nodiscard]] const IntrinsicEntry* find(const std::string& module,
                                             const std::string& symbol) const;
    [[nodiscard]] std::expected<Value, std::string>
    instantiate(const std::string& module, const std::string& symbol, Environment& native_root,
                std::weak_ptr<RuntimeLifetimeToken> token = {}) const;
    [[nodiscard]] const std::vector<IntrinsicEntry>& entries() const noexcept;

  private:
    std::vector<IntrinsicEntry> _entries;
};

[[nodiscard]] const IntrinsicRegistry& default_intrinsic_registry();

} // namespace elysc
