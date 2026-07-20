#include "builtins.hpp"

#include "evaluator.hpp"
#include "lang/module/module_runtime.hpp"
#include "util/checked_integer.hpp"
#include "value.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <system_error>

namespace
{

elysc::Value make_process_result(std::string stdout_text, std::string stderr_text, int64_t code)
{
    auto fields = std::make_shared<std::map<std::string, elysc::Value>>();
    fields->emplace("stdout", elysc::Value::from_string(std::move(stdout_text)));
    fields->emplace("stderr", elysc::Value::from_string(std::move(stderr_text)));
    fields->emplace("code", elysc::Value::from_int(code));
    return elysc::Value::from_struct_instance(
        elysc::StructInstanceVal{.type_name = "ProcessResult", .fields = std::move(fields)});
}

elysc::Value make_io_error(std::string message, int64_t code = 1,
                           elysc::Value path = elysc::Value::nil())
{
    std::map<std::string, elysc::Value> fields;
    fields.emplace("message", elysc::Value::from_string(std::move(message)));
    fields.emplace("code", elysc::Value::from_int(code));
    fields.emplace("path", std::move(path));
    return elysc::Value::from_error("IOError", elysc::Value::from_named_tuple(std::move(fields)));
}

std::optional<std::filesystem::path> path_from_value(const elysc::Value& value)
{
    if (value.kind() == elysc::ValueKind::Path || value.kind() == elysc::ValueKind::String)
    {
        return std::filesystem::path{value.as_string()};
    }
    return std::nullopt;
}

elysc::NativeCallResult io_error_result(std::string message, int64_t code = 1,
                                        elysc::Value path = elysc::Value::nil())
{
    return elysc::NativeCallResult::throw_value(
        make_io_error(std::move(message), code, std::move(path)));
}

elysc::NativeCallResult host_error_result(const elysc::HostError& error)
{
    return io_error_result(error.message, error.code,
                           error.path.empty() ? elysc::Value::nil()
                                              : elysc::Value::from_path(error.path));
}

elysc::NativeCallResult fs_error_result(const elysc::platform::FsError& error)
{
    return io_error_result(error.message, error.code,
                           error.path.empty() ? elysc::Value::nil()
                                              : elysc::Value::from_path(error.path));
}

} // namespace

