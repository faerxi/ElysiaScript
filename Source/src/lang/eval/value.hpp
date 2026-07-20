#pragma once

#include "lang/ast/node.hpp"
#include "runtime/execution_limits.hpp"

#include <cassert>
#include <compare>
#include <expected>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace elysc
{

class Environment;
class NativeCallResult;

// ── Value kind tag ────────────────────────────────────────────────────────────
enum class ValueKind : uint8_t
{
    Nil,
    Bool,
    Int,
    Float,
    Char,
    String,
    Path,
    List,
    NamedTuple,
    Dict,
    Range,
    Closure,
    StructType,
    StructInstance,
    Enum,
    Error,
    Ast,
    Some, ///< boxed `some Trait` value with a dynamic-dispatch vtable
    Ref,  ///< ownership reference (owned / shared / weak) with ARC
    Async ///< ready async value; future/lazy scheduling can replace the payload later
};

// ── Forward declaration ───────────────────────────────────────────────────────
class Value;

// ── Heap-allocated collection helpers ─────────────────────────────────────────
// These use shared_ptr to break the recursive type dependency.
using ValueList = std::shared_ptr<std::vector<Value>>;
using ValueTuple = std::shared_ptr<std::map<std::string, Value>>;
using ValueDict = std::shared_ptr<std::vector<std::pair<Value, Value>>>;

// Range (stores int bounds lazily)
struct RangeVal
{
    std::optional<int64_t> start;
    std::optional<int64_t> end;
    bool inclusive{false};
};

struct ClosureNodeRef
{
    std::shared_ptr<const ast::Node> node;

    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(node); }
    [[nodiscard]] const ast::Node* get() const noexcept { return node.get(); }
    [[nodiscard]] const ast::Node& operator*() const noexcept { return *node; }
};

struct ClosureParamVal
{
    std::string name;
    struct RuntimeTypeAnnotation
    {
        enum class Kind : uint8_t
        {
            None,
            Async,
            Mut,
            Ref,
            Opt,
            Throw,
            Pack,
            Some,
            Owned,
            Shared,
            Weak,
            Other
        };

        Kind kind{Kind::None};
        std::string name;
        std::shared_ptr<RuntimeTypeAnnotation> inner;
        std::shared_ptr<RuntimeTypeAnnotation> secondary;
    };

    RuntimeTypeAnnotation type_annot;
    ClosureNodeRef default_val;
    bool is_ref{false};
};

using RuntimeTypeAnnotation = ClosureParamVal::RuntimeTypeAnnotation;

struct ClosureCaseArmVal
{
    ClosureNodeRef body;
    ClosureNodeRef guard;
    ClosureNodeRef result;
};

// Closure / function value
struct ClosureVal
{
    std::vector<ClosureParamVal> params;
    bool has_signature_params{false};
    /// Plain string param names for ClosureExpr-style closures.
    std::vector<std::string> param_names;
    ClosureNodeRef body;
    RuntimeTypeAnnotation return_type;
    std::shared_ptr<Environment> env;
    std::move_only_function<std::unique_ptr<NativeCallResult>(std::vector<Value>)> native;
    bool is_case_closure{false};
    std::vector<ClosureCaseArmVal> arms;
    std::string name;
};

// Struct type descriptor
struct StructTypeVal
{
    std::string name;
    std::vector<std::string> field_names;
    std::vector<std::string> type_param_names;
    std::shared_ptr<Environment> env;
};

// Runtime struct instance
struct StructInstanceVal
{
    std::string type_name;
    ValueTuple fields; ///< shared, copy-on-write via new shared_ptr on mutation
};

struct EnumVal
{
    std::string enum_name;
    std::string case_name;
    ValueTuple fields;
};

// Error value (from T?E)
struct ErrorVal
{
    std::string type_name;
    std::shared_ptr<Value> inner;
};

// AST value (for metaprogramming)
struct AstVal
{
    ast::NodePtr node;
};

// ── Dynamic-dispatch table (for `some Trait`) ─────────────────────────────────
/// Snapshot of a concrete type's methods, captured when a value is boxed as
/// `some Trait`.  Enables vtable-style dynamic dispatch.
struct VTable
{
    std::string trait_name;               ///< the trait the value is boxed as
    std::map<std::string, Value> methods; ///< method name → Closure value
};

// Boxed `some Trait` value: a heap reference to the concrete value plus its
// dynamic-dispatch table.
struct SomeVal
{
    std::shared_ptr<Value> inner;   ///< the concrete boxed value
    std::shared_ptr<VTable> vtable; ///< dynamic-dispatch table
};

