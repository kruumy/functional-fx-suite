#include "effects/dither.hpp"
#include "core/color.hpp"
#include "core/finite.hpp"
#include "core/mask.hpp"
#include "core/mip.hpp"
#include "core/parallel.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace functional_fx_suite::effects::dither
{
    enum class p : std::uint8_t
    {
        method,
        levels,
        amount,
        pixel_size,
        monochrome,
        mask_use,
        blur_mask,
        invert_mask,
        count
    };

    using core::param;

    // Levels is per channel, Pixel Size in frame widths (at least one pixel, at most the frame, so it fits an int)
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::choice(1, "method", "Method", "Ordered|Diffusion"),
        param::scalar(2, "levels", "Levels").value(2).range(2, 256).slider(2, 16).digits(0),
        param::scalar(3, "amount", "Amount").value(1).range(0, 1),
        param::scalar(4, "pixel_size", "Pixel Size").value(0.002).range(0, 1).slider(0, 0.02).digits(4),
        param::toggle(5, "monochrome", "Monochrome"),
        param::choice(6, "mask_use", "Mask Use", "Luma|Alpha"),
        param::scalar(7, "blur_mask", "Blur Mask").value(0.05).range(0, 1000).slider(0, 2),
        param::toggle(8, "invert_mask", "Invert Mask"),
    };

    enum class method : std::uint8_t
    {
        ordered,
        diffusion
    };

    // the 8x8 Bayer matrix entry at (x, y), 0..63: the bits of x xor y and y interleaved, reversed
    static constexpr int bayer(int x, int y)
    {
        int v = 0;
        for (int bit = 0; bit < 3; ++bit)
        {
            const int xb = (x >> bit) & 1;
            const int yb = (y >> bit) & 1;
            v = (v << 2) | ((xb ^ yb) << 1) | yb;
        }
        return v;
    }

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::rect& b = args.src.bounds;
        const int k = std::max(1, static_cast<int>(std::lround(args.geometry.to_px(v.scalar(p::pixel_size)))));
        const auto steps = static_cast<float>(v.whole(p::levels) - 1);
        const auto amount = v.scalar_f(p::amount);
        const bool mono = v.toggle(p::monochrome);

        // the grid is pinned to the frame centre, so it holds still when the source bounds change
        const int ox = static_cast<int>(std::floor(args.geometry.cx));
        const int oy = static_cast<int>(std::floor(args.geometry.cy));
        const auto cell = [k](int p, int origin) {
            return static_cast<int>(std::floor(static_cast<double>(p - origin) / k));
        };
        const core::buffer cells = core::box_mean(args.src, k, ox, oy);
        const core::image& c = cells.view();
        core::parallel::for_pixels(c.bounds, [&](int i, int j) {
            float* q = c.at(i, j);
            const float inv = q[3] > 0.0f ? 1.0f / q[3] : 0.0f;
            std::transform(q, q + 3, q, [inv](float x) { return std::clamp(x * inv, 0.0f, 1.0f); });
            if (mono)
            {
                std::fill_n(q, 3, core::color::luma(q[0], q[1], q[2]));
            }
        });
        // the output levels, divided once here: dividing per channel lets fast-math builds (gcc -ffast-math) vectorize
        // it as an approximate reciprocal, so level 1 of 1 came out as 0.99999994
        std::vector<float> level(static_cast<std::size_t>(steps) + 1);
        for (std::size_t n = 0; n < level.size(); ++n)
        {
            level[n] = static_cast<float>(static_cast<double>(n) / static_cast<double>(steps));
        }
        // NaN (a NaN source pixel, or color over a denormal alpha) takes level 0 rather than an undefined index;
        // core::finite, as fast-math builds fold a NaN compare away
        const auto quantize = [&](float x) {
            const float n = core::finite(x) ? std::clamp(std::round(x * steps), 0.0f, steps) : 0.0f;
            return level[static_cast<std::size_t>(n)];
        };

        if (static_cast<method>(v.choice(p::method)) == method::ordered)
        {
            core::parallel::for_pixels(c.bounds, [&](int i, int j) {
                const float t = amount * ((static_cast<float>(bayer(i & 7, j & 7)) + 0.5f) / 64.0f - 0.5f);
                float* q = c.at(i, j);
                std::transform(q, q + 3, q, [&](float x) { return quantize(x + (t / steps)); });
            });
        }
        else
        {
            // Floyd-Steinberg
            const core::rect& cb = c.bounds;
            const auto spread = [&](int i, int j, const std::array<float, 3>& err, float weight) {
                if (cb.contains(i, j))
                {
                    float* q = c.at(i, j);
                    for (std::size_t ch = 0; ch < 3; ++ch)
                    {
                        q[ch] += err[ch] * weight;
                    }
                }
            };
            for (int j = cb.y0; j < cb.y1; ++j)
            {
                for (int i = cb.x0; i < cb.x1; ++i)
                {
                    float* q = c.at(i, j);
                    std::array<float, 3> err{};
                    for (std::size_t ch = 0; ch < 3; ++ch)
                    {
                        const float r = quantize(q[ch]);
                        err[ch] = amount * (q[ch] - r);
                        q[ch] = r;
                    }
                    spread(i + 1, j, err, 7.0f / 16.0f);
                    spread(i - 1, j + 1, err, 3.0f / 16.0f);
                    spread(i, j + 1, err, 5.0f / 16.0f);
                    spread(i + 1, j + 1, err, 1.0f / 16.0f);
                }
            }
        }

        // the cells keep the clip's own alpha, so its edges stay as they were
        const core::image& dst = args.dst;
        core::parallel::for_pixels(dst.bounds, [&](int x, int y) {
            float* d = dst.at(x, y);
            if (!b.contains(x, y))
            {
                std::fill_n(d, 4, 0.0f);
                return;
            }
            const float a = args.src.at(x, y)[3];
            const float* q = c.at(cell(x, ox), cell(y, oy));
            std::transform(q, q + 3, d, [a](float s) { return s * a; });
            d[3] = a;
        });

        core::mask::apply(args, core::mask::luma_or_alpha(v.choice(p::mask_use)), v.scalar(p::blur_mask),
                          v.toggle(p::invert_mask));
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_dither",
            .name = "f_dither",
            .category = "Functional Stylize",
            .description = "Cuts the clip down to a few colors and fakes the shades between them with dot patterns.",
            .params = PARAMS,
            .mask_input = "Mask",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::dither
