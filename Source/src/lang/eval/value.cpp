#include "value.hpp"

#include <algorithm>
#include <cassert>
#include <sstream>
#include <unordered_set>

namespace elysc
{

// ── Constructors / destructor ─────────────────────────────────────────────────
Value::Value() noexcept = default;
Value::~Value() = default;
Value::Value(Value const&) = default;
Value::Value(Value&&) noexcept = default;
Value& Value::operator=(Value const&) = default;
Value& Value::operator=(Value&&) noexcept = default;

Value Value::deep_clone() const
{
    Value out;
    out._kind = _kind;
    switch (_kind)
    {
        case ValueKind::Nil:
            break;
        case ValueKind::Bool:
            out._bool = _bool;
            break;
        case ValueKind::Int:
            out._int = _int;
            break;
        case ValueKind::Float:
            out._float = _float;
            break;
        case ValueKind::Char:
            out._char = _char;
            break;
        case ValueKind::String:
        case ValueKind::Path:
        {
            auto text = payload_as<std::string>();
            out._payload = text ? std::make_shared<std::string>(*text) : nullptr;
            break;
        }
        case ValueKind::List:
        {
            auto list = payload_as<std::vector<Value>>();
            out._payload = std::make_shared<std::vector<Value>>();
            auto out_list = out.payload_as<std::vector<Value>>();
            if (list)
            {
                out_list->reserve(list->size());
                for (auto const& value : *list)
                {
                    out_list->push_back(value.deep_clone());
                }
            }
            break;
        }
        case ValueKind::NamedTuple:
        {
            auto tuple = payload_as<std::map<std::string, Value>>();
            out._payload = std::make_shared<std::map<std::string, Value>>();
            auto out_tuple = out.payload_as<std::map<std::string, Value>>();
            if (tuple)
            {
                for (auto const& [name, value] : *tuple)
                {
                    (*out_tuple)[name] = value.deep_clone();
                }
            }
            break;
        }
        case ValueKind::Dict:
        {
            auto dict = payload_as<std::vector<std::pair<Value, Value>>>();
            out._payload = std::make_shared<std::vector<std::pair<Value, Value>>>();
            auto out_dict = out.payload_as<std::vector<std::pair<Value, Value>>>();
            if (dict)
            {
                out_dict->reserve(dict->size());
                for (auto const& [key, value] : *dict)
                {
                    out_dict->push_back({key.deep_clone(), value.deep_clone()});
                }
            }
            break;
        }
        case ValueKind::Range:
        {
            auto range = payload_as<RangeVal>();
            out._payload = range ? std::make_shared<RangeVal>(*range) : nullptr;
            break;
        }
        case ValueKind::Closure:
            out._payload = payload_as<ClosureVal>();
            break;
        case ValueKind::StructType:
            out._payload = payload_as<StructTypeVal>();
            break;
        case ValueKind::StructInstance:
        {
            auto struct_inst = payload_as<StructInstanceVal>();
            if (struct_inst)
            {
                StructInstanceVal inst;
                inst.type_name = struct_inst->type_name;
                inst.fields = std::make_shared<std::map<std::string, Value>>();
                if (struct_inst->fields)
                {
                    for (auto const& [name, value] : *struct_inst->fields)
                        (*inst.fields)[name] = value.deep_clone();
                }
                out._payload = std::make_shared<StructInstanceVal>(std::move(inst));
            }
            break;
        }
        case ValueKind::Enum:
        {
            auto enum_val = payload_as<EnumVal>();
            if (enum_val)
            {
                EnumVal ev;
                ev.enum_name = enum_val->enum_name;
                ev.case_name = enum_val->case_name;
                ev.fields = std::make_shared<std::map<std::string, Value>>();
                if (enum_val->fields)
                {
                    for (auto const& [name, value] : *enum_val->fields)
                        (*ev.fields)[name] = value.deep_clone();
                }
                out._payload = std::make_shared<EnumVal>(std::move(ev));
            }
            break;
        }
        case ValueKind::Error:
        {
            auto error = payload_as<ErrorVal>();
            if (error)
            {
                out._payload = std::make_shared<ErrorVal>(ErrorVal{
                    error->type_name,
                    error->inner ? std::make_shared<Value>(error->inner->deep_clone()) : nullptr});
            }
            break;
        }
        case ValueKind::Ast:
            out._payload = payload_as<ast::Node>();
            break;
        case ValueKind::Some:
        {
            auto some_val = payload_as<SomeVal>();
            if (some_val)
            {
                SomeVal some;
                some.inner = some_val->inner
                                 ? std::make_shared<Value>(some_val->inner->deep_clone())
                                 : nullptr;
                some.vtable = some_val->vtable;
                out._payload = std::make_shared<SomeVal>(std::move(some));
            }
            break;
        }
        case ValueKind::Ref:
            out._payload = payload_as<RefVal>();
            break;
        case ValueKind::Async:
            out._payload = payload_as<AsyncVal>();
            break;
    }
    return out;
}

std::expected<Value, std::string> Value::clone_bounded(SharedExecutionLimits limits) const
{
    struct CloneContext
    {
        SharedExecutionLimits limits;
        std::size_t depth{0};
        std::size_t elements{0};
        std::unordered_set<const void*> active;
    };
    struct CloneScope
    {
        CloneContext& context;
        const void* identity{};
        std::size_t element_count{};
        bool entered{false};

        CloneScope(CloneContext& clone_context, const void* heap_identity,
                   std::size_t current_elements)
            : context(clone_context), identity(heap_identity), element_count(current_elements)
        {
            if (context.depth >= context.limits->evaluator_recursion ||
                element_count > context.limits->collection_elements - context.elements ||
                (identity && context.active.contains(identity)))
            {
                return;
            }
            ++context.depth;
            context.elements += element_count;
            if (identity)
            {
                context.active.insert(identity);
            }
            entered = true;
        }

        ~CloneScope()
        {
            if (!entered)
            {
                return;
            }
            if (identity)
            {
                context.active.erase(identity);
            }
            --context.depth;
        }

        CloneScope(const CloneScope&) = delete;
        CloneScope& operator=(const CloneScope&) = delete;
        [[nodiscard]] explicit operator bool() const noexcept { return entered; }
    };

    CloneContext context{.limits = limits ? std::move(limits) : default_execution_limits(),
                         .depth = 0,
                         .elements = 0,
                         .active = {}};
    auto clone = [&context](this auto&& self,
                            const Value& source) -> std::expected<Value, std::string>
    {
        constexpr std::string_view limit_error{"clone limit exceeded"};
        switch (source.kind())
        {
            case ValueKind::Nil:
                return Value::nil();
            case ValueKind::Bool:
                return Value::from_bool(source.as_bool());
            case ValueKind::Int:
                return Value::from_int(source.as_int());
            case ValueKind::Float:
                return Value::from_float(source.as_float());
            case ValueKind::Char:
                return Value::from_char(source.as_char());
            case ValueKind::String:
                return Value::from_string(source.as_string());
            case ValueKind::Path:
                return Value::from_path(source.as_string());
            case ValueKind::Range:
                return Value::from_range(source.as_range());
            case ValueKind::Closure:
            case ValueKind::StructType:
            case ValueKind::Ast:
            case ValueKind::Ref:
            case ValueKind::Async:
                return source;
            case ValueKind::List:
            {
                const auto& list = source.as_list();
                CloneScope scope{context, list.data(), list.size()};
                if (!scope)
                {
                    return std::unexpected(std::string{limit_error});
                }
                std::vector<Value> cloned;
                cloned.reserve(list.size());
                for (const auto& element : list)
                {
                    auto item = self(element);
                    if (!item)
                    {
                        return item;
                    }
                    cloned.push_back(std::move(*item));
                }
                return Value::from_list(std::move(cloned));
            }
            case ValueKind::NamedTuple:
            {
                const auto& tuple = source.as_named_tuple();
                CloneScope scope{context, &tuple, tuple.size()};
                if (!scope)
                {
                    return std::unexpected(std::string{limit_error});
                }
                std::map<std::string, Value> cloned;
                for (const auto& [name, value] : tuple)
                {
                    auto item = self(value);
                    if (!item)
                    {
                        return item;
                    }
                    cloned.emplace(name, std::move(*item));
                }
                return Value::from_named_tuple(std::move(cloned));
            }
            case ValueKind::Dict:
            {
                const auto& dict = source.as_dict();
                CloneScope scope{context, dict.data(), dict.size()};
                if (!scope)
                {
                    return std::unexpected(std::string{limit_error});
                }
                std::vector<std::pair<Value, Value>> cloned;
                cloned.reserve(dict.size());
                for (const auto& [key, value] : dict)
                {
                    auto cloned_key = self(key);
                    auto cloned_value = self(value);
                    if (!cloned_key || !cloned_value)
                    {
                        return std::unexpected(std::string{limit_error});
                    }
                    cloned.push_back({std::move(*cloned_key), std::move(*cloned_value)});
                }
                return Value::from_dict(std::move(cloned));
            }
            case ValueKind::StructInstance:
            {
                const auto& instance = source.as_struct_instance();
                std::map<std::string, Value> fields;
                const auto field_count = instance.fields ? instance.fields->size() : 0U;
                CloneScope scope{context, instance.fields.get(), field_count};
                if (!scope)
                {
                    return std::unexpected(std::string{limit_error});
                }
                if (instance.fields)
                {
                    for (const auto& [name, value] : *instance.fields)
                    {
                        auto item = self(value);
                        if (!item)
                        {
                            return item;
                        }
                        fields.emplace(name, std::move(*item));
                    }
                }
                return Value::from_struct_instance(StructInstanceVal{
                    instance.type_name,
                    std::make_shared<std::map<std::string, Value>>(std::move(fields))});
            }
            case ValueKind::Enum:
            {
                const auto& enum_value = source.as_enum();
                std::map<std::string, Value> fields;
                const auto field_count = enum_value.fields ? enum_value.fields->size() : 0U;
                CloneScope scope{context, enum_value.fields.get(), field_count};
                if (!scope)
                {
                    return std::unexpected(std::string{limit_error});
                }
                if (enum_value.fields)
                {
                    for (const auto& [name, value] : *enum_value.fields)
                    {
                        auto item = self(value);
                        if (!item)
                        {
                            return item;
                        }
                        fields.emplace(name, std::move(*item));
                    }
                }
                return Value::from_enum(
                    EnumVal{enum_value.enum_name, enum_value.case_name,
                            std::make_shared<std::map<std::string, Value>>(std::move(fields))});
            }
            case ValueKind::Error:
            {
                const auto& error = source.as_error();
                auto inner = error.inner ? self(*error.inner)
                                         : std::expected<Value, std::string>{Value::nil()};
                if (!inner)
                {
                    return inner;
                }
                return Value::from_error(error.type_name, std::move(*inner));
            }
            case ValueKind::Some:
            {
                const auto& some = source.as_some();
                SomeVal clone_some;
                clone_some.vtable = some.vtable;
                if (some.inner)
                {
                    auto inner = self(*some.inner);
                    if (!inner)
                    {
                        return inner;
                    }
                    clone_some.inner = std::make_shared<Value>(std::move(*inner));
                }
                return Value::from_some(std::move(clone_some));
            }
        }
        return std::unexpected(std::string{limit_error});
    };
    return clone(*this);
}

AsyncTaskHandle::~AsyncTaskHandle()
{
    wait();
}

void AsyncTaskHandle::wait()
{
    std::scoped_lock lock(mutex);
    if (!task.valid())
    {
        return;
    }
    try
    {
        task.get();
    }
    catch (std::exception const& e)
    {
        if (terminal)
        {
            std::scoped_lock terminal_lock(terminal->mutex);
            terminal->value_is_runtime_error = true;
            terminal->runtime_error_message = e.what();
            terminal->completed = true;
        }
    }
    catch (...)
    {
        if (terminal)
        {
            std::scoped_lock terminal_lock(terminal->mutex);
            terminal->value_is_runtime_error = true;
            terminal->runtime_error_message = "async task failed";
            terminal->completed = true;
        }
    }
}

AsyncVal::~AsyncVal()
{
    host_task.reset();
}

// ── Factories ─────────────────────────────────────────────────────────────────
Value Value::nil() noexcept
{
    return {};
}

Value Value::from_bool(bool v) noexcept
{
    Value val;
    val._kind = ValueKind::Bool;
    val._bool = v;
    return val;
}

Value Value::from_int(int64_t v) noexcept
{
    Value val;
    val._kind = ValueKind::Int;
    val._int = v;
    return val;
}

Value Value::from_float(double v) noexcept
{
    Value val;
    val._kind = ValueKind::Float;
    val._float = v;
    return val;
}

Value Value::from_char(char32_t v) noexcept
{
    Value val;
    val._kind = ValueKind::Char;
    val._char = v;
    return val;
}

Value Value::from_string(std::string v)
{
    Value val;
    val._kind = ValueKind::String;
    val._payload = std::make_shared<std::string>(std::move(v));
    return val;
}

Value Value::from_path(std::string v)
{
    Value val;
    val._kind = ValueKind::Path;
    val._payload = std::make_shared<std::string>(std::move(v));
    return val;
}

Value Value::from_list(std::vector<Value> elements)
{
    Value val;
    val._kind = ValueKind::List;
    val._payload = std::make_shared<std::vector<Value>>(std::move(elements));
    return val;
}

Value Value::from_named_tuple(std::map<std::string, Value> fields)
{
    Value val;
    val._kind = ValueKind::NamedTuple;
    val._payload = std::make_shared<std::map<std::string, Value>>(std::move(fields));
    return val;
}

Value Value::from_dict(std::vector<std::pair<Value, Value>> entries)
{
    Value val;
    val._kind = ValueKind::Dict;
    val._payload = std::make_shared<std::vector<std::pair<Value, Value>>>(std::move(entries));
    return val;
}

Value Value::from_range(RangeVal rv) noexcept
{
    Value val;
    val._kind = ValueKind::Range;
    val._payload = std::make_shared<RangeVal>(rv);
    return val;
}

Value Value::from_closure(ClosureVal cv)
{
    Value val;
    val._kind = ValueKind::Closure;
    val._payload = std::make_shared<ClosureVal>(std::move(cv));
    return val;
}

Value Value::from_struct_type(StructTypeVal sv)
{
    Value val;
    val._kind = ValueKind::StructType;
    val._payload = std::make_shared<StructTypeVal>(std::move(sv));
    return val;
}

Value Value::from_struct_instance(StructInstanceVal sv)
{
    Value val;
    val._kind = ValueKind::StructInstance;
    val._payload = std::make_shared<StructInstanceVal>(std::move(sv));
    return val;
}

Value Value::from_enum(EnumVal ev)
{
    Value val;
    val._kind = ValueKind::Enum;
    val._payload = std::make_shared<EnumVal>(std::move(ev));
    return val;
}

Value Value::from_error(std::string type_name, Value inner)
{
    Value val;
    val._kind = ValueKind::Error;
    val._payload = std::make_shared<ErrorVal>(
        ErrorVal{std::move(type_name), std::make_shared<Value>(std::move(inner))});
    return val;
}

Value Value::from_ast(std::shared_ptr<ast::Node> node)
{
    Value val;
    val._kind = ValueKind::Ast;
    val._payload = std::move(node);
    return val;
}

Value Value::from_some(SomeVal sv)
{
    Value val;
    val._kind = ValueKind::Some;
    val._payload = std::make_shared<SomeVal>(std::move(sv));
    return val;
}

Value Value::from_ref(RefVal rv)
{
    Value val;
    val._kind = ValueKind::Ref;
    val._payload = std::make_shared<RefVal>(std::move(rv));
    return val;
}

Value Value::from_async(Value value)
{
    Value val;
    val._kind = ValueKind::Async;
    val._payload = std::make_shared<AsyncVal>();
    auto async = val.payload_as<AsyncVal>();
    async->state = AsyncState::Ready;
    async->value = std::make_shared<Value>(std::move(value));
    return val;
}

Value Value::from_async_throw(Value error)
{
    Value val;
    val._kind = ValueKind::Async;
    val._payload = std::make_shared<AsyncVal>();
    auto async = val.payload_as<AsyncVal>();
    async->state = AsyncState::Ready;
    async->value = std::make_shared<Value>(std::move(error));
    async->value_is_throw = true;
    return val;
}

Value Value::from_async_call(Value callable, std::vector<Value> args,
                             std::vector<std::string> arg_names, SourceSpan call_site,
                             std::shared_ptr<Environment> caller_env,
                             std::vector<std::string> ref_sources)
{
    Value val;
    val._kind = ValueKind::Async;
    val._payload = std::make_shared<AsyncVal>();
    auto async = val.payload_as<AsyncVal>();
    async->callable = std::make_shared<Value>(std::move(callable));
    async->args = std::move(args);
    async->arg_names = std::move(arg_names);
    async->call_site = call_site;
    async->caller_env = std::move(caller_env);
    async->ref_sources = std::move(ref_sources);
    return val;
}

// ── Truthy ────────────────────────────────────────────────────────────────────
bool Value::is_truthy() const noexcept
{
    switch (_kind)
    {
        case ValueKind::Nil:
            return false;
        case ValueKind::Bool:
            return _bool;
        case ValueKind::Int:
            return _int != 0;
        case ValueKind::Float:
            return _float != 0.0;
        case ValueKind::String:
        {
            auto text = payload_as<std::string>();
            return text && !text->empty();
        }
        case ValueKind::List:
        {
            auto list = payload_as<std::vector<Value>>();
            return list && !list->empty();
        }
        case ValueKind::NamedTuple:
            return true;
        case ValueKind::Dict:
        {
            auto dict = payload_as<std::vector<std::pair<Value, Value>>>();
            return dict && !dict->empty();
        }
        default:
            return true;
    }
}

// ── Type name ─────────────────────────────────────────────────────────────────
std::string Value::type_name() const noexcept
{
    switch (_kind)
    {
        case ValueKind::Nil:
            return "Nil";
        case ValueKind::Bool:
            return "Bool";
        case ValueKind::Int:
            return "Int";
        case ValueKind::Float:
            return "Float";
        case ValueKind::Char:
            return "Char";
        case ValueKind::String:
            return "String";
        case ValueKind::Path:
            return "Path";
        case ValueKind::List:
            return "List";
        case ValueKind::NamedTuple:
            return "Tuple";
        case ValueKind::Dict:
            return "Dict";
        case ValueKind::Range:
            return "Range";
        case ValueKind::Closure:
            return "Func";
        case ValueKind::StructType:
        {
            auto struct_type = payload_as<StructTypeVal>();
            return struct_type ? struct_type->name : "StructType";
        }
        case ValueKind::StructInstance:
        {
            auto struct_inst = payload_as<StructInstanceVal>();
            return struct_inst ? struct_inst->type_name : "Struct";
        }
        case ValueKind::Enum:
        {
            auto enum_val = payload_as<EnumVal>();
            return enum_val ? enum_val->enum_name : "Enum";
        }
        case ValueKind::Error:
        {
            auto error = payload_as<ErrorVal>();
            return error ? error->type_name : "Error";
        }
        case ValueKind::Ast:
            return "ASTNode";
        case ValueKind::Some:
        {
            auto some = payload_as<SomeVal>();
            return some && some->vtable ? some->vtable->trait_name : "Some";
        }
        case ValueKind::Ref:
        {
            auto ref = payload_as<RefVal>();
            auto cell = ref ? ref->get() : nullptr;
            return cell ? cell->type_name() : "Nil";
        }
        case ValueKind::Async:
            return "Async";
    }
    return "Unknown";
}

// ── Display ───────────────────────────────────────────────────────────────────
std::string Value::to_display() const
{
    switch (_kind)
    {
        case ValueKind::Nil:
            return "nil";
        case ValueKind::Bool:
            return _bool ? "true" : "false";
        case ValueKind::Int:
            return std::to_string(_int);
        case ValueKind::Float:
        {
            std::ostringstream ss;
            ss << _float;
            return ss.str();
        }
        case ValueKind::Char:
        {
            std::string s;
            char32_t c = _char;
            if (c < 0x80)
            {
                s += static_cast<char>(c);
            }
            else
            {
                s = "?";
            } // simplified for MVP
            return s;
        }
        case ValueKind::String:
        {
            auto text = payload_as<std::string>();
            return text ? *text : "";
        }
        case ValueKind::Path:
        {
            auto text = payload_as<std::string>();
            return text ? *text : "";
        }
        case ValueKind::List:
        {
            auto list = payload_as<std::vector<Value>>();
            if (!list)
            {
                return "()";
            }
            std::string r = "(";
            for (std::size_t i = 0; i < list->size(); ++i)
            {
                if (i)
                {
                    r += ", ";
                }
                r += (*list)[i].to_display();
            }
            return r + ")";
        }
        case ValueKind::NamedTuple:
        {
            auto tuple = payload_as<std::map<std::string, Value>>();
            if (!tuple)
            {
                return "()";
            }
            std::string r = "(";
            bool first = true;
            for (auto const& [k, v] : *tuple)
            {
                if (!first)
                {
                    r += ", ";
                }
                r += k + " " + v.to_display();
                first = false;
            }
            return r + ")";
        }
        case ValueKind::Dict:
        {
            auto dict = payload_as<std::vector<std::pair<Value, Value>>>();
            if (!dict)
            {
                return "[]";
            }
            std::string r = "[";
            for (std::size_t i = 0; i < dict->size(); ++i)
            {
                if (i)
                {
                    r += ", ";
                }
                r += (*dict)[i].first.to_display() + " " + (*dict)[i].second.to_display();
            }
            return r + "]";
        }
        case ValueKind::Range:
        {
            auto range = payload_as<RangeVal>();
            if (!range)
            {
                return "<range>";
            }
            std::string r = range->start ? std::to_string(*range->start) : "";
            r += range->inclusive ? "..." : "..";
            r += range->end ? std::to_string(*range->end) : "";
            return r;
        }
        case ValueKind::Closure:
        {
            auto closure = payload_as<ClosureVal>();
            return "<func" + (closure && !closure->name.empty() ? " " + closure->name : "") + ">";
        }
        case ValueKind::StructType:
        {
            auto struct_type = payload_as<StructTypeVal>();
            return "<struct " + (struct_type ? struct_type->name : "?") + ">";
        }
        case ValueKind::StructInstance:
        {
            auto struct_inst = payload_as<StructInstanceVal>();
            if (!struct_inst || !struct_inst->fields)
            {
                return "<instance>";
            }
            std::string r = struct_inst->type_name + "(";
            bool first = true;
            for (auto const& [k, v] : *struct_inst->fields)
            {
                if (!first)
                {
                    r += ", ";
                }
                r += k + " " + v.to_display();
                first = false;
            }
            return r + ")";
        }
        case ValueKind::Enum:
        {
            auto enum_val = payload_as<EnumVal>();
            if (!enum_val)
            {
                return "<enum>";
            }
            if (!enum_val->fields || enum_val->fields->empty())
            {
                return enum_val->case_name;
            }
            std::string r = enum_val->case_name + "(";
            bool first = true;
            for (auto const& [k, v] : *enum_val->fields)
            {
                if (!first)
                {
                    r += ", ";
                }
                r += "." + k + " " + v.to_display();
                first = false;
            }
            return r + ")";
        }
        case ValueKind::Error:
        {
            auto error = payload_as<ErrorVal>();
            return "<error " + (error ? error->type_name : "?") + ": " +
                   (error && error->inner ? error->inner->to_display() : "?") + ">";
        }
        case ValueKind::Ast:
            return "<ast>";
        case ValueKind::Some:
        {
            auto some = payload_as<SomeVal>();
            return some && some->inner ? some->inner->to_display() : "nil";
        }
        case ValueKind::Ref:
        {
            auto ref = payload_as<RefVal>();
            auto cell = ref ? ref->get() : nullptr;
            return cell ? cell->to_display() : "nil";
        }
        case ValueKind::Async:
        {
            auto async = payload_as<AsyncVal>();
            return "<async " + (async && async->value ? async->value->to_display() : "?") + ">";
        }
    }
    return "<unknown>";
}

std::string Value::to_debug() const
{
    return type_name() + "(" + to_display() + ")";
}

// ── Equality ──────────────────────────────────────────────────────────────────
bool Value::operator==(Value const& o) const noexcept
{
    if (_kind != o._kind)
    {
        // Int/Float cross-comparison
        if (_kind == ValueKind::Int && o._kind == ValueKind::Float)
        {
            return static_cast<double>(_int) == o._float;
        }
        if (_kind == ValueKind::Float && o._kind == ValueKind::Int)
        {
            return _float == static_cast<double>(o._int);
        }
        return false;
    }
    switch (_kind)
    {
        case ValueKind::Nil:
            return true;
        case ValueKind::Bool:
            return _bool == o._bool;
        case ValueKind::Int:
            return _int == o._int;
        case ValueKind::Float:
            return _float == o._float;
        case ValueKind::Char:
            return _char == o._char;
        case ValueKind::String:
        case ValueKind::Path:
        {
            auto lhs = payload_as<std::string>();
            auto rhs = o.payload_as<std::string>();
            return (lhs && rhs) ? *lhs == *rhs : lhs == rhs;
        }
        case ValueKind::List:
        {
            auto lhs = payload_as<std::vector<Value>>();
            auto rhs = o.payload_as<std::vector<Value>>();
            return (lhs && rhs) ? *lhs == *rhs : lhs == rhs;
        }
        case ValueKind::NamedTuple:
        {
            auto lhs = payload_as<std::map<std::string, Value>>();
            auto rhs = o.payload_as<std::map<std::string, Value>>();
            return (lhs && rhs) ? *lhs == *rhs : lhs == rhs;
        }
        case ValueKind::Enum:
        {
            auto lhs = payload_as<EnumVal>();
            auto rhs = o.payload_as<EnumVal>();
            return lhs && rhs && lhs->enum_name == rhs->enum_name &&
                   lhs->case_name == rhs->case_name &&
                   ((lhs->fields && rhs->fields) ? *lhs->fields == *rhs->fields
                                                 : lhs->fields == rhs->fields);
        }
        case ValueKind::Async:
        {
            auto lhs = payload_as<AsyncVal>();
            auto rhs = o.payload_as<AsyncVal>();
            return (lhs && rhs && lhs->value && rhs->value) ? *lhs->value == *rhs->value
                                                            : lhs == rhs;
        }
        default:
            return false;
    }
}

std::partial_ordering Value::operator<=>(Value const& o) const noexcept
{
    if (_kind == ValueKind::Int && o._kind == ValueKind::Int)
    {
        return _int <=> o._int;
    }
    if ((_kind == ValueKind::Int || _kind == ValueKind::Float) &&
        (o._kind == ValueKind::Int || o._kind == ValueKind::Float))
    {
        double lf = _kind == ValueKind::Float ? _float : static_cast<double>(_int);
        double rf = o._kind == ValueKind::Float ? o._float : static_cast<double>(o._int);
        return lf <=> rf;
    }
    if (_kind == ValueKind::String && o._kind == ValueKind::String)
    {
        auto lhs = payload_as<std::string>();
        auto rhs = o.payload_as<std::string>();
        if (lhs && rhs)
        {
            return *lhs <=> *rhs;
        }
    }
    return std::partial_ordering::unordered;
}

} // namespace elysc
