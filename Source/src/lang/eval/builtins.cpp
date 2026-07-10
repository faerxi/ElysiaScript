#include "builtins.hpp"

#include "evaluator.hpp"
#include "value.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>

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

elysc::Value path_error_value(const std::filesystem::path& path)
{
    return elysc::Value::from_path(path.string());
}

std::string shell_quote(const std::string& text)
{
    std::string quoted = "'";
    for (char c : text)
    {
        if (c == '\'')
        {
            quoted += "'\\''";
        }
        else
        {
            quoted += c;
        }
    }
    quoted += "'";
    return quoted;
}

std::filesystem::path temp_stderr_path()
{
    static unsigned long counter = 0;
    std::error_code error;
    auto root = std::filesystem::temp_directory_path(error);
    if (error)
    {
        root = "/tmp";
    }
    return root /
           ("elysia_run_stderr_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
}

int64_t process_exit_code(int status)
{
    if (WIFEXITED(status))
    {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status))
    {
        return 128 + WTERMSIG(status);
    }
    return status;
}

std::string read_text_file(const std::filesystem::path& path)
{
    std::ifstream input{path, std::ios::binary};
    return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
}

} // namespace

namespace elysc
{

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

// Helper: call a closure value (native or interpreted)
static Value call_fn(Evaluator& ev, Value& fn_val, std::vector<Value> args)
{
    if (fn_val.kind() != ValueKind::Closure)
    {
        return Value::nil();
    }
    ClosureVal& fn = fn_val.as_closure();
    auto res = ev.invoke(fn, std::move(args));
    if (res)
    {
        return std::move(*res);
    }
    return Value::nil();
}

void register_builtins(Environment& env, Evaluator& ev)
{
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

    define_native_function_entity(env, "toInt",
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

    define_native_function_entity(env, "toFloat",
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
    define_native_function_entity(env, "abs",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.empty())
                                      {
                                          return Value::nil();
                                      }
                                      if (args[0].kind() == ValueKind::Int)
                                      {
                                          return Value::from_int(std::abs(args[0].as_int()));
                                      }
                                      if (args[0].kind() == ValueKind::Float)
                                      {
                                          return Value::from_float(std::abs(args[0].as_float()));
                                      }
                                      return Value::nil();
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

    define_native_function_entity(env, "filter",
                                  [&ev](std::vector<Value> args) -> Value
                                  {
                                      if (args.size() < 2 || args[0].kind() != ValueKind::List)
                                      {
                                          return Value::nil();
                                      }
                                      if (args[1].kind() != ValueKind::Closure)
                                      {
                                          return Value::nil();
                                      }
                                      std::vector<Value> out;
                                      for (const auto& elem : args[0].as_list())
                                      {
                                          Value res = call_fn(ev, args[1], {elem});
                                          if (res.is_truthy())
                                          {
                                              out.push_back(elem);
                                          }
                                      }
                                      return Value::from_list(std::move(out));
                                  });

    define_native_function_entity(env, "map",
                                  [&ev](std::vector<Value> args) -> Value
                                  {
                                      if (args.size() < 2 || args[0].kind() != ValueKind::List)
                                      {
                                          return Value::nil();
                                      }
                                      if (args[1].kind() != ValueKind::Closure)
                                      {
                                          return Value::nil();
                                      }
                                      std::vector<Value> out;
                                      out.reserve(args[0].as_list().size());
                                      for (const auto& elem : args[0].as_list())
                                      {
                                          out.push_back(call_fn(ev, args[1], {elem}));
                                      }
                                      return Value::from_list(std::move(out));
                                  });

    define_native_function_entity(env, "reduce",
                                  [&ev](std::vector<Value> args) -> Value
                                  {
                                      if (args.size() < 3 || args[0].kind() != ValueKind::List)
                                      {
                                          return Value::nil();
                                      }
                                      if (args[2].kind() != ValueKind::Closure)
                                      {
                                          return Value::nil();
                                      }
                                      Value acc = args[1];
                                      for (const auto& elem : args[0].as_list())
                                      {
                                          acc = call_fn(ev, args[2], {acc, elem});
                                      }
                                      return acc;
                                  });

    define_native_function_entity(env, "collect",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      // Materialise a range into a list
                                      if (args.empty())
                                      {
                                          return Value::from_list({});
                                      }
                                      if (args[0].kind() == ValueKind::Range)
                                      {
                                          const auto& r = args[0].as_range();
                                          if (!r.start || !r.end)
                                          {
                                              return Value::from_list({});
                                          } // infinite — refuse
                                          std::vector<Value> out;
                                          int64_t s = *r.start;
                                          int64_t e = r.inclusive ? *r.end : *r.end - 1;
                                          for (int64_t i = s; i <= e; ++i)
                                          {
                                              out.push_back(Value::from_int(i));
                                          }
                                          return Value::from_list(std::move(out));
                                      }
                                      if (args[0].kind() == ValueKind::List)
                                      {
                                          return args[0];
                                      }
                                      return Value::from_list({});
                                  });

    define_native_function_entity(env, "flatMap",
                                  [&ev](std::vector<Value> args) -> Value
                                  {
                                      if (args.size() < 2 || args[0].kind() != ValueKind::List ||
                                          args[1].kind() != ValueKind::Closure)
                                      {
                                          return Value::nil();
                                      }
                                      std::vector<Value> out;
                                      for (const auto& elem : args[0].as_list())
                                      {
                                          Value mapped = call_fn(ev, args[1], {elem});
                                          if (mapped.kind() == ValueKind::List)
                                          {
                                              for (const auto& inner : mapped.as_list())
                                              {
                                                  out.push_back(inner);
                                              }
                                          }
                                      }
                                      return Value::from_list(std::move(out));
                                  });

    define_native_function_entity(
        env, "sort",
        [&ev](std::vector<Value> args) -> Value
        {
            if (args.empty() || args[0].kind() != ValueKind::List)
            {
                return Value::nil();
            }
            auto elems = args[0].as_list();
            if (args.size() > 1 && args[1].kind() == ValueKind::Closure)
            {
                std::stable_sort(elems.begin(), elems.end(),
                                 [&](const Value& lhs, const Value& rhs)
                                 {
                                     Value comparator = args[1];
                                     return call_fn(ev, comparator, {lhs, rhs}).is_truthy();
                                 });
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
            return Value::from_list(std::move(elems));
        });

    define_native_function_entity(
        env, "sortBy",
        [&ev](std::vector<Value> args) -> Value
        {
            if (args.size() < 2 || args[0].kind() != ValueKind::List ||
                args[1].kind() != ValueKind::Closure)
            {
                return Value::nil();
            }
            auto elems = args[0].as_list();
            std::stable_sort(elems.begin(), elems.end(),
                             [&](const Value& lhs, const Value& rhs)
                             {
                                 Value key_fn = args[1];
                                 Value lhs_key = call_fn(ev, key_fn, {lhs});
                                 Value rhs_key = call_fn(ev, key_fn, {rhs});
                                 auto ordering = lhs_key <=> rhs_key;
                                 return ordering != std::partial_ordering::unordered &&
                                        ordering < 0;
                             });
            return Value::from_list(std::move(elems));
        });

    define_native_function_entity(
        env, "groupBy",
        [&ev](std::vector<Value> args) -> Value
        {
            if (args.size() < 2 || args[0].kind() != ValueKind::List ||
                args[1].kind() != ValueKind::Closure)
            {
                return Value::nil();
            }
            std::vector<std::pair<Value, std::vector<Value>>> groups;
            for (const auto& elem : args[0].as_list())
            {
                Value key = call_fn(ev, args[1], {elem});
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
            return Value::from_list(std::move(out));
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

    define_native_function_entity(env, "forEach",
                                  [&ev](std::vector<Value> args) -> Value
                                  {
                                      if (args.size() < 2 || args[0].kind() != ValueKind::List ||
                                          args[1].kind() != ValueKind::Closure)
                                      {
                                          return Value::nil();
                                      }
                                      for (const auto& elem : args[0].as_list())
                                      {
                                          call_fn(ev, args[1], {elem});
                                      }
                                      return Value::nil();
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
    define_native_function_entity(env, "env",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.empty() || args[0].kind() != ValueKind::String)
                                      {
                                          return Value::nil();
                                      }
                                      const char* value = std::getenv(args[0].as_string().c_str());
                                      return value ? Value::from_string(value) : Value::nil();
                                  });

    define_native_function_entity(env, "envOr",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.empty() || args[0].kind() != ValueKind::String)
                                      {
                                          return args.size() > 1 &&
                                                         args[1].kind() == ValueKind::String
                                                     ? args[1]
                                                     : Value::from_string("");
                                      }
                                      const char* value = std::getenv(args[0].as_string().c_str());
                                      if (value)
                                      {
                                          return Value::from_string(value);
                                      }
                                      return args.size() > 1 && args[1].kind() == ValueKind::String
                                                 ? args[1]
                                                 : Value::from_string("");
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
        [](std::vector<Value> args) -> NativeCallResult
        {
            if (args.empty() || args[0].kind() != ValueKind::String)
            {
                return io_error_result("run expects a command string");
            }

            auto stderr_path = temp_stderr_path();
            auto command =
                "{ " + args[0].as_string() + "; } 2> " + shell_quote(stderr_path.string());
            FILE* pipe = ::popen(command.c_str(), "r");
            if (!pipe)
            {
                return io_error_result("failed to start process");
            }

            std::string stdout_text;
            std::array<char, 4096> buffer{};
            while (std::size_t n = std::fread(buffer.data(), 1, buffer.size(), pipe))
            {
                stdout_text.append(buffer.data(), n);
            }
            int status = ::pclose(pipe);
            auto stderr_text = read_text_file(stderr_path);

            std::error_code remove_error;
            std::filesystem::remove(stderr_path, remove_error);

            if (status == -1)
            {
                return io_error_result("failed to collect process result");
            }
            return NativeCallResult::value(make_process_result(
                std::move(stdout_text), std::move(stderr_text), process_exit_code(status)));
        });

    // ── Filesystem queries ──────────────────────────────────────────────────
    define_native_result_function_entity(
        env, "pwd",
        [](std::vector<Value>) -> NativeCallResult
        {
            std::error_code error;
            auto current = std::filesystem::current_path(error);
            if (error)
            {
                return io_error_result(error.message(), error.value());
            }
            return NativeCallResult::value(Value::from_path(current.string()));
        });

    define_native_function_entity(env, "exists",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.empty())
                                      {
                                          return Value::from_bool(false);
                                      }
                                      auto path = path_from_value(args[0]);
                                      if (!path)
                                      {
                                          return Value::from_bool(false);
                                      }
                                      std::error_code error;
                                      return Value::from_bool(
                                          std::filesystem::exists(*path, error));
                                  });

    define_native_function_entity(env, "isFile",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.empty())
                                      {
                                          return Value::from_bool(false);
                                      }
                                      auto path = path_from_value(args[0]);
                                      if (!path)
                                      {
                                          return Value::from_bool(false);
                                      }
                                      std::error_code error;
                                      return Value::from_bool(
                                          std::filesystem::is_regular_file(*path, error));
                                  });

    define_native_function_entity(env, "isDir",
                                  [](std::vector<Value> args) -> Value
                                  {
                                      if (args.empty())
                                      {
                                          return Value::from_bool(false);
                                      }
                                      auto path = path_from_value(args[0]);
                                      if (!path)
                                      {
                                          return Value::from_bool(false);
                                      }
                                      std::error_code error;
                                      return Value::from_bool(
                                          std::filesystem::is_directory(*path, error));
                                  });

    // ── Filesystem effects ─────────────────────────────────────────────────
    define_native_result_function_entity(
        env, "ls",
        [](std::vector<Value> args) -> NativeCallResult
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

            std::error_code error;
            std::filesystem::directory_iterator it{*path, error};
            if (error)
            {
                return io_error_result(error.message(), error.value(), path_error_value(*path));
            }

            std::vector<Value> entries;
            std::filesystem::directory_iterator end;
            for (; it != end; it.increment(error))
            {
                entries.push_back(Value::from_path(it->path().string()));
            }
            if (error)
            {
                return io_error_result(error.message(), error.value(), path_error_value(*path));
            }
            std::sort(entries.begin(), entries.end(), [](const Value& lhs, const Value& rhs)
                      { return lhs.as_string() < rhs.as_string(); });
            return NativeCallResult::value(Value::from_list(std::move(entries)));
        });

