#include "effects/glowaura.hpp"
#include "core/color.hpp"
#include "core/edges.hpp"
#include "core/fastmath.hpp"
#include "core/glow.hpp"
#include "core/mask.hpp"
#include "core/rows.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace functional_fx_suite::effects::glowaura
{
    enum class p : std::uint8_t
    {
        brightness,
        color,
        outer_brightness,
        glow_saturation,
        threshold,
        threshold_add_color,
        glow_width,
        subpixel,
        frequency,
        frequency_red,
        frequency_green,
        frequency_blue,
        phase,
        phase_speed,
        phase_red,
        phase_green,
        phase_blue,
        twist,
        show,
        combine,
        affect_alpha,
        glow_from_alpha,
        glow_under_source,
        light_background,
        source_opacity,
        bg_brightness,
        invert_matte,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "brightness", "Brightness").value(0.8).range(0, UNBOUNDED).slider(0, 2),
        param::color(2, "color", "Color").value({1, 1, 1}),
        param::scalar(3, "outer_brightness", "Outer Brightness").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(4, "glow_saturation", "Glow Saturation").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::scalar(5, "threshold", "Threshold").value(0).range(0, UNBOUNDED).slider(0, 1),
        param::color(6, "threshold_add_color", "Threshold Add Color").value({0, 0, 0}),
        param::scalar(7, "glow_width", "Glow Width").value(0.4).range(0, UNBOUNDED).slider(0, 2),
        param::toggle(8, "subpixel", "Subpixel").value(1),
        param::scalar(9, "frequency", "Frequency").value(8).range(0, UNBOUNDED).slider(0.1, 50),
        param::scalar(10, "frequency_red", "Frequency Red").value(1).range(0, UNBOUNDED).slider(0.1, 5),
        param::scalar(11, "frequency_green", "Frequency Green").value(1).range(0, UNBOUNDED).slider(0.1, 5),
        param::scalar(12, "frequency_blue", "Frequency Blue").value(1).range(0, UNBOUNDED).slider(0.1, 5),
        param::scalar(13, "phase", "Phase").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-1, 1),
        param::scalar(14, "phase_speed", "Phase Speed").value(1).range(-UNBOUNDED, UNBOUNDED).slider(-10, 10),
        param::scalar(15, "phase_red", "Phase Red").value(0.2).range(-UNBOUNDED, UNBOUNDED).slider(-1, 1),
        param::scalar(16, "phase_green", "Phase Green").value(0.1).range(-UNBOUNDED, UNBOUNDED).slider(-1, 1),
        param::scalar(17, "phase_blue", "Phase Blue").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-1, 1),
        param::scalar(18, "twist", "Twist").value(1).range(-UNBOUNDED, UNBOUNDED).slider(-10, 10),
        param::choice(19, "show", "Show", "Result|Threshold"),
        param::choice(20, "combine", "Combine", "Mult|Add|Screen|Difference|Overlay").value(2),
        param::scalar(21, "affect_alpha", "Affect Alpha").value(0).range(0, UNBOUNDED).slider(0, 1),
        param::scalar(22, "glow_from_alpha", "Glow From Alpha").value(0).range(0, 1),
        param::scalar(23, "glow_under_source", "Glow Under Source").value(0).range(0, 1),
        param::scalar(24, "light_background", "Light Background").value(0).range(0, 1),
        param::scalar(25, "source_opacity", "Source Opacity").value(1).range(0, 1),
        param::scalar(26, "bg_brightness", "Bg Brightness").value(1).range(0, UNBOUNDED).slider(0, 1),
        param::toggle(27, "invert_matte", "Invert Matte"),
    };

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::buffer matte = core::mask::build(args, core::mask::source::color, 0.0, v.toggle(p::invert_matte));
        const core::image* matte_view = matte.view_if_set();
        const core::buffer s = core::glow::source(args, matte_view, v.scalar(p::glow_from_alpha));
        const core::rect& b = s.view().bounds;
        const auto& add = v.vec(p::threshold_add_color);
        const double t = v.scalar(p::threshold);
        const core::glow::rgb th = core::glow::thresholds(t, add);
        constexpr double MIN_HEADROOM = 0.01;
        constexpr double PIC_GAIN = 4.0;
        const auto scale_pic = static_cast<float>(PIC_GAIN / core::glow::headroom(th, MIN_HEADROOM));

        // mono excess over the threshold: shown by Show Threshold, blurred into the aura's shape
        core::buffer shown;
        const bool show = v.choice(p::show) == 1;
        if (show)
        {
            shown.reset(b, 4);
        }
        const core::buffer pic = core::buffer::uninitialized(b, 1);
        const float below = core::color::luma(static_cast<float>(th[0]), static_cast<float>(th[1]),
                                              static_cast<float>(th[2]));
        core::rows::each(b, [&](int y) {
            const float* c = s.view().at(b.x0, y);
            float* d = pic.view().at(b.x0, y);
            for (int x = 0; x < b.width(); ++x)
            {
                d[x] = std::max(0.0f, core::color::luma(c[x * 4], c[(x * 4) + 1], c[(x * 4) + 2]) - below);
            }
            for (int x = 0; show && x < b.width(); ++x)
            {
                std::fill_n(shown.view().at(b.x0 + x, y), 3, d[x] * scale_pic);
            }
        });
        const double width = v.scalar(p::glow_width);
        const double px = core::blur::amount_px(width, args.geometry);
        core::blur::gaussian(pic.view(), px, px);

        const auto twist = static_cast<float>(width * v.scalar(p::twist) / 4.0);
        const double phase = v.scalar(p::phase) + v.scalar(p::phase_speed) * args.time;
        const std::array phases{phase + v.scalar(p::phase_red), phase + v.scalar(p::phase_green),
                                phase + v.scalar(p::phase_blue)};
        const double f = v.scalar(p::frequency);
        const std::array freqs{f * v.scalar(p::frequency_red), f * v.scalar(p::frequency_green),
                               f * v.scalar(p::frequency_blue)};
        const auto outer = static_cast<float>(PIC_GAIN * v.scalar(p::outer_brightness) * width);
        const auto saturation = v.scalar_f(p::glow_saturation);
        const auto& color = v.vec(p::color);
        const double brightness = v.scalar(p::brightness);
        const core::buffer aura = core::buffer::uninitialized(b, 4);
        std::array<float, 3> gain{};
        for (std::size_t c = 0; c < 3; ++c)
        {
            gain[c] = static_cast<float>(brightness * color[c]);
        }
        const int w = b.width();
        core::parallel::for_range(b.y0, b.y1, [&](int y_begin, int y_end) {
            const core::memory::scratch<float> work(static_cast<std::size_t>(w) * 6);
            float* gx = work.data();
            float* gy = gx + w;
            float* angle = gy + w;
            float* band = angle + w;
            for (int y = y_begin; y < y_end; ++y)
            {
                const float* level = pic.view().at(b.x0, y);
                core::edges::gradient_row<1>(pic.view(), y, 0, gx, gy);
                // at the border only the direction of the one-sided differences changes: undo their doubling
                gx[0] *= 0.5f;
                gx[w - 1] *= w > 1 ? 0.5f : 1.0f;
                for (int x = 0; (y == b.y0 || y == b.y1 - 1) && x < w; ++x)
                {
                    gy[x] *= 0.5f;
                }
                for (int x = 0; x < w; ++x)
                {
                    // bands follow the gradient direction, in turns from 0 to 1, twisted by the glow's own level
                    const float turns = core::fastmath::atan2_turns(gy[x], gx[x]);
                    angle[x] = (turns < 0.0f ? turns + 1.0f : turns) + (level[x] * scale_pic * twist);
                }
                for (std::size_t c = 0; c < 3; ++c)
                {
                    const auto freq = static_cast<float>(freqs[c]);
                    const auto start = static_cast<float>(phases[c] - std::floor(phases[c]));
                    float* o = band + (static_cast<std::ptrdiff_t>(c) * w);
                    for (int x = 0; x < w; ++x)
                    {
                        o[x] = 0.5f + (0.5f * core::fastmath::sin_turns((angle[x] * freq) - start));
                    }
                }
                float* d = aura.view().at(b.x0, y);
                for (int x = 0; x < w; ++x)
                {
                    const core::color::rgb pure =
                        core::color::sat_scale({band[x], band[x + w], band[x + (2 * w)]}, saturation);
                    const float fade = std::min(1.0f, level[x] * scale_pic * outer);
                    d[x * 4] = pure[0] * fade * gain[0];
                    d[(x * 4) + 1] = pure[1] * fade * gain[1];
                    d[(x * 4) + 2] = pure[2] * fade * gain[2];
                    d[(x * 4) + 3] = 0.0f;
                }
            }
        });
        const core::glow::composite_settings settings{
            .affect_alpha = v.scalar(p::affect_alpha),
            .mode = static_cast<core::glow::combine>(v.choice(p::combine)),
            .glow_under_source = v.scalar(p::glow_under_source),
            .light_bg = v.scalar(p::light_background),
            .scale_background = v.scalar(p::bg_brightness),
            .scale_source = v.scalar(p::source_opacity),
            .show = show,
        };
        core::glow::composite(args, args.src, aura.view(), shown.view(), settings);
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_glowaura",
            .name = "f_glowaura",
            .category = "Functional Lighting",
            .description = "Glows colored aura lines that follow the shapes of the bright areas of the clip.",
            .params = PARAMS,
            .mask_input = "Matte",
            .background_input = "Background",
            .time_varying = true,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::glowaura