// ── Ownership / ARC reference (owned, shared, weak) ───────────────────────────
/// Heap reference with automatic reference counting.  `owned`/`shared` hold a
/// strong shared_ptr to the heap cell; `weak` holds a non-owning weak_ptr so
/// that access yields an optional (nil once the value has been released).
struct RefVal
{
    enum class Mode : uint8_t
    {
        Owned,
        Shared,
        Weak,
        Borrow
    };
    std::shared_ptr<Value> strong; ///< owned / shared: keeps the cell alive
    std::weak_ptr<Value> weakref;  ///< weak: non-owning observer
    std::function<std::shared_ptr<Value>()> borrow_get;
    std::function<bool(std::shared_ptr<Value>)> borrow_set;
    Mode mode{Mode::Owned};
    /// Resolve to the live value, or nullptr if a weak ref has been released.
    [[nodiscard]] std::shared_ptr<Value> get() const
    {
        if (mode == Mode::Borrow)
        {
            if (!borrow_get) return nullptr;
            return borrow_get();
        }
        return mode == Mode::Weak ? weakref.lock() : strong;
    }
    [[nodiscard]] bool set(std::shared_ptr<Value> value) const
    {
        return mode == Mode::Borrow && borrow_set ? borrow_set(std::move(value)) : false;
    }
};

enum class AsyncState : uint8_t
{
    Pending,
    Running,
    Ready
};

enum class AsyncRunPolicy : uint8_t
{
    InlineOnly,
    HostWorkerEligible
};

struct AsyncTaskTerminal
{
    mutable std::mutex mutex;
    bool completed{false};
    std::shared_ptr<Value> value;
    bool value_is_throw{false};
    bool value_is_runtime_error{false};
    std::string runtime_error_message;
    SourceSpan runtime_error_span;
};

struct AsyncTaskHandle
{
    ~AsyncTaskHandle();
    void wait();

    std::future<void> task;
    std::shared_ptr<AsyncTaskTerminal> terminal;
    mutable std::mutex mutex;
};

struct AsyncVal
{
    ~AsyncVal();

    AsyncState state{AsyncState::Pending};
    AsyncRunPolicy run_policy{AsyncRunPolicy::InlineOnly};
    std::shared_ptr<AsyncTaskHandle> host_task;
    mutable std::mutex task_mutex;
    std::shared_ptr<Value> value;
    bool value_is_throw{false};
    bool value_is_runtime_error{false};
    std::string runtime_error_message;
    SourceSpan runtime_error_span;
    std::shared_ptr<Value> callable;
    std::vector<Value> args;
    std::vector<std::string> arg_names;
    std::vector<std::string> ref_sources;
    SourceSpan call_site;
    std::shared_ptr<Environment> caller_env;
};

// ── Value class ───────────────────────────────────────────────────────────────
/// Dynamically typed runtime value. Move-cheap; collection copies share storage
/// until a controlled mutation detaches it with copy-on-write.
class Value
{
  public:
    Value() noexcept; ///< Default: nil
    ~Value();

    Value(const Value&);

    Value(Value&&) noexcept;

    Value& operator=(const Value&);

    Value& operator=(Value&&) noexcept;

    // ── Factories ─────────────────────────────────────────────────────────────
    [[nodiscard]] static Value nil() noexcept;

    [[nodiscard]] static Value from_bool(bool v) noexcept;

    [[nodiscard]] static Value from_int(int64_t v) noexcept;

    [[nodiscard]] static Value from_float(double v) noexcept;

    [[nodiscard]] static Value from_char(char32_t v) noexcept;

    [[nodiscard]] static Value from_string(std::string v);

    [[nodiscard]] static Value from_path(std::string v);

    [[nodiscard]] static Value from_list(std::vector<Value> elements);

    [[nodiscard]] static Value from_named_tuple(std::map<std::string, Value> fields);

    [[nodiscard]] static Value from_dict(std::vector<std::pair<Value, Value>> entries);

    [[nodiscard]] static Value from_range(RangeVal rv) noexcept;

    [[nodiscard]] static Value from_closure(ClosureVal cv);

    [[nodiscard]] static Value from_struct_type(StructTypeVal sv);

    [[nodiscard]] static Value from_struct_instance(StructInstanceVal sv);

    [[nodiscard]] static Value from_enum(EnumVal ev);

    [[nodiscard]] static Value from_error(std::string type_name, Value inner);

    [[nodiscard]] static Value from_ast(std::shared_ptr<ast::Node> node);

    [[nodiscard]] static Value from_some(SomeVal sv);

