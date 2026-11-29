#include "effects/melt.hpp"
#include "core/color.hpp"
#include "core/mask.hpp"
#include "core/noise.hpp"
#include "core/parallel.hpp"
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

        // the pixel holding (px, py), edges stretched so drips never pull in empty space
        const auto at = [&](double px, double py) {
            constexpr double LIMIT = 1e8;
            const auto x = static_cast<int>(std::floor(std::clamp(px, -LIMIT, LIMIT)));
            const auto y = static_cast<int>(std::floor(std::clamp(py, -LIMIT, LIMIT)));
            return src.at(std::clamp(x, b.x0, b.x1 - 1), std::clamp(y, b.y0, b.y1 - 1));
        };
        const auto luma = [](const float* px) { return core::color::luma(px[0], px[1], px[2]); };

        core::parallel::for_pixels(dst.bounds, [&](int x, int y) {
            float* d = dst.at(x, y);
            if (!b.contains(x, y))
            {
                std::fill_n(d, 4, 0.0f);
                return;
            }
            const double qx = x + 0.5;
            const double qy = y + 0.5;
            const double u = (((qx - g.cx) * across[0]) + ((qy - g.cy) * across[1])) / drip_px;
            const double along = ((qx - g.cx) * down[0]) + ((qy - g.cy) * down[1]);
            // every drip is a strip of the frame with its own length, which drifts as the noise flows
            const double drip = core::noise::fbm_2d(seed, u, z, detail);
            const double weight = std::clamp(1.0 + (luma_weight * ((2.0 * luma(src.at(x, y))) - 1.0)), 0.0, 2.0);
            const double len = amount * (1.0 - variation + (variation * drip)) * weight;
            // a drip sways as far as it runs, so short drips and Amount 0 stay put
            const double sway =
                (amount > 0.0 ? wobble * len / amount : 0.0) *
                std::sin(2.0 * std::numbers::pi * ((waves * along) + core::noise::value_2d(phase_seed, u, z)));
            const auto sample = [&](double t) {
                return at(qx - (len * t * down[0]) + (sway * t * across[0]),
                          qy - (len * t * down[1]) + (sway * t * across[1]));
            };
            if (kind == mode::shift)
            {
                std::copy_n(sample(1.0), 4, d);
                return;
            }
            // the brightest or darkest pixel up the drip, so highlights or shadows run down like wax or ink
            const int steps = std::clamp(static_cast<int>(std::ceil(len)), 1, MAX_SAMPLES);
            const float sign = kind == mode::brightest ? 1.0f : -1.0f;
            const float* best = src.at(x, y);
            for (int k = 1; k <= steps; ++k)
            {
                const float* c = sample(static_cast<double>(k) / steps);
                best = sign * luma(c) > sign * luma(best) ? c : best;
            }
            std::copy_n(best, 4, d);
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
