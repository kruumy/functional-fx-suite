#include "effects/distortrgb.hpp"
#include "core/mask.hpp"
#include "core/warp.hpp"
#include <array>

namespace functional_fx_suite::effects::distortrgb
{
    enum class p : std::uint8_t
    {
        amount,
        blur_lens,
        rotate_warp_dir,
        warp_red,
        warp_green,
        warp_blue,
        amount_rel_x,
        amount_rel_y,
        wrap,
        filter,
        blur_matte,
        invert_matte,
        matte_use,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    // Warp Alpha is fixed at 0, so alpha stays put
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "amount", "Amount").value(1).range(-UNBOUNDED, UNBOUNDED).slider(-2, 2),
        param::scalar(2, "blur_lens", "Blur Lens").value(0.4).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(3, "rotate_warp_dir", "Rotate Warp Dir").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::scalar(4, "warp_red", "Warp Red").value(0.5).range(-UNBOUNDED, UNBOUNDED).slider(-2, 2),
        param::scalar(5, "warp_green", "Warp Green").value(0.75).range(-UNBOUNDED, UNBOUNDED).slider(-2, 2),
        param::scalar(6, "warp_blue", "Warp Blue").value(1).range(-UNBOUNDED, UNBOUNDED).slider(-2, 2),
        param::scalar(7, "amount_rel_x", "Amount Rel X").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::scalar(8, "amount_rel_y", "Amount Rel Y").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::choice(9, "wrap", "Wrap", "No|Tile|Reflect").value(2),
        param::toggle(10, "filter", "Filter").value(1),
        param::scalar(11, "blur_matte", "Blur Matte").value(0).range(0, 1000).slider(0, 2),
        param::toggle(12, "invert_matte", "Invert Matte"),
        param::choice(13, "matte_use", "Matte Use", "Luma|Alpha"),
    };

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const double blur_lens = v.scalar(p::blur_lens);
        const core::buffer lens = core::warp::lens(args, blur_lens, v.scalar(p::amount) * (blur_lens + 0.1));
        const core::buffer matte = core::mask::build(args, core::mask::luma_or_alpha(v.choice(p::matte_use)),
                                                     v.scalar(p::blur_matte), v.toggle(p::invert_matte));
        const core::buffer offsets =
            core::warp::offsets(args, lens.view(), {v.scalar(p::amount_rel_x), v.scalar(p::amount_rel_y)},
                                core::warp::rotation(v.scalar(p::rotate_warp_dir) / 360.0), matte.view());
        const core::warp::source src(args.src, static_cast<core::sample::wrap>(v.choice(p::wrap)), v.toggle(p::filter));
        // each color channel looks up the source at its own multiple of the offset
        using core::warp::offset_rows;
        const offset_rows red{&offsets.view(), v.scalar_f(p::warp_red)};
        const offset_rows green{&offsets.view(), v.scalar_f(p::warp_green)};
        const offset_rows blue{&offsets.view(), v.scalar_f(p::warp_blue)};
        const core::image& dst = args.dst;
        const int width = dst.bounds.width();
        core::parallel::for_range(dst.bounds.y0, dst.bounds.y1, [&](int y_begin, int y_end) {
            using walk = core::warp::row_walk<offset_rows>;
            std::array walks{walk(red, width, src.filtered()), walk(green, width, src.filtered()),
                             walk(blue, width, src.filtered())};
            const core::memory::scratch<float> row(static_cast<std::size_t>(width) * 4);
            for (int y = y_begin; y < y_end; ++y)
            {
                float* d = dst.at(dst.bounds.x0, y);
                for (int c = 0; c < 3; ++c)
                {
                    walk& w = walks[static_cast<std::size_t>(c)];
                    w.go(y);
                    src.lookups(w.x(), w.y(), w.footprints(), width, row.data());
                    for (int i = 0; i < width; ++i)
                    {
                        d[(i * 4) + c] = row[(static_cast<std::size_t>(i) * 4) + c];
                    }
                }
                for (int i = 0; i < width; ++i)
                {
                    const int x = dst.bounds.x0 + i;
                    d[(i * 4) + 3] = args.src.bounds.contains(x, y) ? args.src.at(x, y)[3] : 0.0f;
                }
            }
        });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_distortrgb",
            .name = "f_distortrgb",
            .category = "Functional Distort",
            .description = "Warps the red, green and blue channels by different amounts along a lens layer's gradient.",
            .params = PARAMS,
            .mask_input = "Matte",
            .background_input = "Lens",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::distortrgb
