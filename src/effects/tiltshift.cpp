#include "effects/tiltshift.hpp"
#include "core/blur.hpp"
#include "core/rows.hpp"
#include "core/zdepth.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace functional_fx_suite::effects::tiltshift
{
    enum class p : std::uint8_t
    {
        center,
        angle,
        focus_width,
        falloff,
        blur_width,
        shape,
        show,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;
    // the reflect-edge blur pads each line by its reach, so an unbounded width would exhaust memory
    static constexpr double MAX_BLUR = 10;

    // Focus Width and Falloff are in frame widths; the blur reaches Blur Width at Falloff past the sharp band
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::point(1, "center", "Center").value({0, 0, 0}),
        param::scalar(2, "angle", "Angle").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::scalar(3, "focus_width", "Focus Width").value(0.1).range(0, UNBOUNDED).slider(0, 1),
        param::scalar(4, "falloff", "Falloff").value(0.2).range(0.001, UNBOUNDED).slider(0.01, 1),
        param::scalar(5, "blur_width", "Blur Width").value(0.1).range(0, MAX_BLUR).slider(0, 1),
        param::choice(6, "shape", "Shape", "Linear|Radial"),
        param::choice(7, "show", "Show", "Result|In Focus Zone"),
    };

    enum class shape : std::uint8_t
    {
        linear,
        radial
    };

    // enough blur levels that mixing neighbours doesn't show steps
    static constexpr int LAYERS = 8;

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::rect& b = args.src.bounds;
        const core::frame& g = args.geometry;
        const double cx = v.vec(p::center)[0];
        const double cy = v.vec(p::center)[1];
        const double a = -v.scalar(p::angle) * std::numbers::pi / 180.0;
        const double nx = -std::sin(a);
        const double ny = std::cos(a);
        const bool radial = static_cast<shape>(v.choice(p::shape)) == shape::radial;
        const double half_width = v.scalar(p::focus_width) / 2.0;
        const double falloff = v.scalar(p::falloff);

        const core::buffer z = core::buffer::uninitialized(b, 1);
        core::rows::each(b, [&](int y) {
            const double dy = g.to_ny(y + 0.5) - cy;
            const double from = g.to_nx(b.x0 + 0.5) - cx;
            const double step = 1.0 / g.width;
            const auto start = static_cast<float>(half_width);
            const auto slope = static_cast<float>(1.0 / falloff);
            float* o = z.view().at(b.x0, y);
            for (int x = 0; x < b.width(); ++x)
            {
                const double dx = from + (step * x);
                const auto line = static_cast<float>(std::abs((dx * nx) + (dy * ny)));
                const auto ring = static_cast<float>(std::sqrt((dx * dx) + (dy * dy)));
                o[x] = std::clamp(((radial ? ring : line) - start) * slope, 0.0f, 1.0f);
            }
        });
        if (v.choice(p::show) == 1)
        {
            core::zdepth::show_zone(args, z.view(), 0.0, 0.0);
            return;
        }

        const double width = core::blur::amount_px(v.scalar(p::blur_width), g);
        const core::zdepth::layers layers{.count = LAYERS, .depth_of_field = 0.0};
        core::zdepth::composite(args, args.src, z.view(), layers,
                                [&](const core::image& in, const core::image& out, double out_of_focus, int y_begin,
                                    int y_end) -> const core::image& {
                                    return core::zdepth::blur_layer(in, out, width * out_of_focus, width * out_of_focus,
                                                                    y_begin, y_end);
                                });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_tiltshift",
            .name = "f_tiltshift",
            .category = "Functional Blur",
            .description = "Keeps a band or circle sharp and blurs away from it, for a miniature look.",
            .params = PARAMS,
            .mask_input = "",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::tiltshift