    define_native_result_function_entity(
        env, "cat",
        [](std::vector<Value> args) -> NativeCallResult
        {
            const std::vector<Value>* paths = &args;
            if (args.size() == 1 && args[0].kind() == ValueKind::List)
            {
                paths = &args[0].as_list();
            }

            std::string contents;
            for (const auto& arg : *paths)
            {
                auto path = path_from_value(arg);
                if (!path)
                {
                    return io_error_result("cat expects path arguments");
                }
                std::ifstream input{*path, std::ios::binary};
                if (!input)
                {
                    return io_error_result("failed to read file", 1, path_error_value(*path));
                }
                contents.append(std::istreambuf_iterator<char>{input},
                                std::istreambuf_iterator<char>{});
            }
            return NativeCallResult::value(Value::from_string(std::move(contents)));
        });

    define_native_result_function_entity(
        env, "grep",
        [](std::vector<Value> args) -> NativeCallResult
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

            std::ifstream input{*path};
            if (!input)
            {
                return io_error_result("failed to read file", 1, path_error_value(*path));
            }

            std::vector<Value> lines;
            const auto& pattern = args[0].as_string();
            std::string line;
            while (std::getline(input, line))
            {
                if (line.find(pattern) != std::string::npos)
                {
                    lines.push_back(Value::from_string(line));
                }
            }
            return NativeCallResult::value(Value::from_list(std::move(lines)));
        });

    define_native_result_function_entity(
        env, "mkdir",
        [](std::vector<Value> args) -> NativeCallResult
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

            std::error_code error;
            if (recursive)
            {
                std::filesystem::create_directories(*path, error);
            }
            else
            {
                std::filesystem::create_directory(*path, error);
            }
            if (error)
            {
                return io_error_result(error.message(), error.value(), path_error_value(*path));
            }
            return NativeCallResult::value(Value::from_path(path->string()));
        });

    define_native_result_function_entity(
        env, "cd",
        [](std::vector<Value> args) -> NativeCallResult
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

            std::error_code error;
            auto previous = std::filesystem::current_path(error);
            if (error)
            {
                return io_error_result(error.message(), error.value());
            }
            std::filesystem::current_path(*path, error);
            if (error)
            {
                return io_error_result(error.message(), error.value(), path_error_value(*path));
            }
            return NativeCallResult::value(Value::from_path(previous.string()));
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
}

} // namespace elysc