namespace elysc
{

namespace
{

NativeBindingFactory root_binding_factory(std::string symbol)
{
    return [symbol = std::move(symbol)](
               Environment& root,
               std::weak_ptr<RuntimeLifetimeToken>) -> std::expected<Value, std::string>
    {
        auto value = root.lookup(symbol);
        if (!value)
        {
            return std::unexpected("native root has no binding '" + symbol + "'");
        }
        return std::move(*value);
    };
}

void add_builtin_factories(NativeFactoryMap& factories, std::string_view module,
                           std::initializer_list<std::string_view> symbols)
{
    for (const auto symbol : symbols)
    {
        auto name = std::string{symbol};
        factories.emplace(IntrinsicKey{std::string{module}, name},
                          root_binding_factory(std::move(name)));
    }
}

} // namespace

void register_builtin_factories(NativeFactoryMap& factories)
{
    add_builtin_factories(factories, "Core",
                          {"print",       "println", "toString",   "toInt",    "toFloat",
                           "sqrt",        "abs",     "pow",        "count",    "at",
                           "first",       "last",    "append",     "length",   "toUpperCase",
                           "toLowerCase", "isInt",   "isFloat",    "isString", "isBool",
                           "isList",      "isDict",  "isFunction", "isNil"});
    add_builtin_factories(factories, "OS",
                          {"env", "envOr", "processResult", "ioError", "failIO", "pwd", "exists",
                           "isFile", "isDir", "ls", "cat", "mkdir", "cd", "run", "grep"});
    add_builtin_factories(factories, "OS.Shell", {"run", "grep"});
    add_builtin_factories(factories, "Collections.Query",
                          {"filter", "map", "flatMap", "reduce", "sort", "sortBy", "groupBy", "zip",
                           "take", "drop", "collect", "count", "first", "last", "forEach"});
}

static void define_native_function_entity(Environment& env, std::string name,
                                          std::move_only_function<Value(std::vector<Value>)> fn)
{
    std::string binding_name = name;
    ClosureVal cv;
    cv.name = std::move(name);
    cv.native = [fn = std::move(fn)](std::vector<Value> args) mutable
    { return std::make_unique<NativeCallResult>(NativeCallResult::value(fn(std::move(args)))); };
    env.define_value_entity(binding_name, Value::from_closure(std::move(cv)));
}

[[maybe_unused]] static void define_native_result_function_entity(
    Environment& env, std::string name,
    std::move_only_function<NativeCallResult(std::vector<Value>)> fn)
{
    std::string binding_name = name;
    ClosureVal cv;
    cv.name = name;
    cv.native = [fn = std::move(fn)](std::vector<Value> args) mutable
    { return std::make_unique<NativeCallResult>(fn(std::move(args))); };
    env.define_value_entity(binding_name, Value::from_closure(std::move(cv)));
}

static ActiveRuntimeCall acquire_runtime(std::weak_ptr<RuntimeLifetimeToken> token)
{
    auto lifetime = token.lock();
    return lifetime ? lifetime->try_acquire() : ActiveRuntimeCall{};
}

// Helper: call a closure value (native or interpreted).
static NativeCallResult call_fn(Evaluator& ev, Value& fn_val, std::vector<Value> args)
{
    if (fn_val.kind() != ValueKind::Closure)
    {
        return NativeCallResult::value(Value::nil());
    }
    ClosureVal& fn = fn_val.as_closure();
    auto res = ev.invoke(fn, std::move(args));
    if (res)
    {
        return NativeCallResult::value(std::move(*res));
    }
    if (auto* error = std::get_if<RuntimeError>(&res.error()))
    {
        return NativeCallResult::runtime_error(error->message, error->span);
    }
    if (auto* thrown = std::get_if<ThrowSignal>(&res.error()))
    {
        return NativeCallResult::throw_value(std::move(thrown->error));
    }
    return NativeCallResult::runtime_error("invalid control flow from native callback");
}

static NativeCallResult stable_sort_with_callback(std::vector<Value>& values, Evaluator& evaluator,
                                                  Value& comparator)
{
    for (std::size_t index = 1; index < values.size(); ++index)
    {
        Value current = std::move(values[index]);
        std::size_t insertion = index;
        while (insertion > 0)
        {
            auto result = call_fn(evaluator, comparator, {current, values[insertion - 1]});
            if (result.kind() != NativeCallResult::Kind::Value)
            {
                return result;
            }
            if (!result.value().is_truthy())
            {
                break;
            }
            values[insertion] = std::move(values[insertion - 1]);
            --insertion;
        }
        values[insertion] = std::move(current);
    }
    return NativeCallResult::value(Value::nil());
}

void register_builtins(Environment& env, std::weak_ptr<RuntimeLifetimeToken> token,
                       std::shared_ptr<HostSession> host, SharedExecutionLimits limits)
{
    host = host ? std::move(host) : HostSession::deny_all();
    limits = limits ? std::move(limits) : default_execution_limits();

    // ── I/O ──────────────────────────────────────────────────────────────────
    define_native_function_entity(env, "print",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      for (std::size_t i = 0; i < args.size(); ++i)
                                      {
                                          if (i)
                                          {
                                              std::cout << ' ';
                                          }
                                          std::cout << args[i].to_display();
                                      }
                                      return Value::nil();
                                  });

