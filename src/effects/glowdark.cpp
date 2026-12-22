#include "effects/glowdark.hpp"
#include "core/color.hpp"
#include "core/glow.hpp"
#include "core/mask.hpp"
#include "core/rows.hpp"
#include <algorithm>
#include <array>

namespace functional_fx_suite::effects::glowdark
{
    enum class p : std::uint8_t
    {
        darkness,
        threshold,
        glow_saturation,
        glow_width,
        width_x,
        width_y,
        subpixel,
        glow_from_alpha,
        glow_under_source,
        source_opacity,
        bg_brightness,
        show,
        invert_matte,
        atmosphere_group,
        atmosphere_amp,
        atmosphere_freq,
        atmosphere_detail,
        atmosphere_seed,
        atmosphere_speed,
        atmosphere_group_end,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "darkness", "Darkness").value(0.5).range(0, UNBOUNDED).slider(0, 1),
        param::scalar(2, "threshold", "Threshold").value(0.5).range(0, UNBOUNDED).slider(0, 1),
        param::scalar(3, "glow_saturation", "Glow Saturation").value(1).range(-2, 8).slider(0, 2),
        param::scalar(4, "glow_width", "Glow Width").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(5, "width_x", "Width X").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(6, "width_y", "Width Y").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::toggle(7, "subpixel", "Subpixel").value(1),
        param::scalar(8, "glow_from_alpha", "Glow From Alpha").value(0).range(0, 1),
        param::scalar(9, "glow_under_source", "Glow Under Source").value(0).range(0, 1),
        param::scalar(10, "source_opacity", "Source Opacity").value(1).range(0, 1),
        param::scalar(11, "bg_brightness", "Bg Brightness").value(1).range(0, UNBOUNDED).slider(0, 1),
        param::choice(12, "show", "Show", "Result|Threshold"),
        param::toggle(13, "invert_matte", "Invert Matte"),
        param::group(14, "atmosphere", "Atmosphere"),
        param::scalar(15, "atmosphere_amp", "Atmosphere Amp").value(0).range(0, UNBOUNDED).slider(0, 5),
        param::scalar(16, "atmosphere_freq", "Atmosphere Freq").value(1).range(0.1, 20),
        param::scalar(17, "atmosphere_detail", "Atmosphere Detail").value(0.6).range(0, 1),
        param::scalar(18, "atmosphere_seed", "Atmosphere Seed").value(0.123).range(0, UNBOUNDED).slider(0, 1),
        param::scalar(19, "atmosphere_speed", "Atmosphere Speed").value(1).range(-UNBOUNDED, UNBOUNDED).slider(-5, 5),
        param::group_end(20, "atmosphere_end"),
    };

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::buffer matte = core::mask::build(args, core::mask::source::color, 0.0, v.toggle(p::invert_matte));
        const core::image* m = matte.view_if_set();
        const core::buffer s = core::glow::source(args, nullptr, v.scalar(p::glow_from_alpha));
        const core::rect& b = s.view().bounds;
        const auto th = v.scalar_f(p::threshold);

        // how far below the threshold each channel is, 0..1; the matte lifts what it excludes out of the darks
        const core::buffer blacks = core::buffer::uninitialized(b, 4);
        const float inv_th = th > 0.0f ? 1.0f / th : 0.0f;
        core::rows::each(b, [&](int y) {
            const float* c = s.view().at(b.x0, y);
            float* d = blacks.view().at(b.x0, y);
            // a matte from mask::build covers the source
            const float* keep = m != nullptr ? m->at(b.x0, y) : nullptr;
            for (int x = 0; x < b.width(); ++x)
            {
                for (int k = 0; k < 3; ++k)
                {
                    const float lifted =
                        core::color::screen_super(c[(x * 4) + k], keep != nullptr ? 1.0f - keep[(x * 3) + k] : 0.0f);
                    d[(x * 4) + k] = std::max(0.0f, th - lifted) * inv_th;
                }
                d[(x * 4) + 3] = 0.0f;
            }
        });
        const bool show = v.choice(p::show) == 1;

        // the darks spread by a gaussian, scaled by Darkness, optionally broken up by the atmosphere
        core::buffer spread;
        if (!show)
        {
            spread = core::buffer::uninitialized(b, 4);
            const double px = core::blur::amount_px(v.scalar(p::glow_width), args.geometry);
            core::blur::gaussian(blacks.view(), spread.view(), px * v.scalar(p::width_x), px * v.scalar(p::width_y),
                                 core::blur::edge::transparent, 3);
        }
        const float gain = 2.0f * v.scalar_f(p::darkness);
        const auto saturation = v.scalar_f(p::glow_saturation);
        const auto atmosphere = core::glow::make_atmosphere(
            v.scalar(p::atmosphere_amp), v.scalar(p::atmosphere_freq), v.scalar(p::atmosphere_detail),
            v.scalar(p::atmosphere_seed), v.scalar(p::atmosphere_speed), args.time);
        const auto source_opacity = v.scalar_f(p::source_opacity);
        const auto bg_brightness = v.scalar_f(p::bg_brightness);
        const auto under = v.scalar_f(p::glow_under_source);
        const core::image* bg = args.background;
        const core::image& dst = args.dst;
        const core::rect in = core::rows::clear_outside(dst, b);
        if (show)
        {
            core::rows::each(in, [&](int y) {
                const float* c = blacks.view().at(in.x0, y);
                float* d = dst.at(in.x0, y);
                for (int x = 0; x < in.width() * 4; x += 4)
                {
                    std::copy_n(c + x, 3, d + x);
                    d[x + 3] = 1.0f;
                }
            });
            return;
        }
        const float darkest = th * gain;
        core::glow::each_row(atmosphere, in, args.geometry, [&](int y, const float* cloud) {
            const float* sp = spread.view().at(in.x0, y);
            const float* src = args.src.at(in.x0, y);
            float* d = dst.at(in.x0, y);
            for (int x = 0; x < in.width(); ++x)
            {
                core::color::rgb dark = core::color::sat_scale({sp[0] * gain, sp[1] * gain, sp[2] * gain}, saturation);
                if (atmosphere.amp != 0.0)
                {
                    for (float& c : dark)
                    {
                        c = std::clamp(cloud[x] * c, 0.0f, darkest);
                    }
                }
                std::array<float, 4> back{};
                if (bg != nullptr && bg->bounds.contains(in.x0 + x, y))
                {
                    const float* bp = bg->at(in.x0 + x, y);
                    back = {bp[0] * bg_brightness, bp[1] * bg_brightness, bp[2] * bg_brightness, bp[3]};
                }
                const float a = src[3] * source_opacity;
                for (int k = 0; k < 3; ++k)
                {
                    const float front = src[k] * source_opacity;
                    const float over = front + back[k] * (1.0f - a);
                    d[k] = over * (1.0f - dark[k]) + under * front * dark[k];
                }
                d[3] = a + back[3] * (1.0f - a);
                sp += 4;
                src += 4;
                d += 4;
            }
        });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_glowdark",
            .name = "f_glowdark",
            .category = "Functional Lighting",
            .description = "Spreads the dark areas of the clip over their surroundings for a deep, smoky look.",
            .params = PARAMS,
            .mask_input = "Matte",
            .background_input = "Background",
            .time_varying = true,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::glowdark
