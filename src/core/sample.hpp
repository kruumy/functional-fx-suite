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
            r += r < 0 ? n : -n;
            if (r < 0 || r >= n)
            {
                r %= n;
                r += r < 0 ? n : 0;
            }
            break;
        case wrap::reflect:
            r = r < 0 ? -1 - r : (2 * n) - 1 - r;
            if (r < 0 || r >= n)
            {
                const int period = 2 * n;
                r %= period;
                r += r < 0 ? period : 0;
                r = r >= n ? period - 1 - r : r;
            }
            break;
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

    // bilinear_any() of a 4-channel image for a position counted from the corner of its bounds
    [[nodiscard]] FFX_INLINE simd::f4 near_edge4(const image& img, float x, float y, wrap mode)
    {
        const int w = img.bounds.width();
        const int h = img.bounds.height();
        if (w <= 0 || h <= 0)
        {
            return simd::f4{};
        }
        // keeps the float -> int conversion defined for wild coordinates
        constexpr float LIMIT = 1e8f;
        const float fx = std::clamp(x - 0.5f, -LIMIT, LIMIT);
        const float fy = std::clamp(y - 0.5f, -LIMIT, LIMIT);
        const float flx = std::floor(fx);
        const float fly = std::floor(fy);
        const float tx = fx - flx;
        const float ty = fy - fly;
        std::array<int, 2> xs{static_cast<int>(flx), static_cast<int>(flx) + 1};
        std::array<int, 2> ys{static_cast<int>(fly), static_cast<int>(fly) + 1};
        // a texel outside stands for nothing: any one inside with no weight
        const auto weigh = [mode](int& i, int n, float weight) {
            const bool known = resolve(i, 0, n, mode);
            i = known ? i : 0;
            return known ? weight : 0.0f;
        };
        const float left = weigh(xs[0], w, 1.0f - tx);
        const float right = weigh(xs[1], w, tx);
        const float top = weigh(ys[0], h, 1.0f - ty);
        const float bottom = weigh(ys[1], h, ty);
        const float* a = img.data + (ys[0] * img.stride);
        const float* b = img.data + (ys[1] * img.stride);
        const std::ptrdiff_t x0 = static_cast<std::ptrdiff_t>(xs[0]) * 4;
        const std::ptrdiff_t x1 = static_cast<std::ptrdiff_t>(xs[1]) * 4;
        return (((simd::load4(a + x0) * left) + (simd::load4(a + x1) * right)) * top) +
               (((simd::load4(b + x0) * left) + (simd::load4(b + x1) * right)) * bottom);
    }

    // the 2 x 2 texels at p mixed down their columns by ty: the left result, then the right one. The caller has checked
    // that all four exist
    [[nodiscard]] FFX_INLINE simd::f8 mix_rows(const float* p, std::ptrdiff_t stride, float ty)
    {
        const simd::f8 top = simd::load8(p);
        return top + ((simd::load8(p + stride) - top) * ty);
    }

    // four 4-channel texels around p mixed by (tx, ty); the caller has checked that all of them exist
    [[nodiscard]] FFX_INLINE simd::f4 mix_texels(const float* p, std::ptrdiff_t stride, float tx, float ty)
    {
        const simd::f8 r = mix_rows(p, stride, ty);
        const simd::f4 left = simd::low(r);
        return left + ((simd::high(r) - left) * tx);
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

    // bilinear4() with float positions counted from the corner of the image's bounds
    [[nodiscard]] FFX_INLINE simd::f4 local4(const image& img, float x, float y, wrap mode)
    {
        const float fx = x - 0.5f;
        const float fy = y - 0.5f;
        if (fx >= 0.0f && fx < static_cast<float>(img.bounds.width() - 1) && fy >= 0.0f &&
            fy < static_cast<float>(img.bounds.height() - 1))
        {
            const int ix = static_cast<int>(fx);
            const int iy = static_cast<int>(fy);
            return mix_texels(img.data + (iy * img.stride) + (static_cast<std::ptrdiff_t>(ix) * 4), img.stride,
                              fx - static_cast<float>(ix), fy - static_cast<float>(iy));
        }
        return near_edge4(img, x, y, mode);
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

    // out = bilinear() without wrapping at (x + i, y) for n pixels of an image with CH channels: the same mix of four
    // texels all along
    template <int CH> FFX_INLINE void shifted_row(const image& img, double x, double y, float* out, int n)
    {
        const rect& b = img.bounds;
        constexpr double LIMIT = 1e8;
        const double fx = std::clamp(x - 0.5, -LIMIT, LIMIT);
        const double fy = std::clamp(y - 0.5, -LIMIT, LIMIT);
        const int ix = static_cast<int>(std::floor(fx));
        const int iy = static_cast<int>(std::floor(fy));
        const auto tx = static_cast<float>(fx - ix);
        const auto ty = static_cast<float>(fy - iy);
        const auto inside = [&](int row) { return row >= b.y0 && row < b.y1; };
        // pixels with both columns inside; those around them have one or none
        const int begin = inside(iy) || inside(iy + 1) ? std::clamp(b.x0 - ix, 0, n) : n;
        const int end = std::max(std::clamp(b.x1 - 1 - ix, 0, n), begin);
        const auto edge = [&](int from, int to) {
            for (int i = from; i < to; ++i)
            {
                const pixel p = bilinear_any(img, x + i, y, wrap::none);
                std::copy_n(p.data(), CH, out + (static_cast<std::ptrdiff_t>(i) * CH));
            }
        };
        edge(0, begin);
        edge(end, n);
        if (begin == end)
        {
            return;
        }
        // a missing row counts nothing, so the other one can stand in for it
        const float* top = img.at(ix + begin, inside(iy) ? iy : iy + 1);
        const float* bottom = img.at(ix + begin, inside(iy + 1) ? iy + 1 : iy);
        const float wt = inside(iy) ? 1.0f - ty : 0.0f;
        const float wb = inside(iy + 1) ? ty : 0.0f;
        const std::array<float, 4> w{(1.0f - tx) * wt, tx * wt, (1.0f - tx) * wb, tx * wb};
        float* o = out + (static_cast<std::ptrdiff_t>(begin) * CH);
        for (std::ptrdiff_t i = 0; i < static_cast<std::ptrdiff_t>(end - begin) * CH; ++i)
        {
            o[i] = (top[i] * w[0]) + (top[i + CH] * w[1]) + (bottom[i] * w[2]) + (bottom[i + CH] * w[3]);
        }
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
        if (std::min(fx, ex) >= MARGIN && std::max(fx, ex) < max_x && std::min(fy, ey) >= MARGIN &&
            std::max(fy, ey) < max_y)
        {
            constexpr int BATCH = 8;
            // two sums of both texel columns: one keeps the left column's weights, the other the right one's
            simd::f8 left{};
            simd::f8 right{};
            const simd::f8 sx = simd::splat8(static_cast<float>(dx));
            const simd::f8 sy = simd::splat8(static_cast<float>(dy));
            const simd::f8 bx = simd::splat8(static_cast<float>(fx));
            const simd::f8 by = simd::splat8(static_cast<float>(fy));
            alignas(32) static constexpr std::array<float, BATCH> COUNT{0, 1, 2, 3, 4, 5, 6, 7};
            const simd::f8 count = simd::load8(COUNT.data());
            for (int i = 0; i < n; i += BATCH)
            {
                const simd::f8 at = count + static_cast<float>(i);
                const simd::f8 px = bx + (sx * at);
                const simd::f8 py = by + (sy * at);
                const simd::i8 ix = simd::to_int(px);
                const simd::i8 iy = simd::to_int(py);
                alignas(32) std::array<std::int32_t, BATCH> column;
                alignas(32) std::array<std::int32_t, BATCH> row;
                alignas(32) std::array<float, BATCH> tx;
                alignas(32) std::array<float, BATCH> ty;
                simd::store8(column.data(), ix * 4);
                simd::store8(row.data(), iy);
                simd::store8(tx.data(), px - simd::to_float(ix));
                simd::store8(ty.data(), py - simd::to_float(iy));
                const int end = std::min(BATCH, n - i);
                for (int k = 0; k < end; ++k)
                {
                    const simd::f8 r = mix_rows(img.data + (row[k] * img.stride) + column[k], img.stride, ty[k]);
                    const float wr = w[i + k] * tx[k];
                    left += r * (w[i + k] - wr);
                    right += r * wr;
                }
            }
            return simd::low(left) + simd::high(right);
        }
        simd::f4 sum{};
        for (int i = 0; i < n; ++i)
        {
            sum += bilinear4(img, x + (dx * i), y + (dy * i), mode) * w[i];
        }
        return sum;
    }
} // namespace functional_fx_suite::core::sample
