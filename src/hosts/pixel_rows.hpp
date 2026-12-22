#pragma once

#include "core/cpu.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

// rows of host pixels to and from the core's premultiplied float RGBA
namespace functional_fx_suite::hosts::pixel_rows
{
    // where a host pixel keeps its channels
    struct order
    {
        int r;
        int g;
        int b;
        int a;
    };
    inline constexpr order RGBA{0, 1, 2, 3};
    inline constexpr order ARGB{1, 2, 3, 0};

    // n pixels; `scale` takes the host's white to 1
    template <order O, class Channel>
    FFX_INLINE void read(const Channel* s, float* d, int n, float scale, bool premultiplied)
    {
        if constexpr (std::is_same_v<Channel, float> && O.a == 3)
        {
            if (premultiplied && scale == 1.0f)
            {
                std::memcpy(d, s, static_cast<std::size_t>(n) * 4 * sizeof(float));
                return;
            }
        }
        const float straight = premultiplied ? 0.0f : 1.0f;
        for (std::ptrdiff_t i = 0; i < static_cast<std::ptrdiff_t>(n) * 4; i += 4)
        {
            const float a = static_cast<float>(s[i + O.a]) * scale;
            const float k = scale * (1.0f + (straight * (a - 1.0f)));
            d[i] = static_cast<float>(s[i + O.r]) * k;
            d[i + 1] = static_cast<float>(s[i + O.g]) * k;
            d[i + 2] = static_cast<float>(s[i + O.b]) * k;
            d[i + 3] = a;
        }
    }

    // a value from 0..1 as an integer up to `white`, rounded; float channels keep it as it is
    template <class Channel> FFX_INLINE Channel to_channel(float v, float white)
    {
        if constexpr (std::is_same_v<Channel, float>)
        {
            return v;
        }
        else
        {
            return static_cast<Channel>(static_cast<std::int32_t>((std::clamp(v, 0.0f, 1.0f) * white) + 0.5f));
        }
    }

    // n pixels; `white` is what integer channels hold for 1
    template <order O, class Channel>
    FFX_INLINE void write(const float* s, Channel* d, int n, float white, bool premultiplied)
    {
        if constexpr (std::is_same_v<Channel, float> && O.a == 3)
        {
            if (premultiplied)
            {
                std::memcpy(d, s, static_cast<std::size_t>(n) * 4 * sizeof(float));
                return;
            }
        }
        constexpr bool INTEGER = !std::is_same_v<Channel, float>;
        for (std::ptrdiff_t i = 0; i < static_cast<std::ptrdiff_t>(n) * 4; i += 4)
        {
            // an alpha past 1 can't be stored in an integer, so colors aren't divided by it either
            const float a = INTEGER ? std::clamp(s[i + 3], 0.0f, 1.0f) : s[i + 3];
            const float by = a > 0.0f ? 1.0f / a : 0.0f;
            const float inv = premultiplied ? 1.0f : by;
            d[i + O.r] = to_channel<Channel>(s[i] * inv, white);
            d[i + O.g] = to_channel<Channel>(s[i + 1] * inv, white);
            d[i + O.b] = to_channel<Channel>(s[i + 2] * inv, white);
            d[i + O.a] = to_channel<Channel>(a, white);
        }
    }
} // namespace functional_fx_suite::hosts::pixel_rows
