#pragma once

#include "core/cpu.hpp"
#include "core/fastmath.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace functional_fx_suite::core::color
{
    using rgb = std::array<float, 3>;

    // luma weights of the monochrome conversions
    [[nodiscard]] FFX_INLINE constexpr float luma(float r, float g, float b)
    {
        return 0.3f * r + 0.59f * g + 0.11f * b;
    }

    // screen that stays additive above 1.0 so super-white values aren't inverted
    [[nodiscard]] FFX_INLINE constexpr float screen(float a, float b)
    {
        return a + b - std::min(a, 1.0f) * std::min(b, 1.0f);
    }

    [[nodiscard]] FFX_INLINE constexpr float lerp(float a, float b, float t)
    {
        return a + (b - a) * t;
    }

    // dissolve: a lerp clamped to the two ends
    [[nodiscard]] FFX_INLINE constexpr float dissolve(float a, float b, float t)
    {
        return t <= 0.0f ? a : t >= 1.0f ? b : lerp(a, b, t);
    }

    // sat_scale and the hue shift pivot on these weights, not on the monochrome ones
    [[nodiscard]] FFX_INLINE constexpr float sat_luma(const rgb& c)
    {
        return 0.3125f * c[0] + 0.5f * c[1] + 0.1875f * c[2];
    }

    // 0 is gray, 1 keeps the color, above 1 saturates
    [[nodiscard]] FFX_INLINE constexpr rgb sat_scale(const rgb& c, float s)
    {
        const float l = sat_luma(c);
        return {lerp(l, c[0], s), lerp(l, c[1], s), lerp(l, c[2], s)};
    }

    // plain screen, but never below either input
    [[nodiscard]] FFX_INLINE constexpr float screen_super(float a, float b)
    {
        return std::max(a + b - a * b, std::max(a, b));
    }

    // overlay of a onto base b, the brighter one once either is super-white
    [[nodiscard]] FFX_INLINE constexpr float overlay_super(float a, float b)
    {
        if (b <= 0.5f)
        {
            return 2.0f * a * b;
        }
        if (a > 1.0f || b > 1.0f)
        {
            return std::max(a, b);
        }
        return 1.0f - 2.0f * (1.0f - a) * (1.0f - b);
    }

    // one channel: x sign(L) max(0, |L| - D) + D
    [[nodiscard]] FFX_INLINE constexpr float scale_lights_offset_darks(float x, float lights, float darks)
    {
        const float m = std::max(0.0f, (lights < 0.0f ? -lights : lights) - darks);
        return x * (lights > 0.0f ? m : lights < 0.0f ? -m : 0.0f) + darks;
    }

    // a power inside 0..1, values outside pass through
    [[nodiscard]] FFX_INLINE float gamma(float v, float power)
    {
        // clamped first so that the selection below stays branch-free
        const float in = std::clamp(v, 0.0f, 1.0f);
        const float r = fastmath::pow(in, power);
        return in != v ? v : r;
    }

    // gamma on the colors of n RGBA pixels, alpha untouched
    FFX_INLINE void gamma_row(float* rgba, int n, float power)
    {
        for (int i = 0; i < n; ++i)
        {
            float* q = rgba + (static_cast<std::ptrdiff_t>(i) * 4);
            const std::array<float, 4> r{gamma(q[0], power), gamma(q[1], power), gamma(q[2], power), q[3]};
            for (int c = 0; c < 4; ++c)
            {
                q[c] = r[c];
            }
        }
    }

    // n RGBA pixels from rows of straight channels: sat_scale()d, times the alpha of `src`, which they keep
    FFX_INLINE void write_row(const float* r, const float* g, const float* b, float saturation, const float* src,
                              float* dst, int n)
    {
        for (int i = 0; i < n; ++i)
        {
            const std::ptrdiff_t at = static_cast<std::ptrdiff_t>(i) * 4;
            const float a = src[at + 3];
            const rgb c = sat_scale({r[i], g[i], b[i]}, saturation);
            dst[at] = c[0] * a;
            dst[at + 1] = c[1] * a;
            dst[at + 2] = c[2] * a;
            dst[at + 3] = a;
        }
    }

    // a sine in turns mapped to 0..1
    [[nodiscard]] inline double nsin(double x)
    {
        return 0.5 + 0.5 * std::sin(2.0 * std::numbers::pi * x);
    }

    // hue in turns; linear in saturation, so values outside 0..1 extrapolate
    [[nodiscard]] FFX_INLINE rgb hsv_to_rgb(double hue, float saturation, float value)
    {
        const float h6 = static_cast<float>(hue - std::floor(hue)) * 6.0f;
        // the distance of the hue from a channel's primary (red 0, green 2, blue 4), in sextants
        const auto channel = [&](float primary) {
            const float d = std::abs(h6 - primary);
            const float pure = std::clamp(2.0f - std::min(d, 6.0f - d), 0.0f, 1.0f);
            return value * (1.0f - (saturation * (1.0f - pure)));
        };
        return {channel(0.0f), channel(2.0f), channel(4.0f)};
    }

    // HSV hue rotation by `turns`, rescaled to keep the positive sat_luma
    [[nodiscard]] rgb hue_shift_preserve_luma(const rgb& c, float turns);
} // namespace functional_fx_suite::core::color
