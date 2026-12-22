#include "core/flow.hpp"
#include "core/blur.hpp"
#include "core/color.hpp"
#include "core/edges.hpp"
#include "core/parallel.hpp"
#include "core/rows.hpp"
#include "core/sample.hpp"
#include <algorithm>
#include <cmath>

namespace functional_fx_suite::core::flow
{
    // channel 1 of `level` at each pixel moved back by the flow, edges reflected; one row
    FFX_INLINE static void warp_row(const image& level, const float* flow, int y, bool near, float* out)
    {
        const rect& b = level.bounds;
        const int w = b.width();
        const int h = b.height();
        if (!near)
        {
            for (int x = 0; x < w; ++x)
            {
                out[x] = sample::bilinear(level, b.x0 + x + 0.5 - flow[x * 2], y + 0.5 - flow[(x * 2) + 1],
                                          sample::wrap::reflect)[1];
            }
            return;
        }
        const float* data = level.data + 1;
        const auto stride = static_cast<int>(level.stride);
        const int row = y - b.y0;
        // reflects an index less than a whole image outside
        const auto inside = [](int i, int n) {
            i = i < 0 ? -1 - i : i;
            return i >= n ? (2 * n) - 1 - i : i;
        };
        for (int x = 0; x < w; ++x)
        {
            const float fx = std::floor(-flow[x * 2]);
            const float fy = std::floor(-flow[(x * 2) + 1]);
            const float tx = -flow[x * 2] - fx;
            const float ty = -flow[(x * 2) + 1] - fy;
            const int ix = x + static_cast<int>(fx);
            const int iy = row + static_cast<int>(fy);
            const int x0 = inside(ix, w) * 2;
            const int x1 = inside(ix + 1, w) * 2;
            const int y0 = inside(iy, h) * stride;
            const int y1 = inside(iy + 1, h) * stride;
            const float a = data[y0 + x0] + ((data[y0 + x1] - data[y0 + x0]) * tx);
            const float c = data[y1 + x0] + ((data[y1 + x1] - data[y1 + x0]) * tx);
            out[x] = a + ((c - a) * ty);
        }
    }

    buffer measure(const image& now, const image& before, double finest_blur_px)
    {
        const rect& b = now.bounds;
        if (now.data == nullptr || before.data == nullptr || b.empty())
        {
            return {};
        }
        const int w = b.width();
        // the luma of `now`, then the earlier frame's, which is transparent past its bounds
        const buffer lumas = buffer::uninitialized(b, 2);
        const rect known = b.intersected(before.bounds);
        rows::each(b, [&](int y) {
            const float* s = now.at(b.x0, y);
            float* l = lumas.view().at(b.x0, y);
            for (int x = 0; x < w; ++x)
            {
                l[x * 2] = color::luma(s[x * 4], s[(x * 4) + 1], s[(x * 4) + 2]);
                l[(x * 2) + 1] = 0.0f;
            }
            if (y < known.y0 || y >= known.y1)
            {
                return;
            }
            const float* e = before.at(known.x0, y);
            l += (known.x0 - b.x0) * 2;
            for (int x = 0; x < known.width(); ++x)
            {
                l[(x * 2) + 1] = color::luma(e[x * 4], e[(x * 4) + 1], e[(x * 4) + 2]);
            }
        });
        buffer flow(b, 2);
        const buffer level = buffer::uninitialized(b, 2);
        const buffer warped = buffer::uninitialized(b, 1);
        const buffer tensor = buffer::uninitialized(b, 3);
        const buffer mismatch = buffer::uninitialized(b, 2);
        const image& lv = level.view();
        // coarse to fine Lucas-Kanade: each level blurs twice as much as the next and measures what the coarser left
        constexpr int LEVELS = 4;
        // a cut or flash reads as motion past any level's reach; the coarsest reach bounds it
        const double reach = finest_blur_px * std::exp2(LEVELS - 1);
        const bool near = reach + 2.0 < std::min(w, b.height());
        for (int l = LEVELS - 1; l >= 0; --l)
        {
            const double r = finest_blur_px * std::exp2(l);
            blur::gaussian(lumas.view(), lv, r, r, blur::edge::reflect, 2);
            rows::each(b, [&](int y) {
                warp_row(lv, flow.view().at(b.x0, y), y, near, warped.view().at(b.x0, y));
            });
            parallel::for_range(b.y0, b.y1, [&](int y_begin, int y_end) {
                const memory::scratch<float> grads(static_cast<std::size_t>(w) * 4);
                float* nx = grads.data();
                float* ny = nx + w;
                float* wx = ny + w;
                float* wy = wx + w;
                for (int y = y_begin; y < y_end; ++y)
                {
                    edges::gradient_row<2>(lv, y, 0, nx, ny);
                    edges::gradient_row<1>(warped.view(), y, 0, wx, wy);
                    const float* n = lv.at(b.x0, y);
                    const float* e = warped.view().at(b.x0, y);
                    float* t = tensor.view().at(b.x0, y);
                    float* m = mismatch.view().at(b.x0, y);
                    for (int x = 0; x < w; ++x)
                    {
                        // both gradients span two pixels, y up: their mean per pixel, y down
                        const float ix = (nx[x] + wx[x]) / 4.0f;
                        const float iy = -(ny[x] + wy[x]) / 4.0f;
                        const float it = n[x * 2] - e[x];
                        t[x * 3] = ix * ix;
                        t[(x * 3) + 1] = ix * iy;
                        t[(x * 3) + 2] = iy * iy;
                        m[x * 2] = ix * it;
                        m[(x * 2) + 1] = iy * it;
                    }
                }
            });
            blur::gaussian(tensor.view(), r, r, blur::edge::reflect);
            blur::gaussian(mismatch.view(), r, r, blur::edge::reflect);

            // the regularizer is the squared gradient of a faint edge after the blur, so flat areas read as still
            constexpr double FAINT_EDGE = 0.02;
            const double lambda = std::pow(FAINT_EDGE / std::max(r, 1.0), 2.0);
            rows::each(b, [&](int y) {
                const float* t = tensor.view().at(b.x0, y);
                const float* m = mismatch.view().at(b.x0, y);
                float* f = flow.view().at(b.x0, y);
                for (int x = 0; x < w; ++x)
                {
                    const double a = t[x * 3] + lambda;
                    const double g = t[(x * 3) + 1];
                    const double c = t[(x * 3) + 2] + lambda;
                    const double inv = 1.0 / ((a * c) - (g * g));
                    const double mx = m[x * 2];
                    const double my = m[(x * 2) + 1];
                    const double u = f[x * 2] - (((c * mx) - (g * my)) * inv);
                    const double v = f[(x * 2) + 1] - (((a * my) - (g * mx)) * inv);
                    const double k = std::min(1.0, reach / std::max(std::sqrt((u * u) + (v * v)), 1e-9));
                    f[x * 2] = static_cast<float>(u * k);
                    f[(x * 2) + 1] = static_cast<float>(v * k);
                }
            });
        }
        return flow;
    }

    buffer measure_since(const render_args& args, int delay, double smoothness)
    {
        const buffer before = delay != 0 ? args.frame_at(-delay) : buffer{};
        return measure(args.src, before.view(), blur::amount_px(smoothness, args.geometry));
    }
} // namespace functional_fx_suite::core::flow
