#include "effects/fog.hpp"
#include "core/color.hpp"
#include "core/noise.hpp"
#include "core/parallel.hpp"
#include "core/zdepth.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace functional_fx_suite::effects::fog
{
    enum class p : std::uint8_t
    {
        density,
        falloff,
        fog_start,
        fog_end,
        opacity,
        fog_color,
        turbulence,
        scale,
        detail,
        evolution,
        wind_direction,
        wind_speed,
        seed,
        z_buffer_type,
        zbuffer_use,
        show,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    // Fog Start and Fog End are depths (0 near, 1 far); Scale and Wind Speed are in frame widths (per second for the
    // wind), Wind Direction in degrees counter-clockwise, Evolution in noise changes per second
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "density", "Density").value(2).range(0, UNBOUNDED).slider(0, 10),
        param::choice(2, "falloff", "Falloff", "Linear|Exponential|Exponential Squared").value(1),
        param::scalar(3, "fog_start", "Fog Start").value(0).range(-UNBOUNDED, UNBOUNDED).slider(0, 1),
        param::scalar(4, "fog_end", "Fog End").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 1),
        param::scalar(5, "opacity", "Opacity").value(1).range(0, 1),
        param::color(6, "fog_color", "Fog Color").value({0.75, 0.78, 0.82}),
        param::scalar(7, "turbulence", "Turbulence").value(0.5).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(8, "scale", "Scale").value(0.2).range(0.001, UNBOUNDED).slider(0.01, 1),
        param::scalar(9, "detail", "Detail").value(4).range(1, 8).digits(0),
        param::scalar(10, "evolution", "Evolution").value(0.2).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::scalar(11, "wind_direction", "Wind Direction").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::scalar(12, "wind_speed", "Wind Speed").value(0.03).range(-UNBOUNDED, UNBOUNDED).slider(0, 0.5),
        param::scalar(13, "seed", "Seed").value(0).range(0, UNBOUNDED).slider(0, 10),
        param::choice(14, "z_buffer_type", "Z Buffer Type", "Black is Near|White is Near").value(1),
        param::choice(15, "zbuffer_use", "ZBuffer Use", "Luma|Alpha"),
        param::choice(16, "show", "Show", "Result|Depth|Fog Matte"),
    };

    enum class falloff : std::uint8_t
    {
        linear,
        exponential,
        exponential_squared
    };

    enum class show : std::uint8_t
    {
        result,
        depth,
        matte
    };

    // noise cells per unit of depth, so fog in front of an edge swirls apart from the fog behind it
    static constexpr double DEPTH_CELLS = 2.0;

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::buffer zb =
            core::zdepth::depth(args, v.choice(p::z_buffer_type) == 1, v.choice(p::zbuffer_use) == 1);
        const core::image& z = zb.view();
        const double density = v.scalar(p::density);
        const auto curve = static_cast<falloff>(v.choice(p::falloff));
        const double start = v.scalar(p::fog_start);
        const double span = v.scalar(p::fog_end) - start;
        const double opacity = v.scalar(p::opacity);
        const std::array<double, 3> color = v.vec(p::fog_color);
        const double turbulence = v.scalar(p::turbulence);
        const double scale = v.scalar(p::scale);
        const int detail = v.whole(p::detail);
        const double evolution = v.scalar(p::evolution) * args.time;
        const double wind_angle = v.scalar(p::wind_direction) * std::numbers::pi / 180.0;
        const double wind = v.scalar(p::wind_speed) * args.time;
        const double drift_x = wind * std::cos(wind_angle);
        const double drift_y = wind * std::sin(wind_angle);
        const std::uint32_t seed = core::noise::seed_bits(v.scalar(p::seed));
        const auto view = static_cast<show>(v.choice(p::show));
        const core::frame& g = args.geometry;
        const core::image& src = args.src;
        const core::image& dst = args.dst;

        core::parallel::for_pixels(dst.bounds, [&](int x, int y) {
            float* o = dst.at(x, y);
            if (!src.bounds.contains(x, y))
            {
                std::fill_n(o, 4, 0.0f);
                return;
            }
            const double d = *z.at(x, y);
            if (view == show::depth)
            {
                std::fill_n(o, 3, static_cast<float>(d));
                o[3] = 1.0f;
                return;
            }
            // how far into the fog range this pixel lies; an empty range is a hard cut at Fog Start
            const double t = span > 0.0 ? std::clamp((d - start) / span, 0.0, 1.0) : (d >= start ? 1.0 : 0.0);
            // each worker thread keeps its own cache; it only holds hashes, so a stale one just misses
            thread_local core::noise::cached_fbm_3d cache;
            constexpr double GAIN = 0.5;
            const double wisps = turbulence > 0.0 ? cache.at(seed, (g.to_nx(x + 0.5) - drift_x) / scale,
                                                             (g.to_ny(y + 0.5) - drift_y) / scale,
                                                             evolution + (d * DEPTH_CELLS), detail, GAIN)
                                                  : 0.5;
            const double thickness = density * t * std::max(0.0, 1.0 + (turbulence * ((2.0 * wisps) - 1.0)));
            const double amount = opacity * (curve == falloff::linear        ? std::min(1.0, thickness)
                                             : curve == falloff::exponential ? 1.0 - std::exp(-thickness)
                                                                             : 1.0 - std::exp(-thickness * thickness));
            const auto f = static_cast<float>(amount);
            if (view == show::matte)
            {
                std::fill_n(o, 3, f);
                o[3] = 1.0f;
                return;
            }
            const float* s = src.at(x, y);
            for (int c = 0; c < 3; ++c)
            {
                o[c] = core::color::lerp(s[c], static_cast<float>(color[c]) * s[3], f);
            }
            o[3] = s[3];
        });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_fog",
            .name = "f_fog",
            .category = "Functional Lighting",
            .description = "Fills the clip with drifting fog that thickens with distance, read from a depth map layer.",
            .params = PARAMS,
            .mask_input = "",
            .background_input = "Depth Map",
            .time_varying = true,
            .reads_outside = false,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::fog
