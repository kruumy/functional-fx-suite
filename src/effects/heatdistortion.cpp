#include "effects/heatdistortion.hpp"
#include "core/blur.hpp"
#include "core/mask.hpp"
#include "core/noise.hpp"
#include "core/warp.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace functional_fx_suite::effects::heatdistortion
{
    enum class p : std::uint8_t
    {
        distortion,
        diffusion,
        diffusion_bias,
        scale,
        rel_height,
        detail,
        rotation,
        speed,
        wind_direction,
        wind_speed,
        seed,
        wrap,
        filter,
        blur_matte,
        invert_matte,
        matte_use,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    // Diffusion blurs where the distortion is strong, as a blur width; Diffusion Bias adds to how much of the frame
    // it reaches. Distortion, Scale and Wind Speed are in frame widths (per second for the wind); angles in degrees,
    // counter-clockwise; Speed is noise changes per second
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(2, "distortion", "Distortion").value(0.006).range(-UNBOUNDED, UNBOUNDED).slider(0, 0.05),
        param::scalar(16, "diffusion", "Diffusion").value(0.05).range(0, 1000).slider(0, 0.3),
        param::scalar(17, "diffusion_bias", "Diffusion Bias").value(0).range(-1, 1),
        param::scalar(3, "scale", "Scale").value(0.05).range(0.001, UNBOUNDED).slider(0.005, 0.5),
        param::scalar(4, "rel_height", "Rel Height").value(2).range(0.01, UNBOUNDED).slider(0.1, 10),
        param::scalar(5, "detail", "Detail").value(3).range(1, 8).digits(0),
        param::scalar(6, "rotation", "Rotation").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::scalar(7, "speed", "Speed").value(2).range(-UNBOUNDED, UNBOUNDED).slider(0, 10),
        param::scalar(8, "wind_direction", "Wind Direction").value(90).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::scalar(9, "wind_speed", "Wind Speed").value(0.05).range(-UNBOUNDED, UNBOUNDED).slider(0, 0.5),
        param::scalar(10, "seed", "Seed").value(0.31).range(-UNBOUNDED, UNBOUNDED).slider(0, 1),
        param::choice(11, "wrap", "Wrap", "No|Tile|Reflect").value(2),
        param::toggle(12, "filter", "Filter").value(1),
        param::scalar(13, "blur_matte", "Blur Matte").value(0).range(0, 1000).slider(0, 2),
        param::toggle(14, "invert_matte", "Invert Matte"),
        param::choice(15, "matte_use", "Matte Use", "Luma|Alpha"),
    };

    using core::warp::vec2;

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const double scale = v.scalar(p::scale);
        const double rel_height = v.scalar(p::rel_height);
        // Rotation's cos and sin, once rather than per pixel
        const double angle = v.scalar(p::rotation) * std::numbers::pi / 180.0;
        const double cos_a = std::cos(angle);
        const double sin_a = std::sin(angle);
        const double wind_angle = v.scalar(p::wind_direction) * std::numbers::pi / 180.0;
        const double wind = v.scalar(p::wind_speed) * args.time;
        const vec2 drift{wind * std::cos(wind_angle), wind * std::sin(wind_angle)};
        const std::uint32_t seed = core::noise::seed_bits(v.scalar(p::seed));
        const int octaves = v.whole(p::detail);
        const double z = v.scalar(p::speed) * args.time;
        const double amount = v.scalar(p::distortion) * core::XY_PER_FRAME_UNIT;
        const core::buffer matte = core::mask::build(args, core::mask::luma_or_alpha(v.choice(p::matte_use)),
                                                     v.scalar(p::blur_matte), v.toggle(p::invert_matte));

        const double diffusion = core::blur::amount_px(v.scalar(p::diffusion), args.geometry);
        const double bias = v.scalar(p::diffusion_bias);
        // how much of the blurred frame each pixel reads, filled alongside the field
        const core::buffer blend = diffusion > 0.0
                                       ? core::buffer::uninitialized(core::rect{args.dst.bounds.x0, args.dst.bounds.y0,
                                                                 args.dst.bounds.x1 + 1, args.dst.bounds.y1 + 1},
                                                      1)
                                       : core::buffer{};
        const core::image& bl = blend.view();

        const core::frame& g = args.geometry;
        const core::rect area{args.dst.bounds.x0, args.dst.bounds.y0, args.dst.bounds.x1 + 1, args.dst.bounds.y1 + 1};
        const core::buffer warp = core::buffer::uninitialized(area, 2);
        const int w = area.width();
        core::parallel::for_range(area.y0, area.y1, [&](int y_begin, int y_end) {
            const core::memory::scratch<double> at(static_cast<std::size_t>(w) * 2);
            const core::memory::scratch<float> values(static_cast<std::size_t>(w) * 2);
            double* nx = at.data();
            double* ny = nx + w;
            float* rx = values.data();
            float* ry = rx + w;
            // pixels per unit of noise, turned back into the frame
            const auto cs = static_cast<float>(cos_a * amount / core::XY_PER_FRAME_UNIT * g.width);
            const auto sn = static_cast<float>(sin_a * amount / core::XY_PER_FRAME_UNIT * g.width);
            const auto level = static_cast<float>(bias);
            for (int y = y_begin; y < y_end; ++y)
            {
                // the pattern drifts with the wind, turned by Rotation and stretched by Rel Height
                const double uy = g.to_ny(y + 0.5) - drift[1];
                for (int x = 0; x < w; ++x)
                {
                    const double ux = g.to_nx(area.x0 + x + 0.5) - drift[0];
                    nx[x] = ((cos_a * ux) + (sin_a * uy)) / scale;
                    ny[x] = ((cos_a * uy) - (sin_a * ux)) / (scale * rel_height);
                }
                // two noises, one per axis
                constexpr double GAIN = 0.5;
                constexpr std::uint32_t OTHER_AXIS = 101;
                core::noise::fbm_3d_many(seed, nx, ny, nullptr, z, octaves, GAIN, rx, w);
                core::noise::fbm_3d_many(seed + OTHER_AXIS, nx, ny, nullptr, z, octaves, GAIN, ry, w);
                float* q = warp.view().at(area.x0, y);
                float* mix = bl.data != nullptr ? bl.at(area.x0, y) : nullptr;
                for (int x = 0; x < w; ++x)
                {
                    const float a = (2.0f * rx[x]) - 1.0f;
                    const float b = (2.0f * ry[x]) - 1.0f;
                    const float m =
                        matte.view().data != nullptr ? core::warp::matte(matte.view(), area.x0 + x, y) : 1.0f;
                    if (mix != nullptr)
                    {
                        mix[x] = std::clamp((2.0f * core::fastmath::hypot(a, b)) + level, 0.0f, 1.0f) * m;
                    }
                    q[x * 2] = static_cast<float>(area.x0 + x + 0.5 + (((cs * a) - (sn * b)) * m));
                    q[(x * 2) + 1] = static_cast<float>(y + 0.5 - (((sn * a) + (cs * b)) * m));
                }
            }
        });
        const auto wrap = static_cast<core::sample::wrap>(v.choice(p::wrap));
        const core::warp::source src(args.src, wrap, v.toggle(p::filter));
        if (diffusion <= 0.0)
        {
            core::warp::apply(args, warp.view(), src);
            return;
        }
        // a variable blur as a mix of the sharp lookup and the same lookup into one blurred copy
        const core::buffer blurred = core::buffer::copy_of(args.src);
        core::blur::gaussian(blurred.view(), diffusion, diffusion, core::blur::edge::reflect);
        const core::image& dst = args.dst;
        core::parallel::for_range(dst.bounds.y0, dst.bounds.y1, [&](int y_begin, int y_end) {
            const core::warp::field_rows rows{&warp.view()};
            core::warp::row_walk<core::warp::field_rows> walk(rows, dst.bounds.width(), src.filtered());
            for (int y = y_begin; y < y_end; ++y)
            {
                walk.go(y);
                src.lookups(walk.x(), walk.y(), walk.footprints(), dst.bounds.width(), dst.at(dst.bounds.x0, y));
                for (int x = dst.bounds.x0; x < dst.bounds.x1; ++x)
                {
                    const int i = x - dst.bounds.x0;
                    const float w = *bl.at(x, y);
                    if (w > 0.0f)
                    {
                        float* d = dst.at(x, y);
                        const core::simd::f4 px = core::simd::load4(d);
                        const core::simd::f4 soft =
                            core::sample::bilinear4(blurred.view(), walk.x()[i], walk.y()[i], wrap);
                        core::simd::store4(d, px + ((soft - px) * w));
                    }
                }
            }
        });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_heatdistortion",
            .name = "f_heatdistortion",
            .category = "Functional Distort",
            .description = "Ripples and softens the clip with drifting noise, like rising heat haze.",
            .params = PARAMS,
            .mask_input = "Matte",
            .background_input = "",
            .time_varying = true,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::heatdistortion
