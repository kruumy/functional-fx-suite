#pragma once

#include "core/cpu.hpp"
#include <bit>
#include <cmath>
#include <cstdint>

// float math without branches or library calls, so loops over it vectorize. Accurate to a few units in the last place
// of the result (absolute error around 1e-7 for results up to 1), which is far below one step of 16-bit color.
namespace functional_fx_suite::core::fastmath
{
    // x > 0; zero and denormals give about -127
    [[nodiscard]] FFX_INLINE float log2(float x)
    {
        // x = 2^e * m with m in [sqrt(1/2), sqrt(2))
        constexpr std::int32_t SQRT_HALF = 0x3f3504f3;
        // unsigned, as a stray negative x would overflow
        const auto bits = static_cast<std::int32_t>(std::bit_cast<std::uint32_t>(x) - std::uint32_t{SQRT_HALF});
        const auto e = static_cast<float>(bits >> 23);
        const float m = std::bit_cast<float>((bits & 0x007fffff) + SQRT_HALF) - 1.0f;
        float p = -0.112971462f;
        p = p * m + 0.18782492f;
        p = p * m - 0.190613195f;
        p = p * m + 0.20429635f;
        p = p * m - 0.239636555f;
        p = p * m + 0.288585246f;
        p = p * m - 0.360696435f;
        p = p * m + 0.480897903f;
        p = p * m - 0.721347332f;
        p = p * m + 1.44269502f;
        return e + (p * m);
    }

    // clamped to the finite, normal results
    [[nodiscard]] FFX_INLINE float exp2(float x)
    {
        x = x < -126.0f ? -126.0f : x;
        x = x > 127.0f ? 127.0f : x;
        const float n = std::floor(x + 0.5f);
        const float f = x - n;
        float p = 0.000154697249f;
        p = p * f + 0.00133908668f;
        p = p * f + 0.00961803086f;
        p = p * f + 0.0555035695f;
        p = p * f + 0.240226507f;
        p = p * f + 0.693147182f;
        p = p * f + 1.0f;
        return p * std::bit_cast<float>((static_cast<std::int32_t>(n) + 127) << 23);
    }

    [[nodiscard]] FFX_INLINE float exp(float x)
    {
        return exp2(x * 1.44269504f);
    }

    // x >= 0; 0 to any power is 0
    [[nodiscard]] FFX_INLINE float pow(float x, float power)
    {
        const float r = exp2(power * log2(x));
        return x > 0.0f ? r : 0.0f;
    }

    // sin(2 pi r) for r in [-0.5, 0.5], a fraction of a turn
    [[nodiscard]] FFX_INLINE float sin_reduced(float r)
    {
        const float half = r < 0.0f ? -0.5f : 0.5f;
        const float a = r < 0.0f ? -r : r;
        const float t = a > 0.25f ? half - r : r;
        const float q = t * t;
        float p = -14.3943043f;
        p = p * q + 42.0098305f;
        p = p * q - 76.7042847f;
        p = p * q + 81.6052246f;
        p = p * q - 41.3417015f;
        p = p * q + 6.28318548f;
        return p * t;
    }

    // the sine and cosine of an angle in turns; reduced in the argument's own type, so doubles keep large phases exact
    template <class T> [[nodiscard]] FFX_INLINE float sin_turns(T turns)
    {
        return sin_reduced(static_cast<float>(turns - std::floor(turns + T(0.5))));
    }
    template <class T> [[nodiscard]] FFX_INLINE float cos_turns(T turns)
    {
        const T t = turns + T(0.25);
        return sin_reduced(static_cast<float>(t - std::floor(t + T(0.5))));
    }

    // atan2 in turns, [-0.5, 0.5]; (0, 0) gives 0
    [[nodiscard]] FFX_INLINE float atan2_turns(float y, float x)
    {
        const float ax = x < 0.0f ? -x : x;
        const float ay = y < 0.0f ? -y : y;
        const float hi = ax > ay ? ax : ay;
        const float lo = ax > ay ? ay : ax;
        const float t = hi > 0.0f ? lo / hi : 0.0f;
        const float q = t * t;
        float p = 0.00290347007f;
        p = p * q - 0.0162826814f;
        p = p * q + 0.0430388413f;
        p = p * q - 0.0753363222f;
        p = p * q + 0.106546573f;
        p = p * q - 0.142071292f;
        p = p * q + 0.199930534f;
        p = p * q - 0.333330929f;
        p = p * q + 1.0f;
        constexpr float PER_RADIAN = 0.159154943f;
        float a = p * t * PER_RADIAN;
        a = ay > ax ? 0.25f - a : a;
        a = x < 0.0f ? 0.5f - a : a;
        return y < 0.0f ? -a : a;
    }

    [[nodiscard]] FFX_INLINE float hypot(float x, float y)
    {
        return std::sqrt((x * x) + (y * y));
    }
} // namespace functional_fx_suite::core::fastmath
