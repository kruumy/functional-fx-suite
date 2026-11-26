#include "effects/datamosh.hpp"
#include "core/blur.hpp"
#include "core/flow.hpp"
#include "core/mask.hpp"
#include "core/parallel.hpp"
#include "core/retime.hpp"
#include "core/sample.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <ranges>

namespace functional_fx_suite::effects::datamosh
{
    enum class p : std::uint8_t
    {
        keyframe_every,
        frame_start,
        amount,
        smoothness,
        block_size,
        mask_use,
        blur_mask,
        invert_mask,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;
    // each render measures the motion of every frame since the keyframe, so their spacing is capped
    static constexpr double MAX_KEYFRAME_EVERY = 60;

    // Amount 1 moves the keyframe's pixels with the clip; Smoothness is a blur width, Block Size in frame widths
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "keyframe_every", "Keyframe Every")
            .value(5)
            .range(1, MAX_KEYFRAME_EVERY)
            .slider(1, MAX_KEYFRAME_EVERY)
            .digits(0),
        param::scalar(2, "frame_start", "Frame Start").value(0).range(0, UNBOUNDED).slider(0, 30).digits(0),
        param::scalar(3, "amount", "Amount").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 3),
        param::scalar(4, "smoothness", "Smoothness").value(0.1).range(0.001, 2).slider(0.01, 0.5),
        param::scalar(5, "block_size", "Block Size").value(0.02).range(0, 1).slider(0, 0.1).digits(4),
        param::choice(6, "mask_use", "Mask Use", "Luma|Alpha"),
        param::scalar(7, "blur_mask", "Blur Mask").value(0.05).range(0, 1000).slider(0, 2),
        param::toggle(8, "invert_mask", "Invert Mask"),
    };

    // frames from now to the keyframe of the block of Keyframe Every frames from Frame Start, 0 or less
    static int keyframe(const core::param_values& v, int frame)
    {
        return core::retime::block_start(frame, v.whole(p::keyframe_every), v.whole(p::frame_start)) - frame;
    }

    static std::vector<int> frame_offsets(const core::param_values& v, int frame)
    {
        const auto offsets = std::views::iota(keyframe(v, frame), 0);
        return {offsets.begin(), offsets.end()};
    }

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::frame& g = args.geometry;
        const int key = keyframe(v, args.frame_number());
        const double smoothing = core::blur::amount_px(v.scalar(p::smoothness), g);
        const double amount = v.scalar(p::amount);
        const double block = g.to_px(v.scalar(p::block_size));
        // keeps the pixel moves inside int
        constexpr double LIMIT = 1e8;
        const auto move = [&](float f) { return static_cast<int>(std::lround(std::clamp(amount * f, -LIMIT, LIMIT))); };

        core::buffer moshed = key != 0 ? args.frame_at(key) : core::buffer::copy_of(args.src);
        core::buffer before = moshed.view().data != nullptr ? core::buffer::copy_of(moshed.view()) : core::buffer{};
        for (int n = key + 1; n <= 0 && moshed.view().data != nullptr; ++n)
        {
            core::buffer fetched = n != 0 ? args.frame_at(n) : core::buffer{};
            const core::image& now = n != 0 ? fetched.view() : args.src;
            const core::buffer flow = core::flow::measure(now, before.view(), smoothing);
            const core::image& fl = flow.view();
            if (fl.data != nullptr && amount != 0.0)
            {
                const core::image& m = moshed.view();
                core::buffer next(m.bounds, 4);
                core::parallel::for_pixels(m.bounds, [&](int x, int y) {
                    // one move per block, like codec motion vectors, on a grid pinned to the frame centre
                    int fx = x;
                    int fy = y;
                    if (block >= 1.0)
                    {
                        fx = static_cast<int>(std::floor(g.cx + ((std::floor((x - g.cx) / block) + 0.5) * block)));
                        fy = static_cast<int>(std::floor(g.cy + ((std::floor((y - g.cy) / block) + 0.5) * block)));
                    }
                    const float* f = fl.at(std::clamp(fx, fl.bounds.x0, fl.bounds.x1 - 1),
                                           std::clamp(fy, fl.bounds.y0, fl.bounds.y1 - 1));
                    // whole-pixel moves, as codec block copies are, so the image doesn't soften frame after frame
                    int sx = x - move(f[0]);
                    int sy = y - move(f[1]);
                    if (core::sample::resolve(sx, m.bounds.x0, m.bounds.width(), core::sample::wrap::reflect) &&
                        core::sample::resolve(sy, m.bounds.y0, m.bounds.height(), core::sample::wrap::reflect))
                    {
                        std::copy_n(m.at(sx, sy), 4, next.view().at(x, y));
                    }
                });
                moshed = std::move(next);
            }
            // a frame the host has none of adds no motion
            if (now.data != nullptr)
            {
                before = std::move(fetched);
            }
        }

        const core::image& mo = moshed.view();
        const core::image& dst = args.dst;
        core::parallel::for_pixels(dst.bounds, [&](int x, int y) {
            float* d = dst.at(x, y);
            if (mo.data != nullptr && mo.bounds.contains(x, y))
            {
                std::copy_n(mo.at(x, y), 4, d);
            }
            else
            {
                std::fill_n(d, 4, 0.0f);
            }
        });
        core::mask::apply(args, core::mask::luma_or_alpha(v.choice(p::mask_use)), v.scalar(p::blur_mask),
                          v.toggle(p::invert_mask));
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_datamosh",
            .name = "f_datamosh",
            .category = "Functional Time",
            .description = "Drags the pixels of a keyframe along the clip's motion instead of showing the new frames, "
                           "like video with its keyframes broken.",
            .params = PARAMS,
            .mask_input = "Mask",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
            .frame_offsets = frame_offsets,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::datamosh
