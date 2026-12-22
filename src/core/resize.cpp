#include "core/resize.hpp"
#include "core/memory.hpp"
#include "core/parallel.hpp"
#include "core/sample.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace functional_fx_suite::core::resize
{
    // the shares of four values one apart, the second at 0, in a smooth curve through them (Catmull-Rom) at t in [0, 1]
    static std::array<double, 4> curve_shares(double t)
    {
        return {0.5 * t * ((2.0 - t) * t - 1.0), 0.5 * ((t * t * ((3.0 * t) - 5.0)) + 2.0),
                0.5 * t * (((4.0 - (3.0 * t)) * t) + 1.0), 0.5 * t * t * (t - 1.0)};
    }

    // the same for the cubic through all four, which also reaches past the outer ones
    static std::array<double, 4> cubic_shares(double t)
    {
        return {-t * (t - 1.0) * (t - 2.0) / 6.0, (t + 1.0) * (t - 1.0) * (t - 2.0) / 2.0,
                -(t + 1.0) * t * (t - 2.0) / 2.0, (t + 1.0) * t * (t - 1.0) / 6.0};
    }

    axis::axis(int pixels, int cells, bool mirrored) : pixels_(pixels), cells_(cells)
    {
        if (!resizes())
        {
            return;
        }
        if (cells < 4)
        {
            throw std::invalid_argument("curves go through four cells");
        }
        const double cell_size = size();
        stride_ = static_cast<int>(cell_size) + 2;
        first_.resize(static_cast<std::size_t>(cells));
        weights_.assign(static_cast<std::size_t>(cells) * stride_, 0.0f);
        for (int c = 0; c < cells; ++c)
        {
            const double begin = c * cell_size;
            const double end = begin + cell_size;
            const int p0 = std::min(static_cast<int>(begin), pixels - 1);
            first_[static_cast<std::size_t>(c)] = p0;
            for (int k = 0; k < stride_ && p0 + k < pixels; ++k)
            {
                const double part =
                    std::max(0.0, std::min(end, p0 + k + 1.0) - std::max(begin, p0 + k + 0.0)) / cell_size;
                weights_[(static_cast<std::size_t>(c) * stride_) + k] = static_cast<float>(part);
                const double away = p0 + k + 0.5 - (begin + (cell_size / 2.0));
                spread_ += part * away * away / cells;
            }
        }
        from_.resize(static_cast<std::size_t>(pixels));
        shares_.resize(static_cast<std::size_t>(pixels));
        for (int p = 0; p < pixels; ++p)
        {
            const double at = ((p + 0.5) / cell_size) - 0.5;
            const int c = static_cast<int>(std::floor(at)) - 1;
            const int start = std::clamp(c, 0, cells - 4);
            std::array<double, 4> share{};
            if (start == c)
            {
                share = curve_shares(at - c - 1);
            }
            else if (mirrored)
            {
                const std::array<double, 4> all = curve_shares(at - c - 1);
                for (int k = 0; k < 4; ++k)
                {
                    int cell = c + k;
                    static_cast<void>(sample::resolve(cell, 0, cells, sample::wrap::reflect));
                    share[static_cast<std::size_t>(cell - start)] += all[k];
                }
            }
            else
            {
                share = cubic_shares(at - start - 1);
            }
            from_[static_cast<std::size_t>(p)] = start;
            std::ranges::transform(share, shares_[static_cast<std::size_t>(p)].begin(),
                                   [](double v) { return static_cast<float>(v); });
        }
    }

    // the pixels of a row averaged into cells, CH channels each
    template <int CH> FFX_INLINE void shrink_row(const axis& a, const float* src, float* dst)
    {
        for (int c = 0; c < a.cells(); ++c)
        {
            const float* s = src + (static_cast<std::ptrdiff_t>(a.first(c)) * CH);
            const float* w = a.weights(c);
            const int n = std::min(a.stride(), a.pixels() - a.first(c));
            std::array<float, CH> sum{};
            for (int k = 0; k < n; ++k)
            {
                for (int ch = 0; ch < CH; ++ch)
                {
                    sum[ch] += s[(k * CH) + ch] * w[k];
                }
            }
            std::copy_n(sum.data(), CH, dst + (static_cast<std::ptrdiff_t>(c) * CH));
        }
    }

    // and back; KEEP_LAST leaves the last of four channels as dst has it
    template <int CH, bool KEEP_LAST> FFX_INLINE void stretch_row(const axis& a, const float* src, float* dst, int step)
    {
        for (int x = 0; x < a.pixels(); ++x, dst += step)
        {
            const float* s = src + (static_cast<std::ptrdiff_t>(a.from(x)) * CH);
            const std::array<float, 4>& w = a.shares(x);
            if constexpr (CH == 4)
            {
                const simd::f4 v = (simd::load4(s) * w[0]) + (simd::load4(s + 4) * w[1]) +
                                   (simd::load4(s + 8) * w[2]) + (simd::load4(s + 12) * w[3]);
                simd::store4(dst, KEEP_LAST ? simd::with_alpha(v, simd::load4(dst)) : v);
            }
            else
            {
                for (int ch = 0; ch < CH; ++ch)
                {
                    dst[ch] = (s[ch] * w[0]) + (s[CH + ch] * w[1]) + (s[(2 * CH) + ch] * w[2]) +
                              (s[(3 * CH) + ch] * w[3]);
                }
            }
        }
    }

    template <int CH>
    static void shrink_all(const image& src, const rect& area, const image& dst, const axis& ax, const axis& ay)
    {
        parallel::for_range(0, ay.cells(), [&](int begin, int end) {
            const std::ptrdiff_t width = static_cast<std::ptrdiff_t>(ax.pixels()) * CH;
            const memory::scratch<float> mean(static_cast<std::size_t>(width));
            for (int c = begin; c < end; ++c)
            {
                float* to = dst.at(dst.bounds.x0, dst.bounds.y0 + c);
                float* m = ax.resizes() ? mean.data() : to;
                std::fill_n(m, width, 0.0f);
                const int first = ay.resizes() ? ay.first(c) : c;
                for (int k = 0; k < ay.stride() && first + k < ay.pixels(); ++k)
                {
                    const float w = ay.resizes() ? ay.weights(c)[k] : 1.0f;
                    const float* s = src.at(area.x0, area.y0 + first + k);
                    if (src.channels == CH)
                    {
                        for (std::ptrdiff_t i = 0; i < width; ++i)
                        {
                            m[i] += s[i] * w;
                        }
                        continue;
                    }
                    for (int x = 0; x < ax.pixels(); ++x, s += src.channels)
                    {
                        for (int ch = 0; ch < CH; ++ch)
                        {
                            m[(x * CH) + ch] += s[ch] * w;
                        }
                    }
                }
                if (ax.resizes())
                {
                    shrink_row<CH>(ax, m, to);
                }
            }
        });
    }

    template <int CH, bool KEEP_LAST = false>
    static void stretch_all(const image& src, const image& dst, const axis& ax, const axis& ay)
    {
        const rect& b = dst.bounds;
        const int row = ax.cells() * CH;
        parallel::for_range(0, ay.pixels(), [&](int begin, int end) {
            const memory::scratch<float> line(static_cast<std::size_t>(row));
            for (int y = begin; y < end; ++y)
            {
                const float* from = line.data();
                if (ay.resizes())
                {
                    const float* a = src.at(src.bounds.x0, src.bounds.y0 + ay.from(y));
                    const std::ptrdiff_t next = src.stride;
                    const std::array<float, 4>& w = ay.shares(y);
                    for (int i = 0; i < row; ++i)
                    {
                        line[static_cast<std::size_t>(i)] = (a[i] * w[0]) + (a[i + next] * w[1]) +
                                                            (a[i + (2 * next)] * w[2]) + (a[i + (3 * next)] * w[3]);
                    }
                }
                else
                {
                    from = src.at(src.bounds.x0, src.bounds.y0 + y);
                }
                float* d = dst.at(b.x0, b.y0 + y);
                if (ax.resizes())
                {
                    stretch_row<CH, KEEP_LAST>(ax, from, d, dst.channels);
                    continue;
                }
                for (int x = 0; x < ax.pixels(); ++x)
                {
                    std::copy_n(from + (static_cast<std::ptrdiff_t>(x) * CH), KEEP_LAST ? CH - 1 : CH,
                                d + (static_cast<std::ptrdiff_t>(x) * dst.channels));
                }
            }
        });
    }

    void shrink(const image& src, const rect& area, const image& dst, const axis& x, const axis& y)
    {
        constexpr std::array BY_CHANNELS{shrink_all<1>, shrink_all<2>, shrink_all<3>, shrink_all<4>};
        BY_CHANNELS[static_cast<std::size_t>(dst.channels) - 1](src, area, dst, x, y);
    }

    void stretch(const image& src, const image& dst, const axis& x, const axis& y, int channels)
    {
        if (src.channels == 4 && dst.channels == 4 && channels == 3)
        {
            stretch_all<4, true>(src, dst, x, y);
            return;
        }
        constexpr std::array BY_CHANNELS{stretch_all<1>, stretch_all<2>, stretch_all<3>, stretch_all<4>};
        BY_CHANNELS[static_cast<std::size_t>(src.channels) - 1](src, dst, x, y);
    }
} // namespace functional_fx_suite::core::resize
