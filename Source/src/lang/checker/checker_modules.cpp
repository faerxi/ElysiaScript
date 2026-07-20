#include "checker.hpp"

#include "lang/eval/intrinsic_registry.hpp"
#include "lang/module/module_registry.hpp"

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace elysc
{

namespace
{
std::map<std::string, std::set<std::string>> linked_intrinsics_by_module()
{
    std::map<std::string, std::set<std::string>> modules;
    for (const auto& entry : default_intrinsic_registry().entries())
    {
        if (entry.status == IntrinsicStatus::Linked)
        {
            modules[entry.key.module].insert(entry.key.symbol);
        }
    }
    return modules;
}

void register_standard_module_metadata(ModuleRegistry& registry, const TypeEnv& global,
                                       std::string path, const std::set<std::string>& exports)
{
    std::set<std::string> export_names;
    std::unordered_map<std::string, TypeInfo> export_types;
    for (const auto& name : exports)
    {
        if (auto ty = global.lookup(name))
        {
            export_names.insert(name);
            export_types.emplace(name, *ty);
        }
    }
    registry.register_module_exports(std::move(path), std::move(export_names),
                                     std::move(export_types));
}

TypeInfo query_function_type(std::string_view name)
{
    auto tv = [](std::string type_name) { return TypeInfo::typevar(std::move(type_name)); };
    auto pack_of = [&](std::string type_name) { return TypeInfo::pack(tv(std::move(type_name))); };
    auto fn = [](std::vector<TypeInfo> params, TypeInfo ret)
    { return TypeInfo::func(std::move(params), std::move(ret)); };

    if (name == "filter") return fn({pack_of("T"), fn({tv("T")}, TypeInfo::bool_())}, pack_of("T"));
    if (name == "map") return fn({pack_of("T"), fn({tv("T")}, tv("U"))}, pack_of("U"));
    if (name == "flatMap") return fn({pack_of("T"), fn({tv("T")}, TypeInfo::unknown())}, TypeInfo::unknown());
    if (name == "reduce") return fn({pack_of("T"), tv("U"), fn({tv("U"), tv("T")}, tv("U"))}, tv("U"));
    if (name == "sort") return fn({TypeInfo::unknown(), TypeInfo::unknown()}, TypeInfo::unknown());
    if (name == "sortBy") return fn({pack_of("T"), fn({tv("T")}, tv("K"))}, pack_of("T"));
    if (name == "groupBy") return fn({pack_of("T"), fn({tv("T")}, tv("K"))}, TypeInfo::unknown());
    if (name == "zip") return fn({pack_of("T"), pack_of("U")}, TypeInfo::unknown());
    if (name == "take") return fn({pack_of("T"), TypeInfo::int_()}, pack_of("T"));
    if (name == "drop") return fn({pack_of("T"), TypeInfo::int_()}, pack_of("T"));
    if (name == "collect") return fn({pack_of("T")}, pack_of("T"));
    if (name == "count") return fn({TypeInfo::unknown()}, TypeInfo::int_());
    if (name == "first") return fn({pack_of("T")}, TypeInfo::optional(tv("T")));
    if (name == "last") return fn({pack_of("T")}, TypeInfo::optional(tv("T")));
    if (name == "forEach") return fn({pack_of("T"), fn({tv("T")}, TypeInfo::unknown())}, TypeInfo::nil());
    return TypeInfo::unknown();
}

void register_query_module_metadata(ModuleRegistry& registry, std::set<std::string> exports)
{
    std::unordered_map<std::string, TypeInfo> export_types;
    for (const auto& name : exports)
    {
        export_types.emplace(name, query_function_type(name));
    }
    registry.register_module_exports("Collections.Query", std::move(exports),
                                     std::move(export_types));
}

void register_standard_module_metadata(ModuleRegistry& registry, const TypeEnv& global)
{
    for (auto& [module, exports] : linked_intrinsics_by_module())
    {
        if (module == "Collections.Query")
        {
            register_query_module_metadata(registry, std::move(exports));
        }
        else
        {
            register_standard_module_metadata(registry, global, module, exports);
        }
    }
}
} // namespace

void TypeChecker::set_module_registry(ModuleRegistry* reg)
{
    _module_reg = reg;
    if (_module_reg)
    {
        register_standard_module_metadata(*_module_reg, *_global);
    }
}

} // namespace elysc
