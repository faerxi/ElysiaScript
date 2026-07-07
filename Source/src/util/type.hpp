#pragma once

#include <meta>
#include <utility>

template<typename Qualified, typename Target>
constexpr auto mirror_cv_like(Qualified&& qualified, Target&& target)
{
    struct modifier_info
    {
        unsigned ptr_ct{};
        enum { none, lvalue_ref, rvalue_ref } ref{none};
    };
    auto strip_ptr_and_ref = [](std::meta::info t) consteval -> std::tuple<std::meta::info, modifier_info>
    {
        modifier_info modifier;
        if (is_reference_type(t))
        {
            modifier.ref =
                is_lvalue_reference_type(t) ? modifier_info::lvalue_ref :
                is_rvalue_reference_type(t) ? modifier_info::rvalue_ref : modifier_info::none;
            t = remove_reference(t);
        }
        while (is_pointer_type(t))
        {
            ++modifier.ptr_ct;
            t = remove_pointer(t);
        }
        return {t, modifier};
    };

    auto recover_ptr_and_ref = [](std::meta::info t, modifier_info modifier)
    {
        while (modifier.ptr_ct--)
        {
            t = add_pointer(t);
        }
        switch (modifier.ref)
        {
            case modifier_info::none: return t;
            case modifier_info::lvalue_ref: return add_lvalue_reference(t);
            case modifier_info::rvalue_ref: return add_rvalue_reference(t);
            default: std::unreachable();
        }
    };

    constexpr auto [raw_qualified, _] = strip_ptr_and_ref(^^Qualified);
    constexpr auto [raw_target, target_modifier] = strip_ptr_and_ref(^^Target);
    constexpr auto new_target = recover_ptr_and_ref(is_const_type(raw_qualified) ? add_const(raw_target) : raw_target, target_modifier);
    return const_cast<[:new_target:]&&>(target);
}