    [[nodiscard]] static Value from_ref(RefVal rv);

    [[nodiscard]] static Value from_async(Value value);

    [[nodiscard]] static Value from_async_throw(Value error);

    [[nodiscard]] static Value from_async_call(Value callable, std::vector<Value> args,
                                               std::vector<std::string> arg_names,
                                               SourceSpan call_site,
                                               std::shared_ptr<Environment> caller_env,
                                               std::vector<std::string> ref_sources);

    // ── Kind ─────────────────────────────────────────────────────────────────
    [[nodiscard]] ValueKind kind() const noexcept { return _kind; }
    [[nodiscard]] bool is_nil() const noexcept { return _kind == ValueKind::Nil; }

    // ── Typed accessors (UB if wrong kind — use kind() to check first) ────────
    [[nodiscard]] bool as_bool() const noexcept { return _bool; }
    [[nodiscard]] int64_t as_int() const noexcept { return _int; }
    [[nodiscard]] double as_float() const noexcept { return _float; }
    [[nodiscard]] char32_t as_char() const noexcept { return _char; }

    [[nodiscard]] const std::string& as_string() const noexcept
    {
        assert((_kind == ValueKind::String || _kind == ValueKind::Path) && "Value kind mismatch");
        static const std::string empty;
        auto payload = payload_as<std::string>();
        return payload ? *payload : empty;
    }

    [[nodiscard]] const RangeVal& as_range() const noexcept
    {
        assert(_kind == ValueKind::Range && "Value kind mismatch");
        return *payload_as<RangeVal>();
    }
    [[nodiscard]] ClosureVal& as_closure()
    {
        assert(_kind == ValueKind::Closure && "Value kind mismatch");
        return *payload_as<ClosureVal>();
    }
    [[nodiscard]] const ClosureVal& as_closure() const
    {
        assert(_kind == ValueKind::Closure && "Value kind mismatch");
        return *payload_as<ClosureVal>();
    }

    [[nodiscard]] const StructTypeVal& as_struct_type() const
    {
        assert(_kind == ValueKind::StructType && "Value kind mismatch");
        return *payload_as<StructTypeVal>();
    }

    [[nodiscard]] StructTypeVal& as_struct_type()
    {
        assert(_kind == ValueKind::StructType && "Value kind mismatch");
        return *payload_as<StructTypeVal>();
    }

    template <typename Fn> decltype(auto) mutate_struct_instance(Fn&& fn)
    {
        auto& instance = mutable_struct_instance();
        using Result = std::invoke_result_t<Fn, StructInstanceVal&>;
        if constexpr (std::is_void_v<Result>)
        {
            std::forward<Fn>(fn)(instance);
        }
        else
        {
            static_assert(!std::is_reference_v<Result>,
                          "Value mutators must not return references to internal storage");
            return std::forward<Fn>(fn)(instance);
        }
    }

    [[nodiscard]] const StructInstanceVal& as_struct_instance() const
    {
        assert(_kind == ValueKind::StructInstance && "Value kind mismatch");
        return *payload_as<StructInstanceVal>();
    }

    template <typename Fn> decltype(auto) mutate_enum(Fn&& fn)
    {
        auto& enum_value = mutable_enum();
        using Result = std::invoke_result_t<Fn, EnumVal&>;
        if constexpr (std::is_void_v<Result>)
        {
            std::forward<Fn>(fn)(enum_value);
        }
        else
        {
            static_assert(!std::is_reference_v<Result>,
                          "Value mutators must not return references to internal storage");
            return std::forward<Fn>(fn)(enum_value);
        }
    }
    [[nodiscard]] const EnumVal& as_enum() const
    {
        assert(_kind == ValueKind::Enum && "Value kind mismatch");
        return *payload_as<EnumVal>();
    }
    [[nodiscard]] const ErrorVal& as_error() const
    {
        assert(_kind == ValueKind::Error && "Value kind mismatch");
        return *payload_as<ErrorVal>();
    }
    [[nodiscard]] std::shared_ptr<ast::Node> as_ast() const
    {
        assert(_kind == ValueKind::Ast && "Value kind mismatch");
        return payload_as<ast::Node>();
    }
    [[nodiscard]] SomeVal& as_some()
    {
        assert(_kind == ValueKind::Some && "Value kind mismatch");
        return *payload_as<SomeVal>();
    }
    [[nodiscard]] const SomeVal& as_some() const
    {
        assert(_kind == ValueKind::Some && "Value kind mismatch");
        return *payload_as<SomeVal>();
    }
    [[nodiscard]] RefVal& as_ref()
    {
        assert(_kind == ValueKind::Ref && "Value kind mismatch");
        return *payload_as<RefVal>();
    }
    [[nodiscard]] const RefVal& as_ref() const
    {
        assert(_kind == ValueKind::Ref && "Value kind mismatch");
        return *payload_as<RefVal>();
    }
    [[nodiscard]] AsyncVal& as_async()
    {
        assert(_kind == ValueKind::Async && "Value kind mismatch");
        return *payload_as<AsyncVal>();
    }
    [[nodiscard]] const AsyncVal& as_async() const
    {
        assert(_kind == ValueKind::Async && "Value kind mismatch");
        return *payload_as<AsyncVal>();
    }

