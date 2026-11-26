#include "effects/motionwarp.hpp"
#include "core/blur.hpp"
#include "core/flow.hpp"
#include "core/mask.hpp"
#include "core/retime.hpp"
#include "core/warp.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace functional_fx_suite::effects::motionwarp
{
    enum class p : std::uint8_t
    {
        delay_frames,
        amount,
        direction,
        smoothness,
        threshold,
        mode,
        wrap,
        filter,
        blur_matte,
        invert_matte,
        matte_use,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    // Amount 1 repeats the motion since Delay Frames ago; Smoothness is a blur width, Threshold in frame widths
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "delay_frames", "Delay Frames").value(1).range(-UNBOUNDED, UNBOUNDED).slider(1, 10).digits(0),
        param::scalar(2, "amount", "Amount").value(2).range(-UNBOUNDED, UNBOUNDED).slider(-10, 10),
        param::scalar(3, "direction", "Direction").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::scalar(4, "smoothness", "Smoothness").value(0.1).range(0.001, 2).slider(0.01, 0.5),
        param::scalar(5, "threshold", "Threshold").value(0).range(0, UNBOUNDED).slider(0, 0.01).digits(4),
        param::choice(6, "mode", "Mode", "Push|Smear"),
        param::choice(7, "wrap", "Wrap", "No|Tile|Reflect").value(2),
        param::toggle(8, "filter", "Filter").value(1),
        param::scalar(9, "blur_matte", "Blur Matte").value(0).range(0, 1000).slider(0, 2),
        param::toggle(10, "invert_matte", "Invert Matte"),
        param::choice(11, "matte_use", "Matte Use", "Luma|Alpha"),
    };

    enum class mode : std::uint8_t
    {
        push,
        smear
    };

    using core::warp::vec2;

    static std::vector<int> frame_offsets(const core::param_values& v, int /*frame*/)
    {
        return core::retime::offsets(-v.whole(p::delay_frames));
    }

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const int n = v.whole(p::delay_frames);
        const core::buffer before = n != 0 ? args.frame_at(-n) : core::buffer{};
        const core::buffer flow =
            core::flow::measure(args.src, before.view(), core::blur::amount_px(v.scalar(p::smoothness), args.geometry));
        const core::image& fl = flow.view();
        const core::image& dst = args.dst;
        if (fl.data == nullptr)
        {
            // nothing to measure motion against: the source as is
            core::parallel::for_pixels(dst.bounds, [&](int x, int y) {
                float* d = dst.at(x, y);
                if (args.src.bounds.contains(x, y))
                {
                    std::copy_n(args.src.at(x, y), 4, d);
                }
                else
                {
                    std::fill_n(d, 4, 0.0f);
                }
            });
            return;
        }
        const core::buffer matte = core::mask::build(args, core::mask::luma_or_alpha(v.choice(p::matte_use)),
                                                     v.scalar(p::blur_matte), v.toggle(p::invert_matte));
        const double amount = v.scalar(p::amount);
        const double turns = v.scalar(p::direction) / -360.0;
        const double threshold = v.scalar(p::threshold) * core::XY_PER_FRAME_UNIT;
        const double xy_per_px = core::XY_PER_FRAME_UNIT / args.geometry.width;

        const core::buffer warp = core::warp::field(args, [&](int x, int y, const vec2& xy) {
            const float* f =
                fl.at(std::clamp(x, fl.bounds.x0, fl.bounds.x1 - 1), std::clamp(y, fl.bounds.y0, fl.bounds.y1 - 1));
            const vec2 m{f[0] * xy_per_px, -f[1] * xy_per_px};
            const double len = std::hypot(m[0], m[1]);
            // Threshold shrinks every motion by itself, so the cut-off has no hard edge
            const double keep = len > threshold ? (len - threshold) / len : 0.0;
            const vec2 d = core::warp::rotate(m, turns);
            const double k = amount * keep * core::warp::matte(matte.view(), x, y);
            return vec2{xy[0] - (k * d[0]), xy[1] - (k * d[1])};
        });
        const core::warp::source src(args.src, static_cast<core::sample::wrap>(v.choice(p::wrap)), v.toggle(p::filter));
        if (static_cast<mode>(v.choice(p::mode)) == mode::push)
        {
            core::warp::apply(args, warp.view(), src);
            return;
        }
        // Smear averages ahead along the motion, so moving things leave fading trails behind them
        core::parallel::for_pixels(dst.bounds, [&](int x, int y) {
            const vec2 c{x + 0.5, y + 0.5};
            const vec2 back = core::warp::at(warp.view(), x, y);
            const core::sample::pixel px =
                core::warp::line(src, c, {(2.0 * c[0]) - back[0], (2.0 * c[1]) - back[1]}, 1.0, 0.0, 0);
            std::copy(px.begin(), px.end(), dst.at(x, y));
        });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_motionwarp",
            .name = "f_motionwarp",
            .category = "Functional Distort",
            .description = "Pushes or smears the clip along its own motion since an earlier frame.",
            .params = PARAMS,
            .mask_input = "Matte",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
            .frame_offsets = frame_offsets,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::motionwarp
