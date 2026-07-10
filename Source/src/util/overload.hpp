#pragma once

#include <type_traits>
#include <utility>
#include <variant>

namespace elysc {

template <typename... Fs>
struct overloads : Fs... {
    using Fs::operator()...;
};

template <typename... Fs>
overloads(Fs...) -> overloads<Fs...>;

namespace detail {

template <typename R, typename Visitor, typename... Args>
concept variant_visitor_returns = (std::is_invocable_r_v<R, Visitor&, Args> && ...);

}  // namespace detail

template <typename R, typename... Ts, typename... Fs>
    requires detail::variant_visitor_returns<R, overloads<Fs...>, Ts&...>
R variant_visit(std::variant<Ts...>& variant, overloads<Fs...> visitor)
{
    if constexpr (std::is_void_v<R>)
    {
        return std::visit(visitor, variant);
    }
    else
    {
        return std::visit(visitor, variant);
    }
}

template <typename R, typename... Ts, typename... Fs>
    requires detail::variant_visitor_returns<R, overloads<Fs...>, const Ts&...>
R variant_visit(const std::variant<Ts...>& variant, overloads<Fs...> visitor) {
    if constexpr (std::is_void_v<R>) {
        std::visit(visitor, variant);
    } else {
        return std::visit(visitor, variant);
    }
}

template <typename R, typename... Ts, typename... Fs>
    requires detail::variant_visitor_returns<R, overloads<Fs...>, Ts&&...>
R variant_visit(std::variant<Ts...>&& variant, overloads<Fs...> visitor) {
    if constexpr (std::is_void_v<R>) {
        std::visit(visitor, std::move(variant));
    } else {
        return std::visit(visitor, std::move(variant));
    }
}

}  // namespace elysc