#include "effects/datamosh.hpp"
#include "core/blur.hpp"
#include "core/flow.hpp"
#include "core/mask.hpp"
#include "core/retime.hpp"
#include "core/rows.hpp"
#include "core/sample.hpp"
#include "core/simd.hpp"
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
        // the frame that the motion to the next one is measured from
        core::buffer before;
        core::image earlier = args.src;
        if (key != 0 && moshed.view().data != nullptr)
        {
            before = core::buffer::copy_of(moshed.view());
            earlier = before.view();
        }
        for (int n = key + 1; n <= 0 && moshed.view().data != nullptr; ++n)
        {
            core::buffer fetched = n != 0 ? args.frame_at(n) : core::buffer{};
            const core::image& now = n != 0 ? fetched.view() : args.src;
            const core::buffer flow = core::flow::measure(now, earlier, smoothing);
            const core::image& fl = flow.view();
            if (fl.data != nullptr && amount != 0.0)
            {
                const core::image& m = moshed.view();
                core::buffer next = core::buffer::uninitialized(m.bounds, 4);
                // one move per block, like codec motion vectors, on a grid pinned to the frame centre: where each
                // column's motion is read
                const auto from = [&](int at, double centre, int low, int high) {
                    const double middle =
                        block >= 1.0 ? centre + ((std::floor((at - centre) / block) + 0.5) * block) : at + 0.0;
                    return static_cast<int>(std::clamp(std::floor(middle), low + 0.0, high - 1.0));
                };
                std::vector<int> column(static_cast<std::size_t>(m.bounds.width()));
                for (int x = m.bounds.x0; x < m.bounds.x1; ++x)
                {
                    column[static_cast<std::size_t>(x - m.bounds.x0)] =
                        (from(x, g.cx, fl.bounds.x0, fl.bounds.x1) - fl.bounds.x0) * 2;
                }
                core::rows::each(m.bounds, [&](int y) {
                    const float* f = fl.at(fl.bounds.x0, from(y, g.cy, fl.bounds.y0, fl.bounds.y1));
                    float* d = next.view().at(m.bounds.x0, y);
                    int seen = -1;
                    int dx = 0;
                    int dy = 0;
                    for (int x = m.bounds.x0; x < m.bounds.x1; ++x, d += 4)
                    {
                        const int at = column[static_cast<std::size_t>(x - m.bounds.x0)];
                        if (at != seen)
                        {
                            seen = at;
                            dx = move(f[at]);
                            dy = move(f[at + 1]);
                        }
                        // whole-pixel moves, as codec block copies are, so the image doesn't soften frame after frame
                        int sx = x - dx;
                        int sy = y - dy;
                        const bool known =
                            core::sample::resolve(sx, m.bounds.x0, m.bounds.width(), core::sample::wrap::reflect) &&
                            core::sample::resolve(sy, m.bounds.y0, m.bounds.height(), core::sample::wrap::reflect);
                        core::simd::store4(d, known ? core::simd::load4(m.at(sx, sy)) : core::simd::f4{});
                    }
                });
                moshed = std::move(next);
            }
            // a frame the host has none of adds no motion
            if (now.data != nullptr)
            {
                earlier = now;
                before = std::move(fetched);
            }
        }

        const core::image& mo = moshed.view();
        const core::image& dst = args.dst;
        core::rows::each(core::rows::clear_outside(dst, mo.data != nullptr ? mo.bounds : core::rect{}), [&](int y) {
            const core::rect in = dst.bounds.intersected(mo.bounds);
            std::copy_n(mo.at(in.x0, y), static_cast<std::ptrdiff_t>(in.width()) * 4, dst.at(in.x0, y));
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
