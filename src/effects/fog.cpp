#include "effects/fog.hpp"
#include "core/color.hpp"
#include "core/fastmath.hpp"
#include "core/finite.hpp"
#include "core/noise.hpp"
#include "core/rows.hpp"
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

        const core::rect in = core::rows::clear_outside(dst, src.bounds);
        const int w = in.width();
        const std::array<float, 3> tint{static_cast<float>(color[0]), static_cast<float>(color[1]),
                                        static_cast<float>(color[2])};
        core::parallel::for_range(in.y0, in.y1, [&](int y_begin, int y_end) {
            const core::memory::scratch<double> at(static_cast<std::size_t>(w) * 3);
            const core::memory::scratch<float> values(static_cast<std::size_t>(w) * 2);
            double* nx = at.data();
            double* ny = nx + w;
            double* nz = ny + w;
            float* wisps = values.data();
            float* amount = wisps + w;
            for (int y = y_begin; y < y_end; ++y)
            {
                const float* depth = z.at(in.x0, y);
                float* o = dst.at(in.x0, y);
                if (view == show::depth)
                {
                    for (int x = 0; x < w; ++x)
                    {
                        std::fill_n(o + (static_cast<std::ptrdiff_t>(x) * 4), 3, depth[x]);
                        o[(x * 4) + 3] = 1.0f;
                    }
                    continue;
                }
                if (turbulence > 0.0)
                {
                    const double row = (g.to_ny(y + 0.5) - drift_y) / scale;
                    for (int x = 0; x < w; ++x)
                    {
                        nx[x] = (g.to_nx(in.x0 + x + 0.5) - drift_x) / scale;
                        ny[x] = row;
                        nz[x] = evolution + (core::finite_or(depth + x, 0.0f) * DEPTH_CELLS);
                    }
                    constexpr double GAIN = 0.5;
                    core::noise::fbm_3d_many(seed, nx, ny, nz, 0.0, detail, GAIN, wisps, w);
                }
                else
                {
                    std::fill_n(wisps, w, 0.5f);
                }
                for (int x = 0; x < w; ++x)
                {
                    const double d = depth[x];
                    // how far into the fog range this pixel lies; an empty range is a hard cut at Fog Start
                    const double t = span > 0.0 ? std::clamp((d - start) / span, 0.0, 1.0) : (d >= start ? 1.0 : 0.0);
                    amount[x] =
                        static_cast<float>(density * t * std::max(0.0, 1.0 + (turbulence * ((2.0 * wisps[x]) - 1.0))));
                }
                const auto through = static_cast<float>(opacity);
                for (int x = 0; x < w; ++x)
                {
                    const float thickness = amount[x];
                    amount[x] = through * (curve == falloff::linear ? std::min(1.0f, thickness)
                                           : curve == falloff::exponential
                                               ? 1.0f - core::fastmath::exp(-thickness)
                                               : 1.0f - core::fastmath::exp(-thickness * thickness));
                }
                if (view == show::matte)
                {
                    for (int x = 0; x < w; ++x)
                    {
                        std::fill_n(o + (static_cast<std::ptrdiff_t>(x) * 4), 3, amount[x]);
                        o[(x * 4) + 3] = 1.0f;
                    }
                    continue;
                }
                const float* s = src.at(in.x0, y);
                for (int x = 0; x < w; ++x)
                {
                    const float a = s[(x * 4) + 3];
                    for (int c = 0; c < 3; ++c)
                    {
                        o[(x * 4) + c] = core::color::lerp(s[(x * 4) + c], tint[c] * a, amount[x]);
                    }
                    o[(x * 4) + 3] = a;
                }
            }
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
