#include "core/edges.hpp"
#include "core/blur.hpp"
#include "core/fastmath.hpp"
#include "core/parallel.hpp"
#include "core/rows.hpp"
#include <algorithm>
#include <cmath>

namespace functional_fx_suite::core::edges
{
    buffer straight_rgb(const image& src)
    {
        const rect& b = src.bounds;
        buffer out = buffer::uninitialized(b, 3);
        rows::each(b, [&](int y) {
            const float* s = src.at(b.x0, y);
            float* o = out.view().at(b.x0, y);
            for (int x = 0; x < b.width(); ++x)
            {
                const float a = s[(x * 4) + 3];
                const float inv = a > 0.0f ? 1.0f / a : 0.0f;
                for (int c = 0; c < 3; ++c)
                {
                    o[(x * 3) + c] = s[(x * 4) + c] * inv;
                }
            }
        });
        return out;
    }

    void prepare(const image& img, double smooth, double scale, const frame& f)
    {
        const double amount = blur::amount_px(smooth, f);
        blur::gaussian(img, amount, amount, blur::edge::reflect);
        const auto k = static_cast<float>(f.to_px(scale) * SCALE_PER_FRAME_UNIT);
        parallel::for_range(img.bounds.y0, img.bounds.y1, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                float* r = img.at(img.bounds.x0, y);
                std::for_each(r, r + static_cast<std::ptrdiff_t>(img.bounds.width()) * img.channels,
                              [k](float& v) { v *= k; });
            }
        });
    }

    std::array<float, 2> gradient(const image& img, int x, int y, int c)
    {
        const rect& b = img.bounds;
        const int left = std::max(x - 1, b.x0);
        const int right = std::min(x + 1, b.x1 - 1);
        const int above = std::max(y - 1, b.y0);
        const int below = std::min(y + 1, b.y1 - 1);
        const float gx = img.at(right, y)[c] - img.at(left, y)[c];
        const float gy = img.at(x, above)[c] - img.at(x, below)[c];
        return {right - left == 1 ? 2.0f * gx : gx, below - above == 1 ? 2.0f * gy : gy};
    }

    template <int CHANNELS> static void magnitude_of(const image& img, const image& out)
    {
        const rect& b = img.bounds;
        const int n = b.width();
        parallel::for_range(b.y0, b.y1, [&](int y_begin, int y_end) {
            const memory::scratch<float> grad(static_cast<std::size_t>(n) * 2);
            float* gx = grad.data();
            float* gy = gx + n;
            for (int y = y_begin; y < y_end; ++y)
            {
                for (int c = 0; c < CHANNELS; ++c)
                {
                    gradient_row<CHANNELS>(img, y, c, gx, gy);
                    float* d = out.at(b.x0, y) + c;
                    for (int x = 0; x < n; ++x)
                    {
                        d[x * CHANNELS] = fastmath::hypot(gx[x], gy[x]);
                    }
                }
            }
        });
    }

    buffer magnitude(const image& img)
    {
        buffer out = buffer::uninitialized(img.bounds, img.channels);
        if (img.bounds.empty())
        {
            return out;
        }
        switch (img.channels)
        {
        case 1:
            magnitude_of<1>(img, out.view());
            break;
        case 2:
            magnitude_of<2>(img, out.view());
            break;
        case 3:
            magnitude_of<3>(img, out.view());
            break;
        default:
            magnitude_of<4>(img, out.view());
            break;
        }
        return out;
    }
} // namespace functional_fx_suite::core::edges
