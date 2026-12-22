#pragma once

#include "core/buffer.hpp"
#include "core/sample.hpp"
#include <cstddef>
#include <vector>

namespace functional_fx_suite::core
{
    // box-filtered pyramid of a 4-channel image for blurred lookups along long paths. Level 0 is the image itself, which
    // has to outlive the pyramid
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