    template <typename Fn> decltype(auto) mutate_list(Fn&& fn)
    {
        auto& list = mutable_list();
        using Result = std::invoke_result_t<Fn, std::vector<Value>&>;
        if constexpr (std::is_void_v<Result>)
        {
            std::forward<Fn>(fn)(list);
        }
        else
        {
            static_assert(!std::is_reference_v<Result>,
                          "Value mutators must not return references to internal storage");
            return std::forward<Fn>(fn)(list);
        }
    }

    [[nodiscard]] const std::vector<Value>& as_list() const
    {
        assert(_kind == ValueKind::List && "Value kind mismatch");
        static const std::vector<Value> empty;
        auto payload = payload_as<std::vector<Value>>();
        return payload ? *payload : empty;
    }

    template <typename Fn> decltype(auto) mutate_named_tuple(Fn&& fn)
    {
        auto& tuple = mutable_named_tuple();
        using Result = std::invoke_result_t<Fn, std::map<std::string, Value>&>;
        if constexpr (std::is_void_v<Result>)
        {
            std::forward<Fn>(fn)(tuple);
        }
        else
        {
            static_assert(!std::is_reference_v<Result>,
                          "Value mutators must not return references to internal storage");
            return std::forward<Fn>(fn)(tuple);
        }
    }

    [[nodiscard]] const std::map<std::string, Value>& as_named_tuple() const
    {
        assert(_kind == ValueKind::NamedTuple && "Value kind mismatch");
        static const std::map<std::string, Value> empty;
        auto payload = payload_as<std::map<std::string, Value>>();
        return payload ? *payload : empty;
    }

    template <typename Fn> decltype(auto) mutate_dict(Fn&& fn)
    {
        auto& dict = mutable_dict();
        using Result = std::invoke_result_t<Fn, std::vector<std::pair<Value, Value>>&>;
        if constexpr (std::is_void_v<Result>)
        {
            std::forward<Fn>(fn)(dict);
        }
        else
        {
            static_assert(!std::is_reference_v<Result>,
                          "Value mutators must not return references to internal storage");
            return std::forward<Fn>(fn)(dict);
        }
    }

    [[nodiscard]] const std::vector<std::pair<Value, Value>>& as_dict() const
    {
        assert(_kind == ValueKind::Dict && "Value kind mismatch");
        static const std::vector<std::pair<Value, Value>> empty;
        auto payload = payload_as<std::vector<std::pair<Value, Value>>>();
        return payload ? *payload : empty;
    }

    // ── Semantics ─────────────────────────────────────────────────────────────
    [[nodiscard]] bool is_truthy() const noexcept;

    [[nodiscard]] std::string type_name() const noexcept;

    [[nodiscard]] std::string to_display() const;

    [[nodiscard]] std::string to_debug() const;

    [[nodiscard]] Value deep_clone() const;

    [[nodiscard]] std::expected<Value, std::string>
    clone_bounded(SharedExecutionLimits limits) const;

    // ── Comparison ─────────────────────────────────────────────────────────────
    [[nodiscard]] bool operator==(const Value& o) const noexcept;

    [[nodiscard]] bool operator!=(const Value& o) const noexcept { return !(*this == o); }

    [[nodiscard]] std::partial_ordering operator<=>(const Value& o) const noexcept;

  private:
    ValueKind _kind{ValueKind::Nil};

    [[nodiscard]] StructInstanceVal& mutable_struct_instance()
    {
        assert(_kind == ValueKind::StructInstance && "Value kind mismatch");
        auto payload = payload_as<StructInstanceVal>();
        if (!payload.unique())
        {
            auto detached = std::make_shared<StructInstanceVal>(*payload);
            if (payload->fields)
            {
                detached->fields = std::make_shared<std::map<std::string, Value>>(*payload->fields);
            }
            _payload = detached;
            payload = std::move(detached);
        }
        return *payload;
    }

