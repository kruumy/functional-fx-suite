#include "effects/halftone.hpp"
#include "core/blur.hpp"
#include "core/color.hpp"
#include "core/halftone.hpp"
#include "core/mask.hpp"
#include "core/memory.hpp"
#include "core/rows.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace functional_fx_suite::effects::halftone
{
    enum class p : std::uint8_t
    {
        dots,
        dots_frequency,
        dots_angle,
        dots_rel_width,
        dots_sharpness,
        dots_lighten,
        smooth_source,
        color1,
        color0,
        dots_shift_x,
        dots_shift_y,
        mask_use,
        blur_mask,
        invert_mask,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    // Dots Angle is in degrees, Dots Shift in dots
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::choice(1, "dots", "Dots", "Black|White"),
        param::scalar(2, "dots_frequency", "Dots Frequency").value(50).range(-UNBOUNDED, UNBOUNDED).slider(1, 200),
        param::scalar(3, "dots_angle", "Dots Angle").value(30).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::scalar(4, "dots_rel_width", "Dots Rel Width").value(1).range(0.01, UNBOUNDED).slider(0.1, 10),
        param::scalar(5, "dots_sharpness", "Dots Sharpness").value(4).range(-0.99, UNBOUNDED).slider(0, 10),
        param::scalar(6, "dots_lighten", "Dots Lighten").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-1, 1),
        param::scalar(7, "smooth_source", "Smooth Source").value(0).range(0, UNBOUNDED).slider(0, 0.2),
        param::color(8, "color1", "Color1").value({1, 1, 1}),
        param::color(9, "color0", "Color0").value({0, 0, 0}),
        param::scalar(10, "dots_shift_x", "Dots Shift X").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-10, 10),
        param::scalar(11, "dots_shift_y", "Dots Shift Y").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-10, 10),
        param::choice(12, "mask_use", "Mask Use", "Luma|Alpha"),
        param::scalar(13, "blur_mask", "Blur Mask").value(0.05).range(0, 1000).slider(0, 2),
        param::toggle(14, "invert_mask", "Invert Mask"),
    };

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::frame& f = args.geometry;
        const core::rect& b = args.src.bounds;
        const core::buffer mono = core::buffer::uninitialized(b, 1);
        const core::image& bw = mono.view();
        core::rows::each(b, [&](int y) {
            const float* s = args.src.at(b.x0, y);
            float* o = bw.at(b.x0, y);
            for (int x = 0; x < b.width(); ++x, s += 4)
            {
                const float inv = s[3] > 0.0f ? 1.0f / s[3] : 0.0f;
                o[x] = core::color::luma(s[0], s[1], s[2]) * inv;
            }
        });

        const double amount = core::blur::amount_px(v.scalar(p::smooth_source), f);
        core::blur::gaussian(bw, amount, amount);

        // dot grid: one dot per two xy units, rotated against Dots Angle
        const double freq = v.scalar(p::dots_frequency);
        const double scale_x = core::XY_PER_FRAME_UNIT * freq / v.scalar(p::dots_rel_width);
        const double scale_y = core::XY_PER_FRAME_UNIT * freq;
        const double shift_x = v.scalar(p::dots_shift_x);
        const double shift_y = -v.scalar(p::dots_shift_y);
        const double angle = -v.scalar(p::dots_angle) * std::numbers::pi / 180.0;
        const double cos_t = std::cos(angle);
        const double sin_t = std::sin(angle);
        const bool white = v.choice(p::dots) == 1;
        const float s1 = v.scalar_f(p::dots_sharpness) + 1.0f;
        const float darken = -v.scalar_f(p::dots_lighten);
        const auto& c0 = v.vec(p::color0);
        const auto& c1 = v.vec(p::color1);

        const core::image& dst = args.dst;
        const core::rect in = core::rows::clear_outside(dst, b);
        core::parallel::for_range(in.y0, in.y1, [&](int y_begin, int y_end) {
            const int n = in.width();
            const core::memory::scratch<float> grad(static_cast<std::size_t>(std::max(n, 0)));
            std::array<float, 3> from{};
            std::array<float, 3> by{};
            for (std::size_t c = 0; c < 3; ++c)
            {
                from[c] = static_cast<float>(c0[c]);
                by[c] = static_cast<float>(c1[c]) - from[c];
            }
            for (int y = y_begin; y < y_end; ++y)
            {
                core::halftone::dot_row((f.to_nx(in.x0 + 0.5) * scale_x) - shift_x, scale_x / f.width,
                                        (f.to_ny(y + 0.5) * scale_y) - shift_y, cos_t, sin_t, grad.data(), n);
                const float* g = grad.data();
                const float* l = bw.at(in.x0, y);
                const float* s = args.src.at(in.x0, y);
                float* d = dst.at(in.x0, y);
                for (int x = 0; x < n; ++x)
                {
                    const float tone = core::color::lerp(-1.0f, 1.0f / s1, l[x] - darken);
                    const float t = std::clamp(((white ? 1.0f - g[x] : g[x]) + tone) * s1, 0.0f, 1.0f);
                    const float a = s[(x * 4) + 3];
                    d[x * 4] = (from[0] + (by[0] * t)) * a;
                    d[(x * 4) + 1] = (from[1] + (by[1] * t)) * a;
                    d[(x * 4) + 2] = (from[2] + (by[2] * t)) * a;
                    d[(x * 4) + 3] = a;
                }
            }
        });

        core::mask::apply(args, core::mask::luma_or_alpha(v.choice(p::mask_use)), v.scalar(p::blur_mask),
                          v.toggle(p::invert_mask));
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_halftone",
            .name = "f_halftone",
            .category = "Functional Stylize",
            .description = "Renders the brightness of the clip as a printed halftone dot screen in two colors.",
            .params = PARAMS,
            .mask_input = "Mask",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::halftone
