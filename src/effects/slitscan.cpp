#include "effects/slitscan.hpp"
#include "core/retime.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace functional_fx_suite::effects::slitscan
{
    enum class p : std::uint8_t
    {
        time_span,
        angle,
        interp_frames,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    // Time Span is in frames, Angle in degrees: at 0 the delay grows from the top of the layer to the bottom
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "time_span", "Time Span")
            .value(30)
            .range(-core::retime::MAX_SPAN, core::retime::MAX_SPAN)
            .slider(-100, 100)
            .digits(1),
        param::scalar(2, "angle", "Angle").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::toggle(3, "interp_frames", "Interp Frames").value(1),
    };

    static core::retime::span span_of(const core::param_values& v)
    {
        const double back = -v.scalar(p::time_span);
        return {.lo = std::min(0.0, back), .hi = std::max(0.0, back), .interp = v.toggle(p::interp_frames)};
    }

    static std::vector<int> frame_offsets(const core::param_values& v, int /*frame*/)
    {
        return span_of(v).offsets();
    }

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::rect& b = args.src.bounds;
        const double a = v.scalar(p::angle) * std::numbers::pi / 180.0;
        const double dx = -std::sin(a);
        const double dy = std::cos(a);
        const auto along = [&](double x, double y) { return (x * dx) + (y * dy); };
        const std::array corners{along(b.x0, b.y0), along(b.x1, b.y0), along(b.x0, b.y1), along(b.x1, b.y1)};
        const double start = std::ranges::min(corners);
        const double length = std::ranges::max(corners) - start;
        const double back = -v.scalar(p::time_span);

        const core::rect& out = args.dst.bounds;
        core::retime::render_shifts(args, span_of(v), [&](int y, float* shifts) {
            const double first = along(out.x0 + 0.5, y + 0.5) - start;
            const double scale = length > 0.0 ? 1.0 / length : 0.0;
            for (int x = 0; x < out.width(); ++x)
            {
                shifts[x] = static_cast<float>(back * std::clamp((first + (dx * x)) * scale, 0.0, 1.0));
            }
        });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_slitscan",
            .name = "f_slitscan",
            .category = "Functional Time",
            .description = "Shows each line of the layer further back in time than the last, so motion stretches and "
                           "bends across the frame.",
            .params = PARAMS,
            .mask_input = "",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
            .frame_offsets = frame_offsets,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::slitscan
