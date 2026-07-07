#include "value.hpp"

#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <sstream>

namespace elysc
{

// ── Constructors / destructor ─────────────────────────────────────────────────
Value::Value() noexcept = default;
Value::~Value() = default;
Value::Value(const Value&) = default;
Value::Value(Value&& other) noexcept
    : _kind(other._kind), _bool(false), _str(std::move(other._str)),
      _range(std::move(other._range)), _closure(std::move(other._closure)),
      _struct_type(std::move(other._struct_type)), _struct_inst(std::move(other._struct_inst)),
    _enum(std::move(other._enum)), _error(std::move(other._error)), _list(std::move(other._list)),
      _tuple(std::move(other._tuple)), _dict(std::move(other._dict)),
      _ast_node(std::move(other._ast_node)), _some(std::move(other._some)),
      _ref(std::move(other._ref)), _async(std::move(other._async))
{
    switch (_kind)
    {
        case ValueKind::Bool:
            _bool = other._bool;
            break;
        case ValueKind::Int:
            _int = other._int;
            break;
        case ValueKind::Float:
            _float = other._float;
            break;
        case ValueKind::Char:
            _char = other._char;
            break;
        default:
            break;
    }
    other._kind = ValueKind::Nil;
    other._bool = false;
}
Value& Value::operator=(const Value&) = default;
Value& Value::operator=(Value&& other) noexcept
{
    if (this == &other)
    {
        return *this;
    }
    _kind = other._kind;
    _bool = false;
    switch (_kind)
    {
        case ValueKind::Bool:
            _bool = other._bool;
            break;
        case ValueKind::Int:
            _int = other._int;
            break;
        case ValueKind::Float:
            _float = other._float;
            break;
        case ValueKind::Char:
            _char = other._char;
            break;
        default:
            break;
    }
    _str = std::move(other._str);
    _range = std::move(other._range);
    _closure = std::move(other._closure);
    _struct_type = std::move(other._struct_type);
    _struct_inst = std::move(other._struct_inst);
    _enum = std::move(other._enum);
    _error = std::move(other._error);
    _list = std::move(other._list);
    _tuple = std::move(other._tuple);
    _dict = std::move(other._dict);
    _ast_node = std::move(other._ast_node);
    _some = std::move(other._some);
    _ref = std::move(other._ref);
    _async = std::move(other._async);
    other._kind = ValueKind::Nil;
    other._bool = false;
    return *this;
}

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
            out._str = _str ? std::make_shared<std::string>(*_str) : nullptr;
            break;
        case ValueKind::List:
            out._list = std::make_shared<std::vector<Value>>();
            if (_list)
            {
                out._list->reserve(_list->size());
                for (const auto& value : *_list) out._list->push_back(value.deep_clone());
            }
            break;
        case ValueKind::NamedTuple:
            out._tuple = std::make_shared<std::map<std::string, Value>>();
            if (_tuple)
            {
                for (const auto& [name, value] : *_tuple) (*out._tuple)[name] = value.deep_clone();
            }
            break;
        case ValueKind::Dict:
            out._dict = std::make_shared<std::vector<std::pair<Value, Value>>>();
            if (_dict)
            {
                out._dict->reserve(_dict->size());
                for (const auto& [key, value] : *_dict)
                    out._dict->push_back({key.deep_clone(), value.deep_clone()});
            }
            break;
        case ValueKind::Range:
            out._range = _range ? std::make_shared<RangeVal>(*_range) : nullptr;
            break;
        case ValueKind::Closure:
            out._closure = _closure;
            break;
        case ValueKind::StructType:
            out._struct_type = _struct_type;
            break;
        case ValueKind::StructInstance:
            if (_struct_inst)
            {
                StructInstanceVal inst;
                inst.type_name = _struct_inst->type_name;
                inst.fields = std::make_shared<std::map<std::string, Value>>();
                if (_struct_inst->fields)
                {
                    for (const auto& [name, value] : *_struct_inst->fields)
                        (*inst.fields)[name] = value.deep_clone();
                }
                out._struct_inst = std::make_shared<StructInstanceVal>(std::move(inst));
            }
            break;
        case ValueKind::Enum:
            if (_enum)
            {
                EnumVal ev;
                ev.enum_name = _enum->enum_name;
                ev.case_name = _enum->case_name;
                ev.fields = std::make_shared<std::map<std::string, Value>>();
                if (_enum->fields)
                {
                    for (const auto& [name, value] : *_enum->fields)
                        (*ev.fields)[name] = value.deep_clone();
                }
                out._enum = std::make_shared<EnumVal>(std::move(ev));
            }
            break;
        case ValueKind::Error:
            if (_error)
            {
                out._error = std::make_shared<ErrorVal>(
                    ErrorVal{_error->type_name,
                             _error->inner ? std::make_shared<Value>(_error->inner->deep_clone())
                                           : nullptr});
            }
            break;
        case ValueKind::Ast:
            out._ast_node = _ast_node;
            break;
        case ValueKind::Some:
            if (_some)
            {
                SomeVal some;
                some.inner =
                    _some->inner ? std::make_shared<Value>(_some->inner->deep_clone()) : nullptr;
                some.vtable = _some->vtable;
                out._some = std::make_shared<SomeVal>(std::move(some));
            }
            break;
        case ValueKind::Ref:
            out._ref = _ref;
            break;
        case ValueKind::Async:
            out._async = _async;
            break;
    }
    return out;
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
    catch (const std::exception& e)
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
    val._str = std::make_shared<std::string>(std::move(v));
    return val;
}

