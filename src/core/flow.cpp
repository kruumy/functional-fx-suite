#include "core/flow.hpp"
#include "core/blur.hpp"
#include "core/color.hpp"
#include "core/edges.hpp"
#include "core/finite.hpp"
#include "core/memory.hpp"
#include "core/parallel.hpp"
#include "core/resize.hpp"
#include "core/rows.hpp"
#include "core/sample.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace functional_fx_suite::core::flow
{
    // channel 1 of `level` at each pixel moved back by the flow times (kx, ky), edges reflected; one row
    FFX_INLINE static void warp_row(const image& level, const float* flow, float kx, float ky, int y, bool near,
                                    float* out)
    {
        const rect& b = level.bounds;
        const int w = b.width();
        const int h = b.height();
        if (!near)
        {
            for (int x = 0; x < w; ++x)
            {
                out[x] = sample::bilinear(level, b.x0 + x + 0.5 - (flow[x * 2] * kx),
                                          y + 0.5 - (flow[(x * 2) + 1] * ky), sample::wrap::reflect)[1];
            }
            return;
        }
        const float* data = level.data + 1;
        const auto stride = static_cast<int>(level.stride);
        const int row = y - b.y0;
        // reflects an index less than a whole image outside
        const auto inside = [](int i, int n) {
            i = i < 0 ? -1 - i : i;
            return std::clamp(i >= n ? (2 * n) - 1 - i : i, 0, n - 1);
        };
        for (int x = 0; x < w; ++x)
        {
            const float dx = -flow[x * 2] * kx;
            const float dy = -flow[(x * 2) + 1] * ky;
            const float fx = std::floor(dx);
            const float fy = std::floor(dy);
            const float tx = dx - fx;
            const float ty = dy - fy;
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

    // warp_row() for cells wide enough for the bend between them to matter: a smooth curve (Catmull-Rom) through four
    // by four of them, whose coordinates less than an image outside are reflected
    FFX_INLINE static void warp_row_curved(const image& level, const float* flow, float kx, float ky, int y, float* out)
    {
        const int w = level.bounds.width();
        const int h = level.bounds.height();
        const auto inside = [](int i, int n) {
            i = i < 0 ? -1 - i : i;
            return std::clamp(i >= n ? (2 * n) - 1 - i : i, 0, n - 1);
        };
        const auto shares = [](float t) {
            return std::array{0.5f * t * (((2.0f - t) * t) - 1.0f), 0.5f * ((t * t * ((3.0f * t) - 5.0f)) + 2.0f),
                              0.5f * t * (((4.0f - (3.0f * t)) * t) + 1.0f), 0.5f * t * t * (t - 1.0f)};
        };
        for (int x = 0; x < w; ++x)
        {
            const float dx = -flow[x * 2] * kx;
            const float dy = -flow[(x * 2) + 1] * ky;
            const float fx = std::floor(dx);
            const float fy = std::floor(dy);
            const std::array<float, 4> sx = shares(dx - fx);
            const std::array<float, 4> sy = shares(dy - fy);
            const int ix = x + static_cast<int>(fx) - 1;
            const int iy = y + static_cast<int>(fy) - 1;
            const std::array<int, 4> at{inside(ix, w) * 2, inside(ix + 1, w) * 2, inside(ix + 2, w) * 2,
                                        inside(ix + 3, w) * 2};
            float sum = 0.0f;
            for (int j = 0; j < 4; ++j)
            {
                const float* r = level.data + 1 + (inside(iy + j, h) * level.stride);
                sum += sy[j] * ((r[at[0]] * sx[0]) + (r[at[1]] * sx[1]) + (r[at[2]] * sx[2]) + (r[at[3]] * sx[3]));
            }
            out[x] = sum;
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
        // coarse to fine Lucas-Kanade: each level blurs twice as much as the next and measures what the coarser left.
        // Everything in a level is as smooth as its blur, so it works on a grid of cells to match
        constexpr int LEVELS = 4;
        constexpr double CELLS_PER_DEVIATION = 8.0;
        constexpr int FEWEST = 8;
        // a cut or flash reads as motion past any level's reach; the coarsest reach bounds it
        const double reach = finest_blur_px * std::exp2(LEVELS - 1);
        buffer flow; // in pixels, on the last level's grid
        for (int l = LEVELS - 1; l >= 0; --l)
        {
            const double r = finest_blur_px * std::exp2(l);
            const double variance = blur::variance(r);
            const auto cells = [&](int pixels) {
                const double wanted = std::ceil(pixels * CELLS_PER_DEVIATION / std::max(std::sqrt(variance), 1.0));
                return std::clamp(static_cast<int>(std::min(wanted, 1e9)), std::min(FEWEST, pixels), pixels);
            };
            const resize::axis ax(w, cells(w), true);
            const resize::axis ay(b.height(), cells(b.height()), true);
            const rect grid{0, 0, ax.cells(), ay.cells()};
            const int n = grid.width();
            const buffer level = buffer::uninitialized(grid, 2);
            const image& lv = level.view();
            resize::shrink(lumas.view(), b, lv, ax, ay);
            blur::gaussian_on_cells(lv, r, r, ax, ay, true, blur::edge::reflect);
            buffer refined = flow.view_if_set() != nullptr ? buffer::uninitialized(grid, 2) : buffer(grid, 2);
            if (const image* coarser = flow.view_if_set(); coarser != nullptr)
            {
                resize::stretch(*coarser, refined.view(), resize::axis(n, coarser->bounds.width(), true),
                                resize::axis(grid.height(), coarser->bounds.height(), true), 2);
            }
            flow = std::move(refined);

            const buffer warped = buffer::uninitialized(grid, 1);
            const buffer tensor = buffer::uninitialized(grid, 3);
            const buffer mismatch = buffer::uninitialized(grid, 2);
            const auto per_px_x = static_cast<float>(1.0 / ax.size());
            const auto per_px_y = static_cast<float>(1.0 / ay.size());
            const bool near = reach * std::max(per_px_x, per_px_y) + 4.0 < std::min(n, grid.height());
            rows::each(grid, [&](int y) {
                const float* f = flow.view().at(0, y);
                float* o = warped.view().at(0, y);
                if (near && ax.resizes())
                {
                    warp_row_curved(lv, f, per_px_x, per_px_y, y, o);
                }
                else
                {
                    warp_row(lv, f, per_px_x, per_px_y, y, near, o);
                }
            });
            parallel::for_range(0, grid.height(), [&](int y_begin, int y_end) {
                const memory::scratch<float> grads(static_cast<std::size_t>(n) * 4);
                float* nx = grads.data();
                float* ny = nx + n;
                float* wx = ny + n;
                float* wy = wx + n;
                // both gradients span two cells, y up: their mean per pixel, y down
                const float kx = per_px_x / 4.0f;
                const float ky = -per_px_y / 4.0f;
                for (int y = y_begin; y < y_end; ++y)
                {
                    edges::gradient_row<2>(lv, y, 0, nx, ny);
                    edges::gradient_row<1>(warped.view(), y, 0, wx, wy);
                    const float* now_row = lv.at(0, y);
                    const float* then = warped.view().at(0, y);
                    float* t = tensor.view().at(0, y);
                    float* m = mismatch.view().at(0, y);
                    for (int x = 0; x < n; ++x)
                    {
                        const float ix = (nx[x] + wx[x]) * kx;
                        const float iy = (ny[x] + wy[x]) * ky;
                        const float it = now_row[x * 2] - then[x];
                        t[x * 3] = ix * ix;
                        t[(x * 3) + 1] = ix * iy;
                        t[(x * 3) + 2] = iy * iy;
                        m[x * 2] = ix * it;
                        m[(x * 2) + 1] = iy * it;
                    }
                }
            });
            blur::gaussian_on_cells(tensor.view(), r, r, ax, ay, false, blur::edge::reflect);
            blur::gaussian_on_cells(mismatch.view(), r, r, ax, ay, false, blur::edge::reflect);

            // the regularizer is the squared gradient of a faint edge after the blur, so flat areas read as still
            constexpr double FAINT_EDGE = 0.02;
            const double lambda = std::pow(FAINT_EDGE / std::max(r, 1.0), 2.0);
            rows::each(grid, [&](int y) {
                const float* t = tensor.view().at(0, y);
                const float* m = mismatch.view().at(0, y);
                float* f = flow.view().at(0, y);
                for (int x = 0; x < n; ++x)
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
                    const auto fx = static_cast<float>(u * k);
                    const auto fy = static_cast<float>(v * k);
                    // pixels that aren't finite, or too bright to square, have no motion to measure
                    const bool known = finite(fx) && finite(fy);
                    f[x * 2] = known ? fx : 0.0f;
                    f[(x * 2) + 1] = known ? fy : 0.0f;
                }
            });
        }
        buffer out = buffer::uninitialized(b, 2);
        resize::stretch(flow.view(), out.view(), resize::axis(w, flow.view().bounds.width(), true),
                        resize::axis(b.height(), flow.view().bounds.height(), true), 2);
        return out;
    }

    buffer measure_since(const render_args& args, int delay, double smoothness)
    {
        const buffer before = delay != 0 ? args.frame_at(-delay) : buffer{};
        return measure(args.src, before.view(), blur::amount_px(smoothness, args.geometry));
    }
} // namespace functional_fx_suite::core::flow
