#include "core/rays.hpp"
#include "core/color.hpp"
#include "core/fastmath.hpp"
#include "core/mip.hpp"
#include "core/noise.hpp"
#include "core/parallel.hpp"
#include "core/sample.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <cmath>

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

    float shimmer::at(double nx, double ny) const
    {
        const double n = noise::value_2d(seed, (nx + x) * freq, (ny + y) * freq);
        return static_cast<float>(1.0 + amp * 0.5 - amp * n);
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
        parallel::for_range(0, grid.y1, [&](int y_begin, int y_end) {
            for (int gy = y_begin; gy < y_end; ++gy)
            {
                const double y = b.y0 + (gy + 0.5) * step;
                float* d = out.view().at(0, gy);
                for (int gx = 0; gx < grid.x1; ++gx, d += 4)
                {
                    const double x = b.x0 + (gx + 0.5) * step;
                    if (same_length)
                    {
                        simd::store4(d, trace(pyramid, weights, cx, cy, s.lengths[0], s.shape.reverse, x, y));
                        d[3] = 0.0f;
                        continue;
                    }
                    for (int c = 0; c < 3; ++c)
                    {
                        d[c] = trace(pyramid, weights, cx, cy, s.lengths[c], s.shape.reverse, x, y)[c];
                    }
                    d[3] = 0.0f;
                }
            }
        });
        return out;
    }

    static sample::pixel over(const sample::pixel& a, const sample::pixel& b)
    {
        sample::pixel r{};
        for (int c = 0; c < 4; ++c)
        {
            r[c] = a[c] + b[c] * (1.0f - a[3]);
        }
        return r;
    }

    static sample::pixel screen(const sample::pixel& a, const sample::pixel& b)
    {
        sample::pixel r{};
        for (int c = 0; c < 4; ++c)
        {
            r[c] = color::screen(a[c], b[c]);
        }
        return r;
    }

    // 1 - screen(1 - a, b) on rgb, keeping a's alpha
    static sample::pixel darken(const sample::pixel& a, const sample::pixel& b)
    {
        sample::pixel r = a;
        for (int c = 0; c < 3; ++c)
        {
            r[c] = 1.0f - color::screen(1.0f - a[c], b[c]);
        }
        return r;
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

        parallel::for_range(dst.bounds.y0, dst.bounds.y1, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                for (int x = dst.bounds.x0; x < dst.bounds.x1; ++x)
                {
                    sample::pixel src{};
                    if (args.src.bounds.contains(x, y))
                    {
                        const float* sp = args.src.at(x, y);
                        std::ranges::transform(sp, sp + 4, src.begin(), [&](float c) { return c * opacity; });
                    }
                    sample::pixel back{};
                    if (bg != nullptr && bg->bounds.contains(x, y))
                    {
                        const float* bp = bg->at(x, y);
                        back = {bp[0] * bg_scale, bp[1] * bg_scale, bp[2] * bg_scale, bp[3]};
                    }
                    const float* rp = rays.at(x, y);
                    const sample::pixel ray{rp[0], rp[1], rp[2], rp[3]};
                    const sample::pixel comp = bg != nullptr ? over(src, back) : src;

                    // light rays: screen over everything, or screen onto the background under the source
                    const sample::pixel light_over = screen(comp, ray);
                    const sample::pixel light_under = bg != nullptr ? over(src, screen(back, ray)) : over(src, ray);
                    sample::pixel result{};
                    for (int c = 0; c < 4; ++c)
                    {
                        result[c] = color::lerp(light_over[c], light_under[c], under_f);
                    }
                    if (dark != nullptr && dark_f > 0.0f)
                    {
                        const float* dp = dark->at(x, y);
                        const sample::pixel dark_ray{dp[0], dp[1], dp[2], 0.0f};
                        const sample::pixel opaque_one{1.0f, 1.0f, 1.0f, 1.0f};
                        const sample::pixel dark_over = darken(comp, dark_ray);
                        const sample::pixel dark_under =
                            bg != nullptr ? over(src, darken(back, dark_ray)) : over(src, darken(opaque_one, dark_ray));
                        for (int c = 0; c < 3; ++c)
                        {
                            const float d = color::lerp(dark_over[c], dark_under[c], under_f);
                            // dissolve: clamped, exact at the ends
                            result[c] = dark_f >= 1.0f ? d : color::lerp(result[c], d, dark_f);
                        }
                    }
                    std::copy(result.begin(), result.end(), dst.at(x, y));
                }
            }
        });
    }
} // namespace functional_fx_suite::core::rays