Value Value::from_path(std::string v)
{
    if ((v == "~" || v.starts_with("~/")) && std::getenv("HOME"))
    {
        std::string expanded = std::getenv("HOME");
        if (v.size() > 1)
        {
            if (!expanded.empty() && expanded.back() == '/')
            {
                expanded.pop_back();
            }
            expanded += v.substr(1);
        }
        v = std::move(expanded);
    }
    Value val;
    val._kind = ValueKind::Path;
    val._str = std::make_shared<std::string>(std::move(v));
    return val;
}

Value Value::from_list(std::vector<Value> elements)
{
    Value val;
    val._kind = ValueKind::List;
    val._list = std::make_shared<std::vector<Value>>(std::move(elements));
    return val;
}

Value Value::from_named_tuple(std::map<std::string, Value> fields)
{
    Value val;
    val._kind = ValueKind::NamedTuple;
    val._tuple = std::make_shared<std::map<std::string, Value>>(std::move(fields));
    return val;
}

Value Value::from_dict(std::vector<std::pair<Value, Value>> entries)
{
    Value val;
    val._kind = ValueKind::Dict;
    val._dict = std::make_shared<std::vector<std::pair<Value, Value>>>(std::move(entries));
    return val;
}

Value Value::from_range(RangeVal rv) noexcept
{
    Value val;
    val._kind = ValueKind::Range;
    val._range = std::make_shared<RangeVal>(rv);
    return val;
}

Value Value::from_closure(ClosureVal cv)
{
    Value val;
    val._kind = ValueKind::Closure;
    val._closure = std::make_shared<ClosureVal>(std::move(cv));
    return val;
}

Value Value::from_struct_type(StructTypeVal sv)
{
    Value val;
    val._kind = ValueKind::StructType;
    val._struct_type = std::make_shared<StructTypeVal>(std::move(sv));
    return val;
}

Value Value::from_struct_instance(StructInstanceVal sv)
{
    Value val;
    val._kind = ValueKind::StructInstance;
    val._struct_inst = std::make_shared<StructInstanceVal>(std::move(sv));
    return val;
}

Value Value::from_enum(EnumVal ev)
{
    Value val;
    val._kind = ValueKind::Enum;
    val._enum = std::make_shared<EnumVal>(std::move(ev));
    return val;
}

Value Value::from_error(std::string type_name, Value inner)
{
    Value val;
    val._kind = ValueKind::Error;
    val._error = std::make_shared<ErrorVal>(
        ErrorVal{std::move(type_name), std::make_shared<Value>(std::move(inner))});
    return val;
}

Value Value::from_ast(std::shared_ptr<ast::Node> node)
{
    Value val;
    val._kind = ValueKind::Ast;
    val._ast_node = std::move(node);
    return val;
}

Value Value::from_some(SomeVal sv)
{
    Value val;
    val._kind = ValueKind::Some;
    val._some = std::make_shared<SomeVal>(std::move(sv));
    return val;
}

Value Value::from_ref(RefVal rv)
{
    Value val;
    val._kind = ValueKind::Ref;
    val._ref = std::make_shared<RefVal>(std::move(rv));
    return val;
}

Value Value::from_async(Value value)
{
    Value val;
    val._kind = ValueKind::Async;
    val._async = std::make_shared<AsyncVal>();
    val._async->state = AsyncState::Ready;
    val._async->value = std::make_shared<Value>(std::move(value));
    return val;
}

Value Value::from_async_throw(Value error)
{
    Value val;
    val._kind = ValueKind::Async;
    val._async = std::make_shared<AsyncVal>();
    val._async->state = AsyncState::Ready;
    val._async->value = std::make_shared<Value>(std::move(error));
    val._async->value_is_throw = true;
    return val;
}

