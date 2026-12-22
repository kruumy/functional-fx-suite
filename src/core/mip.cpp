#include "core/mip.hpp"
#include "core/parallel.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace functional_fx_suite::core
{
    mip::mip(const image& src, int max_levels) : origin_x_(src.bounds.x0), origin_y_(src.bounds.y0)
    {
        if (src.channels != 4)
        {
            throw std::invalid_argument("pyramids take 4-channel images");
        }
        levels_.push_back(image{src.data, rect{0, 0, src.bounds.width(), src.bounds.height()}, src.stride, 4});
        while (levels() < max_levels && (levels_.back().bounds.width() > 1 || levels_.back().bounds.height() > 1))
        {
            store_.push_back(downsample(levels_.back()));
            levels_.push_back(store_.back().view());
        }
    }

    buffer mip::downsample(const image& src)
    {
        const int sw = src.bounds.width();
        const int sh = src.bounds.height();
        const int w = (sw + 1) / 2;
        const int h = (sh + 1) / 2;
        buffer out = buffer::uninitialized(rect{0, 0, w, h}, 4);
        const image& dst = out.view();
        parallel::for_range(0, h, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                // missing odd-edge texels count as transparent, like the blur
                const float* a = src.row(2 * y);
                const bool pair = (2 * y) + 1 < sh;
                const float* b = pair ? src.row((2 * y) + 1) : a;
                const float weight = pair ? 0.25f : 0.125f;
                float* d = dst.row(y);
                for (int x = 0; x < sw / 2; ++x, a += 8, b += 8, d += 4)
                {
                    const simd::f4 sum = simd::load4(a) + simd::load4(a + 4) + simd::load4(b) + simd::load4(b + 4);
                    simd::store4(d, sum * weight);
                }
                if (sw % 2 != 0)
                {
                    simd::store4(d, (simd::load4(a) + simd::load4(b)) * weight);
                }
            }
        });
        return out;
    }

    buffer box_mean(const image& src, int k)
    {
        return box_mean(src, k, src.bounds.x0, src.bounds.y0);
    }

    buffer box_mean(const image& src, int k, int origin_x, int origin_y)
    {
        const rect& b = src.bounds;
        const int channels = src.channels;
        const auto cell = [k](int p, int origin) {
            return static_cast<int>(std::floor(static_cast<double>(p - origin) / k));
        };
        buffer out(b.empty() ? rect{}
                             : rect{cell(b.x0, origin_x), cell(b.y0, origin_y), cell(b.x1 - 1, origin_x) + 1,
                                    cell(b.y1 - 1, origin_y) + 1},
                   channels);
        parallel::for_pixels(out.view().bounds, [&](int i, int j) {
            std::array<double, 4> sum{};
            int n = 0;
            for (int y = std::max(b.y0, origin_y + j * k); y < std::min(b.y1, origin_y + (j + 1) * k); ++y)
            {
                for (int x = std::max(b.x0, origin_x + i * k); x < std::min(b.x1, origin_x + (i + 1) * k); ++x)
                {
                    const float* s = src.at(x, y);
                    for (int c = 0; c < channels; ++c)
                    {
                        sum[static_cast<std::size_t>(c)] += s[c];
                    }
                    ++n;
                }
            }
            float* d = out.view().at(i, j);
            for (int c = 0; c < channels; ++c)
            {
                d[c] = static_cast<float>(sum[static_cast<std::size_t>(c)] / n);
            }
        });
        return out;
    }
} // namespace functional_fx_suite::core
