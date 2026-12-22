#pragma once

#include "core/cpu.hpp"
#include "core/fastmath.hpp"
#include <cmath>

namespace functional_fx_suite::core::halftone
{
    // |v| folded back and forth into 0..1
    [[nodiscard]] FFX_INLINE float bounce(double v)
    {
        // twice the distance of half of it to the nearest whole number
        const double half = v * 0.5;
        const auto r = static_cast<float>(half - std::floor(half + 0.5)) * 2.0f;
        return r < 0.0f ? -r : r;
    }

    // out[i] = distance to the nearest dot centre at grid point (gx + i * step, gy), the grid rotated by (cos_t, sin_t):
    // 0 at a centre
    FFX_INLINE void dot_row(double gx, double step, double gy, double cos_t, double sin_t, float* out, int n)
    {
        constexpr float HALF_SQRT2 = 0.707f;
        for (int i = 0; i < n; ++i)
        {
            const double x = gx + (i * step);
            out[i] = fastmath::hypot(bounce((cos_t * x) - (sin_t * gy)), bounce((sin_t * x) + (cos_t * gy))) *
                     HALF_SQRT2;
        }
    }
} // namespace functional_fx_suite::core::halftone