Value Value::from_async_call(Value callable, std::vector<Value> args,
                             std::vector<std::string> arg_names, SourceSpan call_site,
                             std::shared_ptr<Environment> caller_env,
                             std::vector<std::string> ref_sources)
{
    Value val;
    val._kind = ValueKind::Async;
    val._async = std::make_shared<AsyncVal>();
    val._async->callable = std::make_shared<Value>(std::move(callable));
    val._async->args = std::move(args);
    val._async->arg_names = std::move(arg_names);
    val._async->call_site = call_site;
    val._async->caller_env = std::move(caller_env);
    val._async->ref_sources = std::move(ref_sources);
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
            return _str && !_str->empty();
        case ValueKind::List:
            return _list && !_list->empty();
        case ValueKind::NamedTuple:
            return true;
        case ValueKind::Dict:
            return _dict && !_dict->empty();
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
            return _struct_type ? _struct_type->name : "StructType";
        case ValueKind::StructInstance:
            return _struct_inst ? _struct_inst->type_name : "Struct";
        case ValueKind::Enum:
            return _enum ? _enum->enum_name : "Enum";
        case ValueKind::Error:
            return _error ? _error->type_name : "Error";
        case ValueKind::Ast:
            return "ASTNode";
        case ValueKind::Some:
            return _some && _some->vtable ? _some->vtable->trait_name : "Some";
        case ValueKind::Ref:
        {
            auto cell = _ref ? _ref->get() : nullptr;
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
            return _str ? *_str : "";
        case ValueKind::Path:
            return _str ? *_str : "";
        case ValueKind::List:
        {
            if (!_list)
            {
                return "()";
            }
            std::string r = "(";
            for (std::size_t i = 0; i < _list->size(); ++i)
            {
                if (i)
                {
                    r += ", ";
                }
                r += (*_list)[i].to_display();
            }
            return r + ")";
        }
        case ValueKind::NamedTuple:
        {
            if (!_tuple)
            {
                return "()";
            }
            std::string r = "(";
            bool first = true;
            for (const auto& [k, v] : *_tuple)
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
            if (!_dict)
            {
                return "[]";
            }
            std::string r = "[";
            for (std::size_t i = 0; i < _dict->size(); ++i)
            {
                if (i)
                {
                    r += ", ";
                }
                r += (*_dict)[i].first.to_display() + " " + (*_dict)[i].second.to_display();
            }
            return r + "]";
        }
        case ValueKind::Range:
        {
            if (!_range)
            {
                return "<range>";
            }
            std::string r = _range->start ? std::to_string(*_range->start) : "";
            r += _range->inclusive ? "..." : "..";
            r += _range->end ? std::to_string(*_range->end) : "";
            return r;
        }
        case ValueKind::Closure:
            return "<func" + (_closure && !_closure->name.empty() ? " " + _closure->name : "") +
                   ">";
        case ValueKind::StructType:
            return "<struct " + (_struct_type ? _struct_type->name : "?") + ">";
        case ValueKind::StructInstance:
        {
            if (!_struct_inst || !_struct_inst->fields)
            {
                return "<instance>";
            }
            std::string r = _struct_inst->type_name + "(";
            bool first = true;
            for (const auto& [k, v] : *_struct_inst->fields)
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
            if (!_enum)
            {
                return "<enum>";
            }
            if (!_enum->fields || _enum->fields->empty())
            {
                return _enum->case_name;
            }
            std::string r = _enum->case_name + "(";
            bool first = true;
            for (const auto& [k, v] : *_enum->fields)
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
            return "<error " + (_error ? _error->type_name : "?") + ": " +
                   (_error && _error->inner ? _error->inner->to_display() : "?") + ">";
        case ValueKind::Ast:
            return "<ast>";
        case ValueKind::Some:
            return _some && _some->inner ? _some->inner->to_display() : "nil";
        case ValueKind::Ref:
        {
            auto cell = _ref ? _ref->get() : nullptr;
            return cell ? cell->to_display() : "nil";
        }
        case ValueKind::Async:
            return "<async " + (_async && _async->value ? _async->value->to_display() : "?") + ">";
    }
    return "<unknown>";
}

std::string Value::to_debug() const
{
    return type_name() + "(" + to_display() + ")";
}

// ── Equality ──────────────────────────────────────────────────────────────────
bool Value::operator==(const Value& o) const noexcept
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
            return (_str && o._str) ? *_str == *o._str : _str == o._str;
        case ValueKind::List:
            return (_list && o._list) ? *_list == *o._list : _list == o._list;
        case ValueKind::NamedTuple:
            return (_tuple && o._tuple) ? *_tuple == *o._tuple : _tuple == o._tuple;
        case ValueKind::Enum:
            return _enum && o._enum && _enum->enum_name == o._enum->enum_name &&
                   _enum->case_name == o._enum->case_name &&
                   ((_enum->fields && o._enum->fields) ? *_enum->fields == *o._enum->fields
                                                        : _enum->fields == o._enum->fields);
        case ValueKind::Async:
            return (_async && o._async && _async->value && o._async->value)
                       ? *_async->value == *o._async->value
                       : _async == o._async;
        default:
            return false;
    }
}

std::partial_ordering Value::operator<=>(const Value& o) const noexcept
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
        if (_str && o._str)
        {
            return *_str <=> *o._str;
        }
    }
    return std::partial_ordering::unordered;
}

} // namespace elysc
