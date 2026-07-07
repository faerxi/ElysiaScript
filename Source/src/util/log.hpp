#pragma once

#include <array>

#pragma region Comptime String

template<std::size_t N, typename CharT = char>
struct comptime_string;

template<std::size_t N, typename CharT>
struct comptime_string
{
    static_assert(N >= 1, "Expected null terminator.");

    consteval explicit comptime_string(CharT (&arr)[N]) noexcept
    {
        std::ranges::copy_n(arr, N, buffer);
    }

    [[nodiscard]]
    consteval CharT operator [](std::size_t i) const noexcept
    {
        return buffer[i];
    }

    [[nodiscard]]
    consteval CharT const* data() const noexcept
    {
        return buffer.data();
    }

    [[nodiscard]]
    static consteval std::size_t size() noexcept
    {
        return N - 1;
    }

    [[nodiscard]]
    consteval std::string_view view() const noexcept
    {
        return {data(), size()};
    }

    std::array<CharT, N> buffer;
};

template<std::size_t N, typename CharT>
comptime_string(CharT (&arr)[N]) -> comptime_string<N, CharT>;

template<comptime_string S>
consteval auto operator ""_cs() noexcept
{
    return S;
}

#pragma endregion