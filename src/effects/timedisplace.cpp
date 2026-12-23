#include "effects/timedisplace.hpp"
#include "core/mask.hpp"
#include "core/retime.hpp"
#include <algorithm>
#include <array>

namespace functional_fx_suite::effects::timedisplace
{
    enum class p : std::uint8_t
    {
        black_time_shift,
        white_time_shift,
        shift_relative_to,
        interp_frames,
        matte_use,
        blur_matte,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    // the shifts are in frames
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "black_time_shift", "Black Time Shift")
            .value(-10)
            .range(-UNBOUNDED, UNBOUNDED)
            .slider(-250, 250),
        param::scalar(2, "white_time_shift", "White Time Shift")
            .value(10)
            .range(-UNBOUNDED, UNBOUNDED)
            .slider(-250, 250),
        param::choice(3, "shift_relative_to", "Shift Relative To", "Frame 0|Current Frame").value(1),
        param::toggle(4, "interp_frames", "Interp Frames"),
        param::choice(5, "matte_use", "Matte Use", "Luma|Alpha"),
        param::scalar(6, "blur_matte", "Blur Matte").value(0.224).range(0, UNBOUNDED).slider(0, 2),
    };

    // the frames from now a pixel can read: black (matte 0) to white (matte 1), counted from frame 0 or from now
    struct shift_range
    {
        double black;
        double white;
        core::retime::span span;

        shift_range(const core::param_values& v, int frame)
            : black(v.scalar(p::black_time_shift)),
              white(std::clamp(v.scalar(p::white_time_shift), black - core::retime::MAX_SPAN,
                               black + core::retime::MAX_SPAN)),
              span{.lo = std::min(black, white), .hi = std::max(black, white), .interp = v.toggle(p::interp_frames)}
        {
            if (v.choice(p::shift_relative_to) == 0)
            {
                black -= frame;
                white -= frame;
                span.lo -= frame;
                span.hi -= frame;
            }
        }
    };

    static std::vector<int> frame_offsets(const core::param_values& v, int frame)
    {
        return shift_range(v, frame).span.offsets();
    }

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const shift_range r(v, args.frame_number());

        // the matte (the source when none is connected), blurred; its 0..1 picks each pixel's frame
        core::render_args matte_args = args;
        matte_args.mask = args.background != nullptr ? args.background : &args.src;
        const core::buffer matte = core::mask::build(matte_args, core::mask::luma_or_alpha(v.choice(p::matte_use)),
                                                     v.scalar(p::blur_matte), false);
        const core::image& m = matte.view();

        const core::rect& out = args.dst.bounds;
        const core::rect in = out.intersected(m.bounds);
        const auto black = static_cast<float>(r.black);
        const auto range = static_cast<float>(r.white - r.black);
        core::retime::render_shifts(args, r.span, [&](int y, float* shifts) {
            std::fill_n(shifts, out.width(), black);
            if (in.empty() || y < in.y0 || y >= in.y1)
            {
                return;
            }
            const float* k = m.at(in.x0, y);
            float* d = shifts + (in.x0 - out.x0);
            for (int x = 0; x < in.width(); ++x)
            {
                d[x] = black + (std::clamp(k[x], 0.0f, 1.0f) * range);
            }
        });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_timedisplace",
            .name = "f_timedisplace",
            .category = "Functional Time",
            .description = "Each pixel shows the clip at its own frame, picked by the brightness of a matte between "
                           "Black Time Shift and White Time Shift (at most 1000 frames apart).",
            .params = PARAMS,
            .mask_input = "",
            .background_input = "Matte",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
            .frame_offsets = frame_offsets,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::timedisplace
