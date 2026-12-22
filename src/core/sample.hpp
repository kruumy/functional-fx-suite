#pragma once

#include "core/image.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace functional_fx_suite::core::sample
{
    // order matches the "Wrap" popup: No, Tile, Reflect
    enum class wrap : std::uint8_t
    {
        none,
        tile,
        reflect
    };

    using pixel = std::array<float, 4>;

    // maps index i into [lo, lo + n); false when it falls outside with wrap::none
    [[nodiscard]] inline bool resolve(int& i, int lo, int n, wrap mode)
    {
        int r = i - lo;
        if (r >= 0 && r < n)
        {
            return true;
        }
        switch (mode)
        {
        case wrap::none:
            return false;
        case wrap::tile:
            r %= n;
            r += r < 0 ? n : 0;
            break;
        case wrap::reflect: {
            const int period = 2 * n;
            r %= period;
            r += r < 0 ? period : 0;
            r = r >= n ? period - 1 - r : r;
            break;
        }
        }
        i = lo + r;
        return true;
    }

    // the pixel holding finite (x, y), or null outside; bounds checked in double so far points can't overflow the cast
    [[nodiscard]] inline float* nearest(const image& img, double x, double y)
    {
        const double fx = std::floor(x);
        const double fy = std::floor(y);
        const rect& b = img.bounds;
        return fx >= b.x0 && fx < b.x1 && fy >= b.y0 && fy < b.y1 ? img.at(static_cast<int>(fx), static_cast<int>(fy))
                                                                  : nullptr;
    }

    // bilinear() for positions near or past an edge, and images of any channel count
    [[nodiscard]] inline pixel bilinear_any(const image& img, double x, double y, wrap mode)
    {
        pixel out{};
        const int w = img.bounds.width();
        const int h = img.bounds.height();
        if (w <= 0 || h <= 0)
        {
            return out;
        }
        // keeps the float -> int conversion defined for wild coordinates
        constexpr double LIMIT = 1e8;
        const double fx = std::clamp(x - 0.5, -LIMIT, LIMIT);
        const double fy = std::clamp(y - 0.5, -LIMIT, LIMIT);
        const double flx = std::floor(fx);
        const double fly = std::floor(fy);
        const auto tx = static_cast<float>(fx - flx);
        const auto ty = static_cast<float>(fy - fly);

        std::array<int, 2> xs{static_cast<int>(flx), static_cast<int>(flx) + 1};
        std::array<int, 2> ys{static_cast<int>(fly), static_cast<int>(fly) + 1};
        const std::array<bool, 2> x_ok{resolve(xs[0], img.bounds.x0, w, mode), resolve(xs[1], img.bounds.x0, w, mode)};
        const std::array<bool, 2> y_ok{resolve(ys[0], img.bounds.y0, h, mode), resolve(ys[1], img.bounds.y0, h, mode)};
        const std::array<float, 2> wx{1.0f - tx, tx};
        const std::array<float, 2> wy{1.0f - ty, ty};

        const int channels = std::min(img.channels, 4);
        for (int j = 0; j < 2; ++j)
        {
            if (!y_ok[j])
            {
                continue;
            }
            const float* row = img.row(ys[j]);
            for (int i = 0; i < 2; ++i)
            {
                if (!x_ok[i])
                {
                    continue;
                }
                const float weight = wx[i] * wy[j];
                const float* p = row + static_cast<std::ptrdiff_t>(xs[i]) * img.channels;
                for (int c = 0; c < channels; ++c)
                {
                    out[c] += weight * p[c];
                }
            }
        }
        return out;
    }

    // four 4-channel texels around p mixed by (tx, ty); the caller has checked that all of them exist
    [[nodiscard]] FFX_INLINE simd::f4 mix_texels(const float* p, std::ptrdiff_t stride, float tx, float ty)
    {
        const simd::f4 a = simd::load4(p);
        const simd::f4 b = simd::load4(p + 4);
        const simd::f4 c = simd::load4(p + stride);
        const simd::f4 d = simd::load4(p + stride + 4);
        const simd::f4 top = a + ((b - a) * tx);
        const simd::f4 bottom = c + ((d - c) * tx);
        return top + ((bottom - top) * ty);
    }

    // bilinear() of a 4-channel image as a vector
    [[nodiscard]] FFX_INLINE simd::f4 bilinear4(const image& img, double x, double y, wrap mode)
    {
        const double fx = x - 0.5 - img.bounds.x0;
        const double fy = y - 0.5 - img.bounds.y0;
        if (fx >= 0.0 && fx < img.bounds.width() - 1 && fy >= 0.0 && fy < img.bounds.height() - 1)
        {
            const int ix = static_cast<int>(fx);
            const int iy = static_cast<int>(fy);
            return mix_texels(img.data + (iy * img.stride) + (static_cast<std::ptrdiff_t>(ix) * 4), img.stride,
                              static_cast<float>(fx - ix), static_cast<float>(fy - iy));
        }
        const pixel p = bilinear_any(img, x, y, mode);
        return simd::load4(p.data());
    }

    // bilinear sample at continuous pixel position (pixel i spans [i, i + 1))
    [[nodiscard]] FFX_INLINE pixel bilinear(const image& img, double x, double y, wrap mode)
    {
        if (img.channels != 4)
        {
            return bilinear_any(img, x, y, mode);
        }
        pixel out;
        simd::store4(out.data(), bilinear4(img, x, y, mode));
        return out;
    }

    // the sum of `n` taps of a 4-channel image times w[i], the first at (x, y) and each (dx, dy) on from the last
    [[nodiscard]] FFX_INLINE simd::f4 line_sum(const image& img, double x, double y, double dx, double dy, int n,
                                               const float* w, wrap mode)
    {
        const double fx = x - 0.5 - img.bounds.x0;
        const double fy = y - 0.5 - img.bounds.y0;
        const double ex = fx + (dx * (n - 1));
        const double ey = fy + (dy * (n - 1));
        // the ends being inside puts every tap between them inside; the margin covers rounding on the way
        constexpr double MARGIN = 1.0 / 64.0;
        const double max_x = img.bounds.width() - 1 - MARGIN;
        const double max_y = img.bounds.height() - 1 - MARGIN;
        simd::f4 sum{};
        if (std::min(fx, ex) >= MARGIN && std::max(fx, ex) < max_x && std::min(fy, ey) >= MARGIN &&
            std::max(fy, ey) < max_y)
        {
            // positions as 32.32 fixed point: one integer addition per tap gives the texel and the fraction
            constexpr double ONE = 4294967296.0;
            auto px = static_cast<std::int64_t>(fx * ONE);
            auto py = static_cast<std::int64_t>(fy * ONE);
            const auto sx = static_cast<std::int64_t>(dx * ONE);
            const auto sy = static_cast<std::int64_t>(dy * ONE);
            constexpr float FRACTION = 1.0f / 2147483648.0f;
            const auto fraction = [](std::int64_t v) {
                return static_cast<float>(static_cast<std::int32_t>((v & 0xffffffff) >> 1)) * FRACTION;
            };
            for (int i = 0; i < n; ++i, px += sx, py += sy)
            {
                const float* p = img.data + ((py >> 32) * img.stride) + ((px >> 32) * 4);
                sum += mix_texels(p, img.stride, fraction(px), fraction(py)) * w[i];
            }
            return sum;
        }
        for (int i = 0; i < n; ++i)
        {
            sum += bilinear4(img, x + (dx * i), y + (dy * i), mode) * w[i];
        }
        return sum;
    }
} // namespace functional_fx_suite::core::sample
