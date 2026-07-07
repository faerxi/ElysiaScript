#pragma once

#include <cstdint>
#include <meta>
#include <ranges>

namespace elysc
{

    struct annotation
    {
        friend bool operator ==(annotation const& lhs, annotation const& rhs) noexcept = default;

        struct list_rule
        {
            enum mode
            {
                leading_only,
                trailing_only,
                split,
            };
            std::uint16_t max_elements = std::numeric_limits<std::uint16_t>::max();
        };

        /// Whether to hide the annotated field/enumerator.
        bool hidden = false;
        /// Whether to expose the annotated (protected/private) field.
        bool expose = false;
        /// Whether this is a enumerator section marker.
        bool section = false;
    };

    inline constexpr annotation debug{};
    inline constexpr annotation hidden{.hidden = true};
    inline constexpr annotation expose{.expose = true};
    inline constexpr annotation section{.hidden = true, .expose = true};

    consteval bool has_annotation(std::meta::info meta, annotation annot)
    {
        for (auto const& a : annotations_of_with_type(meta, ^^annotation))
        {
            if (extract<annotation>(a) == annot)
            {
                return true;
            }
        }
        return false;
    }

    consteval auto sections_of(std::meta::info enum_meta)
    {
        return enumerators_of(enum_meta)
            | std::views::filter([](std::meta::info e)
            {
                return extract<annotation>(e).section;
            });
    }

    template<typename E>
        requires std::is_enum_v<E>
    consteval std::string_view section_name(E enumerator)
    {
        if constexpr (sections_of(^^E).empty())
        {
            return "<none>";
        }
        auto const lt = [](E lhs, E rhs) consteval
        {
            return std::to_underlying(lhs) < std::to_underlying(rhs);
        };
        template for (constexpr auto [prev, next] : std::define_static_array(sections_of(^^E)) | std::views::adjacent<2>)
        {
            if (lt(extract<E>(prev), enumerator) && lt(extract<E>(next), enumerator))
            {
                return identifier_of(prev);
            }
        }
        return sections_of(enumerator).back();
    }



}