    [[nodiscard]] EnumVal& mutable_enum()
    {
        assert(_kind == ValueKind::Enum && "Value kind mismatch");
        auto payload = payload_as<EnumVal>();
        if (!payload.unique())
        {
            auto detached = std::make_shared<EnumVal>(*payload);
            if (payload->fields)
            {
                detached->fields = std::make_shared<std::map<std::string, Value>>(*payload->fields);
            }
            _payload = detached;
            payload = std::move(detached);
        }
        return *payload;
    }

    [[nodiscard]] std::vector<Value>& mutable_list()
    {
        assert(_kind == ValueKind::List && "Value kind mismatch");
        auto payload = payload_as<std::vector<Value>>();
        if (!payload)
        {
            payload = std::make_shared<std::vector<Value>>();
            _payload = payload;
        }
        else if (!payload.unique())
        {
            payload = std::make_shared<std::vector<Value>>(*payload);
            _payload = payload;
        }
        return *payload;
    }

    [[nodiscard]] std::map<std::string, Value>& mutable_named_tuple()
    {
        assert(_kind == ValueKind::NamedTuple && "Value kind mismatch");
        auto payload = payload_as<std::map<std::string, Value>>();
        if (!payload)
        {
            payload = std::make_shared<std::map<std::string, Value>>();
            _payload = payload;
        }
        else if (!payload.unique())
        {
            payload = std::make_shared<std::map<std::string, Value>>(*payload);
            _payload = payload;
        }
        return *payload;
    }

    [[nodiscard]] std::vector<std::pair<Value, Value>>& mutable_dict()
    {
        assert(_kind == ValueKind::Dict && "Value kind mismatch");
        auto payload = payload_as<std::vector<std::pair<Value, Value>>>();
        if (!payload)
        {
            payload = std::make_shared<std::vector<std::pair<Value, Value>>>();
            _payload = payload;
        }
        else if (!payload.unique())
        {
            payload = std::make_shared<std::vector<std::pair<Value, Value>>>(*payload);
            _payload = payload;
        }
        return *payload;
    }

    // Immediate scalar fields
    union
    {
        bool _bool{false};
        int64_t _int;
        double _float;
        char32_t _char;
    };

    using Payload = std::variant<
        std::monostate, std::shared_ptr<std::string>, std::shared_ptr<std::vector<Value>>,
        std::shared_ptr<std::map<std::string, Value>>,
        std::shared_ptr<std::vector<std::pair<Value, Value>>>, std::shared_ptr<RangeVal>,
        std::shared_ptr<ClosureVal>, std::shared_ptr<StructTypeVal>,
        std::shared_ptr<StructInstanceVal>, std::shared_ptr<EnumVal>, std::shared_ptr<ErrorVal>,
        std::shared_ptr<ast::Node>, std::shared_ptr<SomeVal>, std::shared_ptr<RefVal>,
        std::shared_ptr<AsyncVal>>;

    // Non-scalar payload. The variant type records which payloads are valid;
    // ValueKind remains the language-level tag used by public APIs.
    Payload _payload;

    template <typename T> [[nodiscard]] std::shared_ptr<T> payload_as() const noexcept
    {
        if (const auto* payload = std::get_if<std::shared_ptr<T>>(&_payload))
        {
            return *payload;
        }
        return nullptr;
    }
};

class NativeCallResult
{
  public:
    enum class Kind : uint8_t
    {
        Value,
        Throw,
        RuntimeError,
    };

    [[nodiscard]] static NativeCallResult value(Value v)
    {
        NativeCallResult result;
        result._kind = Kind::Value;
        result._value = std::move(v);
        return result;
    }

    [[nodiscard]] static NativeCallResult throw_value(Value v)
    {
        NativeCallResult result;
        result._kind = Kind::Throw;
        result._value = std::move(v);
        return result;
    }

    [[nodiscard]] static NativeCallResult runtime_error(std::string message, SourceSpan span = {})
    {
        NativeCallResult result;
        result._kind = Kind::RuntimeError;
        result._message = std::move(message);
        result._span = span;
        return result;
    }

    [[nodiscard]] Kind kind() const noexcept { return _kind; }
    [[nodiscard]] Value& value() noexcept { return _value; }
    [[nodiscard]] const Value& value() const noexcept { return _value; }
    [[nodiscard]] const std::string& message() const noexcept { return _message; }
    [[nodiscard]] SourceSpan span() const noexcept { return _span; }

  private:
    Kind _kind{Kind::Value};
    Value _value;
    std::string _message;
    SourceSpan _span;
};

} // namespace elysc
