#include "core/rays.hpp"
#include "core/fastmath.hpp"
#include "core/mip.hpp"
#include "core/noise.hpp"
#include "core/parallel.hpp"
#include "core/rows.hpp"
#include "core/sample.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace functional_fx_suite::core::rays
{
    rgb channel_lengths(double base, const rgb& rel, bool dark)
    {
        const rgb l{base * rel[0], base * rel[1], base * rel[2]};
        if (!dark || std::ranges::any_of(l, [](double c) { return c == 0.0; }))
        {
            return l;
        }
        const rgb inv{1.0 / l[0], 1.0 / l[1], 1.0 / l[2]};
        const double scale = std::hypot(l[0], l[1], l[2]) / std::hypot(inv[0], inv[1], inv[2]);
        return {inv[0] * scale, inv[1] * scale, inv[2] * scale};
    }

    void shimmer::row(noise::row_noise& cache, double nx, double step, double ny, float* out, int n) const
    {
        cache.fbm_2d(seed, (nx + x) * freq, step * freq, (ny + y) * freq, 1, out, n);
        const auto top = static_cast<float>(1.0 + (amp * 0.5));
        const auto depth = static_cast<float>(amp);
        for (int i = 0; i < n; ++i)
        {
            out[i] = top - (depth * out[i]);
        }
    }

    // ray integration weight at t in [0, 1] along the path
    static double weight(const ray_shape& s, double t)
    {
        if (s.reverse > 0.0)
        {
            // from the outer end (t = 0) through the pixel to the inner end (t = 1)
            const double mid = s.reverse / (s.reverse + 1.0);
            return t < mid ? s.bias + (1.0 - 2.0 * s.bias) * (t / mid)
                           : (1.0 - s.bias) + (2.0 * s.bias - 1.0) * ((t - mid) / (1.0 - mid));
        }
        return (1.0 - s.bias) + (2.0 * s.bias - 1.0) * t;
    }

    // taps about four pixels apart, read from a pyramid level blurred to match
    static constexpr int MAX_TAPS = 64;
    static constexpr double TAP_SPACING = 4.0;

    // the tap weights of every tap count, each set scaled to sum to the brightness: a weighted mean along the path, so
    // the bias shapes the falloff without changing overall brightness
    class tap_weights
    {
      public:
        explicit tap_weights(const ray_shape& s) : w_(static_cast<std::size_t>(MAX_TAPS + 1) * MAX_TAPS)
        {
            for (int taps = 1; taps <= MAX_TAPS; ++taps)
            {
                float* w = w_.data() + (static_cast<std::ptrdiff_t>(taps) * MAX_TAPS);
                float total = 0.0f;
                for (int i = 0; i < taps; ++i)
                {
                    w[i] = static_cast<float>(weight(s, (i + 0.5) / taps));
                    total += w[i];
                }
                const float scale = total > 0.0f ? static_cast<float>(s.brightness) / total : 0.0f;
                std::for_each(w, w + taps, [scale](float& v) { v *= scale; });
            }
        }
        [[nodiscard]] const float* of(int taps) const
        {
            return w_.data() + (static_cast<std::ptrdiff_t>(taps) * MAX_TAPS);
        }

      private:
        std::vector<float> w_;
    };

    // integrates the generator along one pixel's ray path; `length` is the fraction of the way to the centre, and
    // positions are pixels
    FFX_INLINE simd::f4 trace(const mip& gen, const tap_weights& weights, double cx, double cy, double length,
                              double reverse, double x, double y)
    {
        const double reach = 1.0 - length;
        const double rev = std::min(1.0, -length * reverse);
        const double dx = x - cx;
        const double dy = y - cy;
        const double from_x = cx + dx * (1.0 - rev);
        const double from_y = cy + dy * (1.0 - rev);
        // from there to the point `reach` of the way out from the centre
        const double span = reach - (1.0 - rev);
        const double path_px = std::sqrt((dx * dx) + (dy * dy)) * std::abs(span);

        const int taps = std::clamp(static_cast<int>(std::ceil(path_px / TAP_SPACING)), 1, MAX_TAPS);
        // round(log2(px per tap))
        const auto per_tap = static_cast<float>(std::max(path_px / taps, 1.0));
        const int level = std::min(static_cast<int>(fastmath::log2(per_tap) + 0.5f), gen.levels() - 1);
        const double step = span / taps;
        return gen.line_sum(from_x + (dx * step * 0.5), from_y + (dy * step * 0.5), dx * step, dy * step, taps,
                            weights.of(taps), level, sample::wrap::none);
    }

    // how many pixels each way a path this long is read at: long ones come from coarse pyramid levels, so their sums
    // change little from one pixel to the next
    static int spacing(double path_px)
    {
        constexpr double SMOOTH = 100.0;
        constexpr double TWO_APART = 362.0; // the taps are at level 3 from here on, and one further at every doubling
        constexpr int MOST = 8;
        int s = path_px >= SMOOTH ? 2 : 1;
        for (double at = TWO_APART; s > 1 && s < MOST && path_px >= at; at *= 2.0)
        {
            s *= 2;
        }
        return s;
    }

    buffer streak(const render_args& args, const path& s, const image& gen)
    {
        const int step = 1 << s.res_level;
        const rect& b = args.src.bounds;
        const rect grid{0, 0, (b.width() + step - 1) / step, (b.height() + step - 1) / step};
        buffer out = buffer::uninitialized(grid, 4);
        constexpr int MIP_LEVELS = 12;
        const mip pyramid(gen, MIP_LEVELS);
        const tap_weights weights(s.shape);
        const double cx = args.geometry.to_px_x(s.cx);
        const double cy = args.geometry.to_px_y(s.cy);
        const bool same_length = s.lengths[0] == s.lengths[1] && s.lengths[1] == s.lengths[2];
        const int w = grid.x1;
        const int h = grid.y1;
        const auto at = [&](int gx, int gy) { return out.view().at(gx, gy); };
        const auto x_of = [&](int gx) { return b.x0 + (gx + 0.5) * step; };
        const auto y_of = [&](int gy) { return b.y0 + (gy + 0.5) * step; };
        const auto draw = [&](int gx, int gy) {
            float* d = at(gx, gy);
            if (same_length)
            {
                simd::store4(d, trace(pyramid, weights, cx, cy, s.lengths[0], s.shape.reverse, x_of(gx), y_of(gy)));
            }
            else
            {
                for (int c = 0; c < 3; ++c)
                {
                    d[c] =
                        trace(pyramid, weights, cx, cy, s.lengths[c], s.shape.reverse, x_of(gx), y_of(gy))[c];
                }
            }
            d[3] = 0.0f;
        };
        // the share of the way to the centre that the channels' shortest path covers
        double least = std::numeric_limits<double>::max();
        for (const double length : s.lengths)
        {
            least = std::min(least, std::abs(std::min(1.0, -length * s.shape.reverse) - length));
        }
        const double farthest =
            least * std::hypot(std::max(std::abs(b.x0 - cx), std::abs(b.x1 - cx)),
                               std::max(std::abs(b.y0 - cy), std::abs(b.y1 - cy)));
        const int widest = std::max(spacing(farthest) / step, 1);
        parallel::for_range(0, (h + widest - 1) / widest, [&](int begin, int end) {
            for (int j = begin; j < end; ++j)
            {
                for (int gx = 0; gx < w; gx += widest)
                {
                    draw(gx, j * widest);
                }
            }
        });
        // then the pixels between those, halfway along a cubic through four neighbours in a row or a column where the
        // paths are long enough for it
        for (int gap = widest; gap > 1; gap /= 2)
        {
            const int half = gap / 2;
            const auto smooth = [&](int gx, int gy) {
                const double dx = x_of(gx) - cx;
                const double dy = y_of(gy) - cy;
                return spacing(least * std::sqrt((dx * dx) + (dy * dy))) >= gap * step;
            };
            const auto between = [&](float* d, std::ptrdiff_t apart) {
                const simd::f4 near = simd::load4(d - apart) + simd::load4(d + apart);
                const simd::f4 far = simd::load4(d - (3 * apart)) + simd::load4(d + (3 * apart));
                simd::store4(d, (near * (9.0f / 16.0f)) - (far * (1.0f / 16.0f)));
            };
            parallel::for_range(0, (h + gap - 1) / gap, [&](int begin, int end) {
                for (int gy = begin * gap; gy < std::min(end * gap, h); gy += gap)
                {
                    for (int gx = half; gx < w; gx += gap)
                    {
                        if (gx >= 3 * half && gx + (3 * half) < w && smooth(gx, gy))
                        {
                            between(at(gx, gy), static_cast<std::ptrdiff_t>(half) * 4);
                        }
                        else
                        {
                            draw(gx, gy);
                        }
                    }
                }
            });
            parallel::for_range(0, (h - half + gap - 1) / gap, [&](int begin, int end) {
                for (int gy = half + (begin * gap); gy < std::min(half + (end * gap), h); gy += gap)
                {
                    const bool inside = gy >= 3 * half && gy + (3 * half) < h;
                    for (int gx = 0; gx < w; gx += half)
                    {
                        if (inside && smooth(gx, gy))
                        {
                            between(at(gx, gy), half * out.view().stride);
                        }
                        else
                        {
                            draw(gx, gy);
                        }
                    }
                }
            });
        }
        return out;
    }

    buffer expand(const render_args& args, const image& grid, int res_level, const rect& area,
                  const glow::atmosphere& atmosphere, const coloring& c)
    {
        buffer out = buffer::uninitialized(area, 4);
        const image& o = out.view();
        const rect& b = args.src.bounds;
        const double step = static_cast<double>(1 << res_level);
        const auto vec = [](const rgb& k) {
            return simd::f4{static_cast<float>(k[0]), static_cast<float>(k[1]), static_cast<float>(k[2]), 0.0f};
        };
        const simd::f4 shade = vec(c.shade);
        const simd::f4 light = vec(c.light);
        const auto alpha = static_cast<float>(c.alpha);
        glow::each_row(atmosphere, area, args.geometry, [&](int y, const float* air) {
            float* d = o.at(area.x0, y);
            for (int i = 0; i < area.width(); ++i, d += 4)
            {
                const int x = area.x0 + i;
                simd::f4 r{};
                if (step > 1.0)
                {
                    r = sample::bilinear4(grid, (x + 0.5 - b.x0) / step, (y + 0.5 - b.y0) / step, sample::wrap::none);
                }
                else if (b.contains(x, y))
                {
                    r = simd::load4(grid.at(x - b.x0, y - b.y0));
                }
                const simd::f4 lit = r * light;
                const float brightest = std::max(std::max(lit[0], lit[1]), std::max(lit[2], 0.0f));
                simd::store4(d, r * shade * air[i]);
                d[3] = std::min(brightest, 1.0f) * alpha * air[i];
            }
        });
        return out;
    }

    FFX_INLINE simd::f4 over(const simd::f4& a, const simd::f4& b)
    {
        return a + (b * (1.0f - a[3]));
    }

    FFX_INLINE simd::f4 screen(const simd::f4& a, const simd::f4& b)
    {
        const simd::f4 one = simd::f4{} + 1.0f;
        return a + b - (simd::min(a, one) * simd::min(b, one));
    }

    // 1 - screen(1 - a, b) on rgb, keeping a's alpha
    FFX_INLINE simd::f4 darken(const simd::f4& a, const simd::f4& b)
    {
        return simd::with_alpha(1.0f - screen(1.0f - a, b), a);
    }

    void composite(const render_args& args, const image& rays, const image* dark, double dark_amount, double under,
                   double source_opacity, double bg_brightness)
    {
        const auto opacity = static_cast<float>(source_opacity);
        const auto bg_scale = static_cast<float>(bg_brightness);
        const auto under_f = static_cast<float>(under);
        const auto dark_f = static_cast<float>(dark_amount);
        const image* bg = args.background;
        const image& dst = args.dst;

        rows::each(dst.bounds, [&](int y) {
            const float* ray_row = rays.at(dst.bounds.x0, y);
            const float* dark_row = dark != nullptr && dark_f > 0.0f ? dark->at(dst.bounds.x0, y) : nullptr;
            float* d = dst.at(dst.bounds.x0, y);
            const simd::f4 bg_gain{bg_scale, bg_scale, bg_scale, 1.0f};
            const simd::f4 one = simd::f4{} + 1.0f;
            for (int i = 0; i < dst.bounds.width(); ++i, d += 4)
            {
                const int x = dst.bounds.x0 + i;
                const std::ptrdiff_t at = static_cast<std::ptrdiff_t>(i) * 4;
                const simd::f4 src =
                    args.src.bounds.contains(x, y) ? simd::load4(args.src.at(x, y)) * opacity : simd::f4{};
                const simd::f4 back =
                    bg != nullptr && bg->bounds.contains(x, y) ? simd::load4(bg->at(x, y)) * bg_gain : simd::f4{};
                const simd::f4 ray = simd::load4(ray_row + at);
                const simd::f4 comp = bg != nullptr ? over(src, back) : src;

                // light rays: screen over everything, or screen onto the background under the source
                const simd::f4 light_over = screen(comp, ray);
                const simd::f4 light_under = over(src, bg != nullptr ? screen(back, ray) : ray);
                simd::f4 result = light_over + ((light_under - light_over) * under_f);
                if (dark_row != nullptr)
                {
                    const simd::f4 dark_ray = simd::with_alpha(simd::load4(dark_row + at), simd::f4{});
                    const simd::f4 dark_over = darken(comp, dark_ray);
                    const simd::f4 dark_under = over(src, darken(bg != nullptr ? back : one, dark_ray));
                    const simd::f4 full = dark_over + ((dark_under - dark_over) * under_f);
                    // dissolve: clamped, exact at the ends
                    const simd::f4 mixed = dark_f >= 1.0f ? full : result + ((full - result) * dark_f);
                    result = simd::with_alpha(mixed, result);
                }
                simd::store4(d, result);
            }
        });
    }
} // namespace functional_fx_suite::core::rays
