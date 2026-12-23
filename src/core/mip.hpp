#pragma once

#include "core/buffer.hpp"
#include "core/fastmath.hpp"
#include "core/finite.hpp"
#include "core/sample.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <vector>

namespace functional_fx_suite::core
{
    // box-filtered pyramid of a 4-channel image for blurred lookups along long paths. Level 0 is the image itself,
    // which has to outlive the pyramid
    class mip
    {
      public:
        mip(const image& src, int max_levels);

        [[nodiscard]] FFX_INLINE int levels() const
        {
            return static_cast<int>(levels_.size());
        }
        [[nodiscard]] FFX_INLINE const image& level(int i) const
        {
            return levels_[static_cast<std::size_t>(i)];
        }
        // bilinear lookup on one existing level at a continuous position in level-0 pixel coordinates
        [[nodiscard]] FFX_INLINE simd::f4 lookup4(double x, double y, int l, sample::wrap mode) const
        {
            const double s = scale(l);
            return sample::bilinear4(level(l), (x - origin_x_) * s, (y - origin_y_) * s, mode);
        }
        // sample::line_sum on one existing level, positions in level-0 pixel coordinates
        [[nodiscard]] FFX_INLINE simd::f4 line_sum(double x, double y, double dx, double dy, int n, const float* w,
                                                   int l, sample::wrap mode) const
        {
            const double s = scale(l);
            return sample::line_sum(level(l), (x - origin_x_) * s, (y - origin_y_) * s, dx * s, dy * s, n, w, mode);
        }

        // out[i] = the lookup at (x[i], y[i]) in level-0 pixel coordinates, bilinear, or trilinear where size[i], in
        // level-0 pixels, is above 1. `size` may be null
        FFX_INLINE void lookups(const float* x, const float* y, const float* size, int n, float* out,
                                sample::wrap mode) const
        {
            constexpr int BATCH = 16;
            const auto ox = static_cast<float>(origin_x_);
            const auto oy = static_cast<float>(origin_y_);
            const auto top = static_cast<float>(levels() - 1);
            for (int begin = 0; begin < n; begin += BATCH)
            {
                const int count = std::min(BATCH, n - begin);
                alignas(32) std::array<int, BATCH> level{};
                alignas(32) std::array<float, BATCH> t{};
                alignas(32) std::array<float, BATCH> lx;
                alignas(32) std::array<float, BATCH> ly;
                if (size != nullptr)
                {
                    for (int i = 0; i < count; ++i)
                    {
                        // sizes may come from pixels, which may hold anything
                        const float px = std::max(finite_or(size + begin + i, 1.0f), 1.0f);
                        const float l = std::min(fastmath::log2(px), top);
                        level[i] = std::clamp(static_cast<int>(l), 0, levels() - 1);
                        t[i] = l - static_cast<float>(level[i]);
                    }
                }
                for (int i = 0; i < count; ++i)
                {
                    // 2^-level
                    const auto s = std::bit_cast<float>((127 - level[i]) << 23);
                    lx[i] = (x[begin + i] - ox) * s;
                    ly[i] = (y[begin + i] - oy) * s;
                }
                for (int i = 0; i < count; ++i)
                {
                    simd::f4 v = sample::local4(levels_[static_cast<std::size_t>(level[i])], lx[i], ly[i], mode);
                    if (t[i] > 0.0f)
                    {
                        const simd::f4 next = sample::local4(levels_[static_cast<std::size_t>(level[i]) + 1],
                                                             lx[i] * 0.5f, ly[i] * 0.5f, mode);
                        v += (next - v) * t[i];
                    }
                    simd::store4(out + (static_cast<std::ptrdiff_t>(begin + i) * 4), v);
                }
            }
        }

      private:
        static buffer downsample(const image& src);
        [[nodiscard]] FFX_INLINE static double scale(int l)
        {
            return 1.0 / static_cast<double>(1 << l);
        }

        std::vector<buffer> store_;
        std::vector<image> levels_; // bounds from (0, 0)
        int origin_x_ = 0;
        int origin_y_ = 0;
    };

    // mean of each k x k cell of src from its bounds' corner, edge cells over the pixels they hold;
    // bounds {0, 0, ceil(width / k), ceil(height / k)}, src's channels
    [[nodiscard]] buffer box_mean(const image& src, int k);
    // box_mean on a grid with a cell corner at (origin_x, origin_y), bounds the indices of the cells src touches
    [[nodiscard]] buffer box_mean(const image& src, int k, int origin_x, int origin_y);
} // namespace functional_fx_suite::core
