#include "effects/melt.hpp"
#include "core/color.hpp"
#include "core/fastmath.hpp"
#include "core/finite.hpp"
#include "core/mask.hpp"
#include "core/noise.hpp"
#include "core/rows.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace functional_fx_suite::effects::melt
{
    enum class p : std::uint8_t
    {
        amount,
        direction,
        mode,
        drip_width,
        variation,
        detail,
        luma_weight,
        flow_speed,
        wobble,
        wobble_frequency,
        seed,
        mask_use,
        blur_mask,
        invert_mask,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;
    // samples along a drip for Brightest and Darkest, so long drips stay affordable
    static constexpr int MAX_SAMPLES = 64;

    // Amount, Drip Width and Wobble are in frame widths, Direction 0 runs down, Wobble Frequency is per frame width
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "amount", "Amount").value(0.1).range(0, 1).slider(0, 0.5).digits(4),
        param::scalar(2, "direction", "Direction").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::choice(3, "mode", "Mode", "Shift|Brightest|Darkest").value(1),
        param::scalar(4, "drip_width", "Drip Width").value(0.02).range(0.001, 1).slider(0.002, 0.1).digits(4),
        param::scalar(5, "variation", "Variation").value(0.8).range(0, 1),
        param::scalar(6, "detail", "Detail").value(3).range(1, 6).digits(0),
        param::scalar(7, "luma_weight", "Luma Weight").value(0.5).range(-1, 1),
        param::scalar(8, "flow_speed", "Flow Speed").value(0.5).range(-UNBOUNDED, UNBOUNDED).slider(-2, 2),
        param::scalar(9, "wobble", "Wobble").value(0).range(0, 1).slider(0, 0.02).digits(4),
        param::scalar(10, "wobble_frequency", "Wobble Frequency").value(20).range(0, 1000).slider(0, 100),
        param::scalar(11, "seed", "Seed").value(0).range(0, UNBOUNDED).slider(0, 10),
        param::choice(12, "mask_use", "Mask Use", "Luma|Alpha"),
        param::scalar(13, "blur_mask", "Blur Mask").value(0.05).range(0, 1000).slider(0, 2),
        param::toggle(14, "invert_mask", "Invert Mask"),
    };

    enum class mode : std::uint8_t
    {
        shift,
        brightest,
        darkest
    };

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::frame& g = args.geometry;
        const core::image& src = args.src;
        const core::image& dst = args.dst;
        const core::rect& b = src.bounds;
        const double amount = g.to_px(v.scalar(p::amount));
        const double a = v.scalar(p::direction) * std::numbers::pi / 180.0;
        // along the drip and across it, in pixels (y down)
        const std::array<double, 2> down{-std::sin(a), std::cos(a)};
        const std::array<double, 2> across{std::cos(a), std::sin(a)};
        const auto kind = static_cast<mode>(v.choice(p::mode));
        const double drip_px = g.to_px(v.scalar(p::drip_width));
        const double variation = v.scalar(p::variation);
        const int detail = v.whole(p::detail);
        const double luma_weight = v.scalar(p::luma_weight);
        const double z = args.time * v.scalar(p::flow_speed);
        const double wobble = g.to_px(v.scalar(p::wobble));
        const double waves = v.scalar(p::wobble_frequency) / g.width;
        const std::uint32_t seed = core::noise::seed_bits(v.scalar(p::seed));
        const std::uint32_t phase_seed = core::noise::hash(seed);

        const int sw = b.width();
        const int sh = b.height();
        const core::rect in = core::rows::clear_outside(dst, b);
        const int w = in.width();
        // what drips are picked by, where the largest wins
        const core::buffer lumas = core::buffer::uninitialized(b, 1);
        const float sign = kind == mode::darkest ? -1.0f : 1.0f;
        core::rows::each(b, [&](int y) {
            const float* s = src.at(b.x0, y);
            float* l = lumas.view().at(b.x0, y);
            for (int x = 0; x < sw; ++x)
            {
                l[x] = sign * core::color::luma(s[x * 4], s[(x * 4) + 1], s[(x * 4) + 2]);
            }
            // drip lengths come from these and index the frame, so NaN and infinity must not pass; they never win
            constexpr float LIMIT = 1e30f;
            for (int x = 0; x < sw; ++x)
            {
                l[x] = std::clamp(core::finite_or(l + x, -LIMIT), -LIMIT, LIMIT);
            }
        });
        core::parallel::for_range(in.y0, in.y1, [&](int y_begin, int y_end) {
            core::noise::row_noise cache;
            const core::memory::scratch<float> work(static_cast<std::size_t>(w) * 4);
            float* drip = work.data();
            float* phase = drip + w;
            float* far_x = phase + w;
            float* far_y = far_x + w;
            const auto weight = static_cast<float>(luma_weight);
            const auto vary = static_cast<float>(variation);
            const auto longest = static_cast<float>(amount);
            // drips too short to see don't sway: dividing by a vanishing Amount would overflow to infinity
            constexpr double SHORTEST = 1e-6;
            const auto sway_per_px = static_cast<float>(amount > SHORTEST ? wobble / amount : 0.0);
            const std::array<float, 2> dn{static_cast<float>(down[0]), static_cast<float>(down[1])};
            const std::array<float, 2> ac{static_cast<float>(across[0]), static_cast<float>(across[1])};
            const float* plane = lumas.view().data;
            const auto last_x = static_cast<float>(sw - 1);
            const auto last_y = static_cast<float>(sh - 1);
            for (int y = y_begin; y < y_end; ++y)
            {
                const double qx = in.x0 + 0.5 - g.cx;
                const double qy = y + 0.5 - g.cy;
                const double u = ((qx * across[0]) + (qy * across[1])) / drip_px;
                const double along = (qx * down[0]) + (qy * down[1]);
                // every drip is a strip of the frame with its own length, which drifts as the noise flows
                cache.fbm_2d(seed, u, across[0] / drip_px, z, detail, drip, w);
                cache.fbm_2d(phase_seed, u, across[0] / drip_px, z, 1, phase, w);
                const float* own = lumas.view().at(in.x0, y);
                // where each drip ends, relative to its pixel; samples up the drip lie on the line between
                for (int x = 0; x < w; ++x)
                {
                    const float heavy = std::clamp(1.0f + (weight * ((2.0f * sign * own[x]) - 1.0f)), 0.0f, 2.0f);
                    const float len = longest * (1.0f - vary + (vary * drip[x])) * heavy;
                    // a drip sways as far as it runs, so short drips and Amount 0 stay put
                    const float sway =
                        sway_per_px * len *
                        core::fastmath::sin_turns((waves * (along + (down[0] * x))) + static_cast<double>(phase[x]));
                    far_x[x] = (sway * ac[0]) - (len * dn[0]);
                    far_y[x] = (sway * ac[1]) - (len * dn[1]);
                    phase[x] = len;
                }
                const auto from_x = static_cast<float>(in.x0 - b.x0);
                const auto from_y = static_cast<float>(y - b.y0);
                // the source pixel at a share t of the drip, edges stretched so drips never pull in empty space
                const auto pixel_at = [&](int x, float t) {
                    const float ox = std::floor((far_x[x] * t) + 0.5f);
                    const float oy = std::floor((far_y[x] * t) + 0.5f);
                    const float px = std::clamp(from_x + static_cast<float>(x) + ox, 0.0f, last_x);
                    const float py = std::clamp(from_y + oy, 0.0f, last_y);
                    return (static_cast<int>(py) * sw) + static_cast<int>(px);
                };
                constexpr int BATCH = 16;
                float* d = dst.at(in.x0, y);
                for (int first = 0; first < w; first += BATCH)
                {
                    const int n = std::min(BATCH, w - first);
                    alignas(64) std::array<int, BATCH> best{};
                    if (kind == mode::shift)
                    {
                        for (int i = 0; i < n; ++i)
                        {
                            best[i] = pixel_at(first + i, 1.0f);
                        }
                    }
                    else
                    {
                        // the brightest or darkest pixel up the drip, so highlights or shadows run down like wax or ink
                        alignas(64) std::array<float, BATCH> top{};
                        alignas(64) std::array<float, BATCH> steps{};
                        float most = 1.0f;
                        for (int i = 0; i < n; ++i)
                        {
                            best[i] = ((y - b.y0) * sw) + (in.x0 - b.x0) + first + i;
                            top[i] = own[first + i];
                            steps[i] = std::clamp(std::ceil(phase[first + i]), 1.0f, static_cast<float>(MAX_SAMPLES));
                            most = std::max(most, steps[i]);
                        }
                        for (float k = 1.0f; k <= most; k += 1.0f)
                        {
                            for (int i = 0; i < n; ++i)
                            {
                                const int at = pixel_at(first + i, std::min(k / steps[i], 1.0f));
                                const float l = plane[at];
                                best[i] = l > top[i] ? at : best[i];
                                top[i] = std::max(l, top[i]);
                            }
                        }
                    }
                    for (int i = 0; i < n; ++i)
                    {
                        const float* s =
                            src.data + ((best[i] / sw) * src.stride) + (static_cast<std::ptrdiff_t>(best[i] % sw) * 4);
                        core::simd::store4(d + (static_cast<std::ptrdiff_t>(first + i) * 4), core::simd::load4(s));
                    }
                }
            }
        });

        core::mask::apply(args, core::mask::luma_or_alpha(v.choice(p::mask_use)), v.scalar(p::blur_mask),
                          v.toggle(p::invert_mask));
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_melt",
            .name = "f_melt",
            .category = "Functional Distort",
            .description = "Runs the clip down in drips of shifting length, the highlights or shadows smearing like "
                           "wax or ink.",
            .params = PARAMS,
            .mask_input = "Mask",
            .background_input = "",
            .time_varying = true,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::melt