    define_native_function_entity(env, "println",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      for (std::size_t i = 0; i < args.size(); ++i)
                                      {
                                          if (i)
                                          {
                                              std::cout << ' ';
                                          }
                                          std::cout << args[i].to_display();
                                      }
                                      std::cout << '\n';
                                      return Value::nil();
                                  });

    define_native_function_entity(env, "toString",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.empty())
                                      {
                                          return Value::from_string("");
                                      }
                                      return Value::from_string(args[0].to_display());
                                  });

    define_native_function_entity(
        env, "toInt",
        [](std::vector<Value> args) -> Value
        {
            if (args.empty())
            {
                return Value::nil();
            }
            if (args[0].kind() == ValueKind::Int)
            {
                return args[0];
            }
            if (args[0].kind() == ValueKind::Float)
            {
                return Value::from_int(static_cast<int64_t>(args[0].as_float()));
            }
            if (args[0].kind() == ValueKind::String)
            {
                try
                {
                    return Value::from_int(std::stoll(args[0].as_string()));
                }
                catch (...)
                {
                    return Value::nil();
                }
            }
            return Value::nil();
        });

    define_native_function_entity(
        env, "toFloat",
        [](std::vector<Value> args) -> Value
        {
            if (args.empty())
            {
                return Value::nil();
            }
            if (args[0].kind() == ValueKind::Float)
            {
                return args[0];
            }
            if (args[0].kind() == ValueKind::Int)
            {
                return Value::from_float(static_cast<double>(args[0].as_int()));
            }
            if (args[0].kind() == ValueKind::String)
            {
                try
                {
                    return Value::from_float(std::stod(args[0].as_string()));
                }
                catch (...)
                {
                    return Value::nil();
                }
            }
            return Value::nil();
        });

    // ── Math ──────────────────────────────────────────────────────────────────
    define_native_function_entity(env, "sqrt",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.empty())
                                      {
                                          return Value::nil();
                                      }
                                      double v = args[0].kind() == ValueKind::Float
                                                     ? args[0].as_float()
                                                     : static_cast<double>(args[0].as_int());
                                      return Value::from_float(std::sqrt(v));
                                  });
    define_native_result_function_entity(
        env, "abs",
        [](std::vector<Value> args) -> NativeCallResult
        {
            if (args.empty())
            {
                return NativeCallResult::value(Value::nil());
            }
            if (args[0].kind() == ValueKind::Int)
            {
                auto value = args[0].as_int();
                if (value < 0)
                {
                    auto magnitude = checked_negate(value);
                    if (!magnitude)
                    {
                        return NativeCallResult::runtime_error("integer overflow");
                    }
                    value = *magnitude;
                }
                return NativeCallResult::value(Value::from_int(value));
            }
            if (args[0].kind() == ValueKind::Float)
            {
                return NativeCallResult::value(Value::from_float(std::abs(args[0].as_float())));
            }
            return NativeCallResult::value(Value::nil());
        });
    define_native_function_entity(env, "pow",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.size() < 2)
                                      {
                                          return Value::nil();
                                      }
                                      double base = args[0].kind() == ValueKind::Float
                                                        ? args[0].as_float()
                                                        : static_cast<double>(args[0].as_int());
                                      double exp = args[1].kind() == ValueKind::Float
                                                       ? args[1].as_float()
                                                       : static_cast<double>(args[1].as_int());
                                      return Value::from_float(std::pow(base, exp));
                                  });

    // ── Collection ────────────────────────────────────────────────────────────
    define_native_function_entity(
        env, "count",
        [](std::vector<Value> args) -> Value
        {
            if (args.empty())
            {
                return Value::from_int(0);
            }
            if (args[0].kind() == ValueKind::List)
            {
                return Value::from_int(static_cast<int64_t>(args[0].as_list().size()));
            }
            if (args[0].kind() == ValueKind::Dict)
            {
                return Value::from_int(static_cast<int64_t>(args[0].as_dict().size()));
            }
            if (args[0].kind() == ValueKind::String)
            {
                return Value::from_int(static_cast<int64_t>(args[0].as_string().size()));
            }
            return Value::from_int(0);
        });

    define_native_function_entity(env, "at",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.size() < 2)
                                      {
                                          return Value::nil();
                                      }
                                      if (args[0].kind() == ValueKind::List)
                                      {
                                          if (args[1].kind() != ValueKind::Int)
                                          {
                                              return Value::nil();
                                          }
                                          auto& lst = args[0].as_list();
                                          auto idx = args[1].as_int();
                                          if (idx < 0 ||
                                              static_cast<std::size_t>(idx) >= lst.size())
                                          {
                                              return Value::nil();
                                          }
                                          return lst[static_cast<std::size_t>(idx)];
                                      }
                                      return Value::nil();
                                  });

    define_native_function_entity(env, "first",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.empty())
                                      {
                                          return Value::nil();
                                      }
                                      if (args[0].kind() == ValueKind::List &&
                                          !args[0].as_list().empty())
                                      {
                                          return args[0].as_list().front();
                                      }
                                      return Value::nil();
                                  });

    define_native_function_entity(env, "last",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.empty())
                                      {
                                          return Value::nil();
                                      }
                                      if (args[0].kind() == ValueKind::List &&
                                          !args[0].as_list().empty())
                                      {
                                          return args[0].as_list().back();
                                      }
                                      return Value::nil();
                                  });

    define_native_function_entity(env, "append",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.size() < 2 || args[0].kind() != ValueKind::List)
                                      {
                                          return Value::nil();
                                      }
                                      auto elems = args[0].as_list(); // copy
                                      elems.push_back(args[1]);
                                      return Value::from_list(std::move(elems));
                                  });

    define_native_result_function_entity(
        env, "filter",
        [token](std::vector<Value> args) -> NativeCallResult
        {
            auto active = acquire_runtime(token);
            if (!active)
            {
                return NativeCallResult::runtime_error("module runtime is closed");
            }
            if (args.size() < 2 || args[0].kind() != ValueKind::List ||
                args[1].kind() != ValueKind::Closure)
            {
                return NativeCallResult::value(Value::nil());
            }
            std::vector<Value> out;
            for (const auto& elem : args[0].as_list())
            {
                auto result = call_fn(*active.evaluator(), args[1], {elem});
                if (result.kind() != NativeCallResult::Kind::Value)
                {
                    return result;
                }
                if (result.value().is_truthy())
                {
                    out.push_back(elem);
                }
            }
            return NativeCallResult::value(Value::from_list(std::move(out)));
        });

    define_native_result_function_entity(
        env, "map",
        [token](std::vector<Value> args) -> NativeCallResult
        {
            auto active = acquire_runtime(token);
            if (!active)
            {
                return NativeCallResult::runtime_error("module runtime is closed");
            }
            if (args.size() < 2 || args[0].kind() != ValueKind::List ||
                args[1].kind() != ValueKind::Closure)
            {
                return NativeCallResult::value(Value::nil());
            }
            std::vector<Value> out;
            out.reserve(args[0].as_list().size());
            for (const auto& elem : args[0].as_list())
            {
                auto result = call_fn(*active.evaluator(), args[1], {elem});
                if (result.kind() != NativeCallResult::Kind::Value)
                {
                    return result;
                }
                out.push_back(std::move(result.value()));
            }
            return NativeCallResult::value(Value::from_list(std::move(out)));
        });

    define_native_result_function_entity(
        env, "reduce",
        [token](std::vector<Value> args) -> NativeCallResult
        {
            auto active = acquire_runtime(token);
            if (!active)
            {
                return NativeCallResult::runtime_error("module runtime is closed");
            }
            if (args.size() < 3 || args[0].kind() != ValueKind::List ||
                args[2].kind() != ValueKind::Closure)
            {
                return NativeCallResult::value(Value::nil());
            }
            Value acc = args[1];
            for (const auto& elem : args[0].as_list())
            {
                auto result = call_fn(*active.evaluator(), args[2], {acc, elem});
                if (result.kind() != NativeCallResult::Kind::Value)
                {
                    return result;
                }
                acc = std::move(result.value());
            }
            return NativeCallResult::value(std::move(acc));
        });

    define_native_result_function_entity(
        env, "collect",
        [limits](std::vector<Value> args) -> NativeCallResult
        {
            if (args.empty())
            {
                return NativeCallResult::value(Value::from_list({}));
            }
            if (args[0].kind() == ValueKind::Range)
            {
                const auto& range = args[0].as_range();
                if (!range.start || !range.end || *range.start > *range.end)
                {
                    return NativeCallResult::value(Value::from_list({}));
                }
                const auto difference =
                    static_cast<uint64_t>(*range.end) - static_cast<uint64_t>(*range.start);
                if ((range.inclusive && difference == std::numeric_limits<uint64_t>::max()) ||
                    difference + (range.inclusive ? 1U : 0U) > limits->collection_elements)
                {
                    return NativeCallResult::runtime_error("collection element limit exceeded");
                }
                const auto count =
                    static_cast<std::size_t>(difference + (range.inclusive ? 1U : 0U));
                std::vector<Value> out;
                out.reserve(count);
                int64_t current = *range.start;
                while (current < *range.end)
                {
                    out.push_back(Value::from_int(current));
                    ++current;
                }
                if (range.inclusive)
                {
                    out.push_back(Value::from_int(*range.end));
                }
                return NativeCallResult::value(Value::from_list(std::move(out)));
            }
            if (args[0].kind() == ValueKind::List)
            {
                if (args[0].as_list().size() > limits->collection_elements)
                {
                    return NativeCallResult::runtime_error("collection element limit exceeded");
                }
                return NativeCallResult::value(std::move(args[0]));
            }
            return NativeCallResult::value(Value::from_list({}));
        });

    define_native_result_function_entity(
        env, "flatMap",
        [token](std::vector<Value> args) -> NativeCallResult
        {
            auto active = acquire_runtime(token);
            if (!active)
            {
                return NativeCallResult::runtime_error("module runtime is closed");
            }
            if (args.size() < 2 || args[0].kind() != ValueKind::List ||
                args[1].kind() != ValueKind::Closure)
            {
                return NativeCallResult::value(Value::nil());
            }
            std::vector<Value> out;
            for (const auto& elem : args[0].as_list())
            {
                auto result = call_fn(*active.evaluator(), args[1], {elem});
                if (result.kind() != NativeCallResult::Kind::Value)
                {
                    return result;
                }
                auto& mapped = result.value();
                if (mapped.kind() == ValueKind::List)
                {
                    for (const auto& inner : mapped.as_list())
                    {
                        out.push_back(inner);
                    }
                }
            }
            return NativeCallResult::value(Value::from_list(std::move(out)));
        });

    define_native_result_function_entity(
        env, "sort",
        [token](std::vector<Value> args) -> NativeCallResult
        {
            if (args.empty() || args[0].kind() != ValueKind::List)
            {
                return NativeCallResult::value(Value::nil());
            }
            auto elems = args[0].as_list();
            if (args.size() > 1 && args[1].kind() == ValueKind::Closure)
            {
                auto active = acquire_runtime(token);
                if (!active)
                {
                    return NativeCallResult::runtime_error("module runtime is closed");
                }
                auto result = stable_sort_with_callback(elems, *active.evaluator(), args[1]);
                if (result.kind() != NativeCallResult::Kind::Value)
                {
                    return result;
                }
            }
            else
            {
                std::stable_sort(elems.begin(), elems.end(),
                                 [](const Value& lhs, const Value& rhs)
                                 {
                                     auto ordering = lhs <=> rhs;
                                     return ordering != std::partial_ordering::unordered &&
                                            ordering < 0;
                                 });
            }
            return NativeCallResult::value(Value::from_list(std::move(elems)));
        });

    define_native_result_function_entity(
        env, "sortBy",
        [token](std::vector<Value> args) -> NativeCallResult
        {
            auto active = acquire_runtime(token);
            if (!active)
            {
                return NativeCallResult::runtime_error("module runtime is closed");
            }
            if (args.size() < 2 || args[0].kind() != ValueKind::List ||
                args[1].kind() != ValueKind::Closure)
            {
                return NativeCallResult::value(Value::nil());
            }
            std::vector<std::pair<Value, Value>> keyed;
            keyed.reserve(args[0].as_list().size());
            for (const auto& element : args[0].as_list())
            {
                auto key = call_fn(*active.evaluator(), args[1], {element});
                if (key.kind() != NativeCallResult::Kind::Value)
                {
                    return key;
                }
                keyed.emplace_back(element, std::move(key.value()));
            }
            std::stable_sort(keyed.begin(), keyed.end(),
                             [](const auto& lhs, const auto& rhs)
                             {
                                 auto ordering = lhs.second <=> rhs.second;
                                 return ordering != std::partial_ordering::unordered &&
                                        ordering < 0;
                             });
            std::vector<Value> elems;
            elems.reserve(keyed.size());
            for (auto& [element, key] : keyed)
            {
                (void)key;
                elems.push_back(std::move(element));
            }
            return NativeCallResult::value(Value::from_list(std::move(elems)));
        });

    define_native_result_function_entity(
        env, "groupBy",
        [token](std::vector<Value> args) -> NativeCallResult
        {
            auto active = acquire_runtime(token);
            if (!active)
            {
                return NativeCallResult::runtime_error("module runtime is closed");
            }
            if (args.size() < 2 || args[0].kind() != ValueKind::List ||
                args[1].kind() != ValueKind::Closure)
            {
                return NativeCallResult::value(Value::nil());
            }
            std::vector<std::pair<Value, std::vector<Value>>> groups;
            for (const auto& elem : args[0].as_list())
            {
                auto result = call_fn(*active.evaluator(), args[1], {elem});
                if (result.kind() != NativeCallResult::Kind::Value)
                {
                    return result;
                }
                Value key = std::move(result.value());
                auto it = std::find_if(groups.begin(), groups.end(),
                                       [&](const auto& group) { return group.first == key; });
                if (it == groups.end())
                {
                    groups.emplace_back(key, std::vector<Value>{elem});
                }
                else
                {
                    it->second.push_back(elem);
                }
            }

            std::vector<Value> out;
            out.reserve(groups.size());
            for (auto& group : groups)
            {
                out.push_back(Value::from_named_tuple(std::map<std::string, Value>{
                    {"key", std::move(group.first)},
                    {"values", Value::from_list(std::move(group.second))},
                }));
            }
            return NativeCallResult::value(Value::from_list(std::move(out)));
        });

    define_native_function_entity(env, "zip",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.size() < 2 || args[0].kind() != ValueKind::List ||
                                          args[1].kind() != ValueKind::List)
                                      {
                                          return Value::nil();
                                      }
                                      const auto& left = args[0].as_list();
                                      const auto& right = args[1].as_list();
                                      std::vector<Value> out;
                                      const auto count = std::min(left.size(), right.size());
                                      out.reserve(count);
                                      for (std::size_t i = 0; i < count; ++i)
                                      {
                                          out.push_back(Value::from_list({left[i], right[i]}));
                                      }
                                      return Value::from_list(std::move(out));
                                  });

    define_native_function_entity(
        env, "take",
        [](std::vector<Value> args) -> Value
        {
            if (args.size() < 2 || args[0].kind() != ValueKind::List ||
                args[1].kind() != ValueKind::Int)
            {
                return Value::nil();
            }
            const auto& elems = args[0].as_list();
            auto n = std::max<int64_t>(0, args[1].as_int());
            auto count = std::min<std::size_t>(static_cast<std::size_t>(n), elems.size());
            auto end = std::next(elems.begin(), static_cast<std::ptrdiff_t>(count));
            return Value::from_list(std::vector<Value>{elems.begin(), end});
        });

    define_native_function_entity(
        env, "drop",
        [](std::vector<Value> args) -> Value
        {
            if (args.size() < 2 || args[0].kind() != ValueKind::List ||
                args[1].kind() != ValueKind::Int)
            {
                return Value::nil();
            }
            const auto& elems = args[0].as_list();
            auto n = std::max<int64_t>(0, args[1].as_int());
            auto offset = std::min<std::size_t>(static_cast<std::size_t>(n), elems.size());
            auto begin = std::next(elems.begin(), static_cast<std::ptrdiff_t>(offset));
            return Value::from_list(std::vector<Value>{begin, elems.end()});
        });

    define_native_result_function_entity(
        env, "forEach",
        [token](std::vector<Value> args) -> NativeCallResult
        {
            auto active = acquire_runtime(token);
            if (!active)
            {
                return NativeCallResult::runtime_error("module runtime is closed");
            }
            if (args.size() < 2 || args[0].kind() != ValueKind::List ||
                args[1].kind() != ValueKind::Closure)
            {
                return NativeCallResult::value(Value::nil());
            }
            for (const auto& elem : args[0].as_list())
            {
                auto result = call_fn(*active.evaluator(), args[1], {elem});
                if (result.kind() != NativeCallResult::Kind::Value)
                {
                    return result;
                }
            }
            return NativeCallResult::value(Value::nil());
        });

    // ── String ────────────────────────────────────────────────────────────────
    define_native_function_entity(env, "length",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.empty())
                                      {
                                          return Value::from_int(0);
                                      }
                                      if (args[0].kind() == ValueKind::String)
                                      {
                                          return Value::from_int(
                                              static_cast<int64_t>(args[0].as_string().size()));
                                      }
                                      return Value::from_int(0);
                                  });

    define_native_function_entity(env, "toUpperCase",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.empty() || args[0].kind() != ValueKind::String)
                                      {
                                          return Value::nil();
                                      }
                                      std::string s = args[0].as_string();
                                      for (char& c : s)
                                      {
                                          c = static_cast<char>(
                                              std::toupper(static_cast<unsigned char>(c)));
                                      }
                                      return Value::from_string(std::move(s));
                                  });

    define_native_function_entity(env, "toLowerCase",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.empty() || args[0].kind() != ValueKind::String)
                                      {
                                          return Value::nil();
                                      }
                                      std::string s = args[0].as_string();
                                      for (char& c : s)
                                      {
                                          c = static_cast<char>(
                                              std::tolower(static_cast<unsigned char>(c)));
                                      }
                                      return Value::from_string(std::move(s));
                                  });

    // ── Environment ──────────────────────────────────────────────────────────
    define_native_result_function_entity(
        env, "env",
        [host](std::vector<Value> args) -> NativeCallResult
        {
            if (args.empty() || args[0].kind() != ValueKind::String)
            {
                return NativeCallResult::value(Value::nil());
            }
            auto value = host->environment(args[0].as_string());
            if (!value)
            {
                return host_error_result(value.error());
            }
            return NativeCallResult::value(*value ? Value::from_string(**value) : Value::nil());
        });

    define_native_result_function_entity(
        env, "envOr",
        [host](std::vector<Value> args) -> NativeCallResult
        {
            Value fallback = args.size() > 1 && args[1].kind() == ValueKind::String
                                 ? args[1]
                                 : Value::from_string("");
            if (args.empty() || args[0].kind() != ValueKind::String)
            {
                return NativeCallResult::value(std::move(fallback));
            }
            auto value = host->environment(args[0].as_string());
            if (!value)
            {
                return host_error_result(value.error());
            }
            return NativeCallResult::value(*value ? Value::from_string(**value)
                                                  : std::move(fallback));
        });

    // ── OS result/error shapes ───────────────────────────────────────────────
    define_native_function_entity(env, "processResult",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      std::string stdout_text;
                                      std::string stderr_text;
                                      int64_t code = 0;
                                      if (!args.empty() && args[0].kind() == ValueKind::String)
                                      {
                                          stdout_text = args[0].as_string();
                                      }
                                      if (args.size() > 1 && args[1].kind() == ValueKind::String)
                                      {
                                          stderr_text = args[1].as_string();
                                      }
                                      if (args.size() > 2 && args[2].kind() == ValueKind::Int)
                                      {
                                          code = args[2].as_int();
                                      }
                                      return make_process_result(std::move(stdout_text),
                                                                 std::move(stderr_text), code);
                                  });

    define_native_function_entity(env, "ioError",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      std::string message = "I/O error";
                                      int64_t code = 1;
                                      Value path = Value::nil();
                                      if (!args.empty() && args[0].kind() == ValueKind::String)
                                      {
                                          message = args[0].as_string();
                                      }
                                      if (args.size() > 1 && args[1].kind() == ValueKind::Int)
                                      {
                                          code = args[1].as_int();
                                      }
                                      if (args.size() > 2 && args[2].kind() == ValueKind::Path)
                                      {
                                          path = args[2];
                                      }
                                      return make_io_error(std::move(message), code,
                                                           std::move(path));
                                  });

    define_native_result_function_entity(env, "failIO",
                                         [](std::vector<Value> args) -> NativeCallResult
                                         {
                                             std::string message = "I/O error";
                                             if (!args.empty() &&
                                                 args[0].kind() == ValueKind::String)
                                             {
                                                 message = args[0].as_string();
                                             }
                                             return io_error_result(std::move(message));
                                         });

    // ── Process execution ──────────────────────────────────────────────────
    define_native_result_function_entity(
        env, "run",
        [host](std::vector<Value> args) -> NativeCallResult
        {
            if (args.empty() || args[0].kind() != ValueKind::String)
            {
                return io_error_result("run expects a command string");
            }

            auto result = host->run_shell(args[0].as_string());
            if (!result)
            {
                return host_error_result(result.error());
            }
            return NativeCallResult::value(make_process_result(
                std::move(result->stdout_text), std::move(result->stderr_text), result->exit_code));
        });

    // ── Filesystem queries ──────────────────────────────────────────────────
    define_native_result_function_entity(
        env, "pwd",
        [host](std::vector<Value>) -> NativeCallResult
        {
            auto filesystem = host->filesystem();
            if (!filesystem)
            {
                return io_error_result("filesystem root unavailable");
            }
            auto current = filesystem->pwd();
            if (!current)
            {
                return fs_error_result(current.error());
            }
            return NativeCallResult::value(Value::from_path(std::move(*current)));
        });

    auto file_kind =
        [host](std::vector<Value> args) -> std::expected<platform::FileKind, NativeCallResult>
    {
        if (args.empty())
        {
            return platform::FileKind::Missing;
        }
        auto path = path_from_value(args[0]);
        if (!path)
        {
            return platform::FileKind::Missing;
        }
        auto filesystem = host->filesystem();
        if (!filesystem)
        {
            return std::unexpected(io_error_result("filesystem root unavailable"));
        }
        auto kind = filesystem->kind(path->string());
        if (!kind)
        {
            return std::unexpected(fs_error_result(kind.error()));
        }
        return *kind;
    };

    define_native_result_function_entity(
        env, "exists",
        [file_kind](std::vector<Value> args) -> NativeCallResult
        {
            auto kind = file_kind(std::move(args));
            if (!kind)
            {
                return std::move(kind.error());
            }
            return NativeCallResult::value(Value::from_bool(*kind != platform::FileKind::Missing));
        });

    define_native_result_function_entity(
        env, "isFile",
        [file_kind](std::vector<Value> args) -> NativeCallResult
        {
            auto kind = file_kind(std::move(args));
            if (!kind)
            {
                return std::move(kind.error());
            }
            return NativeCallResult::value(Value::from_bool(*kind == platform::FileKind::Regular));
        });

    define_native_result_function_entity(env, "isDir",
                                         [file_kind](std::vector<Value> args) -> NativeCallResult
                                         {
                                             auto kind = file_kind(std::move(args));
                                             if (!kind)
                                             {
                                                 return std::move(kind.error());
                                             }
                                             return NativeCallResult::value(Value::from_bool(
                                                 *kind == platform::FileKind::Directory));
                                         });

    // ── Filesystem effects ─────────────────────────────────────────────────
    define_native_result_function_entity(
        env, "ls",
        [host, limits](std::vector<Value> args) -> NativeCallResult
        {
            if (args.empty())
            {
                return io_error_result("ls expects a path");
            }
            auto path = path_from_value(args[0]);
            if (!path)
            {
                return io_error_result("ls expects a path");
            }

            auto filesystem = host->filesystem();
            if (!filesystem)
            {
                return io_error_result("filesystem root unavailable");
            }
            auto listing = filesystem->list(path->string(), limits->directory_entries);
            if (!listing)
            {
                return fs_error_result(listing.error());
            }
            std::vector<Value> entries;
            entries.reserve(listing->size());
            for (const auto& entry : *listing)
            {
                entries.push_back(Value::from_path(entry));
            }
            return NativeCallResult::value(Value::from_list(std::move(entries)));
        });

    define_native_result_function_entity(
        env, "cat",
        [host, limits](std::vector<Value> args) -> NativeCallResult
        {
            const std::vector<Value>* paths = &args;
            if (args.size() == 1 && args[0].kind() == ValueKind::List)
            {
                paths = &args[0].as_list();
            }

            auto filesystem = host->filesystem();
            if (!filesystem)
            {
                return io_error_result("filesystem root unavailable");
            }
            std::vector<std::string> filenames;
            filenames.reserve(paths->size());
            for (const auto& arg : *paths)
            {
                auto path = path_from_value(arg);
                if (!path)
                {
                    return io_error_result("cat expects path arguments");
                }
                filenames.push_back(path->string());
            }
            auto contents = filesystem->read_files(filenames, limits->content_bytes);
            if (!contents)
            {
                return fs_error_result(contents.error());
            }
            return NativeCallResult::value(Value::from_string(std::move(*contents)));
        });

    define_native_result_function_entity(
        env, "grep",
        [host, limits](std::vector<Value> args) -> NativeCallResult
        {
            if (args.size() < 2 || args[0].kind() != ValueKind::String)
            {
                return io_error_result("grep expects a pattern string and path");
            }
            auto path = path_from_value(args[1]);
            if (!path)
            {
                return io_error_result("grep expects a pattern string and path");
            }

            auto filesystem = host->filesystem();
            if (!filesystem)
            {
                return io_error_result("filesystem root unavailable");
            }
            auto contents = filesystem->read_files({path->string()}, limits->content_bytes);
            if (!contents)
            {
                return fs_error_result(contents.error());
            }

            std::vector<Value> lines;
            const auto& pattern = args[0].as_string();
            std::istringstream input{*contents};
            std::string line;
            while (std::getline(input, line))
            {
                if (line.find(pattern) != std::string::npos)
                {
                    if (lines.size() >= limits->collection_elements)
                    {
                        return NativeCallResult::runtime_error("collection element limit exceeded");
                    }
                    lines.push_back(Value::from_string(line));
                }
            }
            return NativeCallResult::value(Value::from_list(std::move(lines)));
        });

    define_native_result_function_entity(
        env, "mkdir",
        [host](std::vector<Value> args) -> NativeCallResult
        {
            if (args.empty())
            {
                return io_error_result("mkdir expects a path");
            }
            auto path = path_from_value(args[0]);
            if (!path)
            {
                return io_error_result("mkdir expects a path");
            }
            bool recursive =
                args.size() > 1 && args[1].kind() == ValueKind::Bool && args[1].as_bool();

            auto filesystem = host->filesystem();
            if (!filesystem)
            {
                return io_error_result("filesystem root unavailable");
            }
            auto created = filesystem->make_directory(path->string(), recursive);
            if (!created)
            {
                return fs_error_result(created.error());
            }
            return NativeCallResult::value(Value::from_path(std::move(*created)));
        });

    define_native_result_function_entity(
        env, "cd",
        [host](std::vector<Value> args) -> NativeCallResult
        {
            if (args.empty())
            {
                return io_error_result("cd expects a path");
            }
            auto path = path_from_value(args[0]);
            if (!path)
            {
                return io_error_result("cd expects a path");
            }

            auto filesystem = host->filesystem();
            if (!filesystem)
            {
                return io_error_result("filesystem root unavailable");
            }
            auto previous = filesystem->change_directory(path->string());
            if (!previous)
            {
                return fs_error_result(previous.error());
            }
            return NativeCallResult::value(Value::from_path(std::move(*previous)));
        });

    // ── Type predicates ───────────────────────────────────────────────────────
    define_native_function_entity(env, "isNil", [](std::vector<Value> args) -> Value
                                  { return Value::from_bool(!args.empty() && args[0].is_nil()); });
    define_native_function_entity(
        env, "isInt", [](std::vector<Value> args) -> Value
        { return Value::from_bool(!args.empty() && args[0].kind() == ValueKind::Int); });
    define_native_function_entity(
        env, "isFloat", [](std::vector<Value> args) -> Value
        { return Value::from_bool(!args.empty() && args[0].kind() == ValueKind::Float); });
    define_native_function_entity(
        env, "isString", [](std::vector<Value> args) -> Value
        { return Value::from_bool(!args.empty() && args[0].kind() == ValueKind::String); });
    define_native_function_entity(
        env, "isBool", [](std::vector<Value> args) -> Value
        { return Value::from_bool(!args.empty() && args[0].kind() == ValueKind::Bool); });
    define_native_function_entity(
        env, "isList", [](std::vector<Value> args) -> Value
        { return Value::from_bool(!args.empty() && args[0].kind() == ValueKind::List); });
    define_native_function_entity(
        env, "isDict", [](std::vector<Value> args) -> Value
        { return Value::from_bool(!args.empty() && args[0].kind() == ValueKind::Dict); });
    define_native_function_entity(
        env, "isFunction", [](std::vector<Value> args) -> Value
        { return Value::from_bool(!args.empty() && args[0].kind() == ValueKind::Closure); });
}

} // namespace elysc
