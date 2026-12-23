#include "effects/distortblur.hpp"
#include "core/mask.hpp"
#include "core/warp.hpp"
#include <algorithm>
#include <array>

namespace functional_fx_suite::effects::distortblur
{
    enum class p : std::uint8_t
    {
        blur_amount,
        warp_amount,
        blur_lens,
        rotate_blur_dir,
        amount_rel_x,
        amount_rel_y,
        wrap,
        subpixel,
        blur_matte,
        invert_matte,
        matte_use,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "blur_amount", "Blur Amount").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(2, "warp_amount", "Warp Amount").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-2, 2),
        param::scalar(3, "blur_lens", "Blur Lens").value(0.4).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(4, "rotate_blur_dir", "Rotate Blur Dir").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::scalar(5, "amount_rel_x", "Amount Rel X").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::scalar(6, "amount_rel_y", "Amount Rel Y").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::choice(7, "wrap", "Wrap", "No|Tile|Reflect").value(2),
        param::toggle(8, "subpixel", "Subpixel").value(1),
        param::scalar(9, "blur_matte", "Blur Matte").value(0).range(0, 1000).slider(0, 2),
        param::toggle(10, "invert_matte", "Invert Matte"),
        param::choice(11, "matte_use", "Matte Use", "Luma|Alpha"),
    };

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const double blur_lens = v.scalar(p::blur_lens);
        const core::buffer lens = core::warp::lens(args, blur_lens, blur_lens + 0.1);
        const core::buffer matte = core::mask::build(args, core::mask::luma_or_alpha(v.choice(p::matte_use)),
                                                     v.scalar(p::blur_matte), v.toggle(p::invert_matte));
        const core::buffer offsets =
            core::warp::offsets(args, lens.view(), {v.scalar(p::amount_rel_x), v.scalar(p::amount_rel_y)},
                                core::warp::rotation(v.scalar(p::rotate_blur_dir) / 360.0), matte.view());
        // the blur runs along the gradient from warp - blur / 2 to warp + blur / 2
        const double warp = v.scalar(p::warp_amount);
        const double half_blur = 0.5 * v.scalar(p::blur_amount);
        const core::warp::source src(args.src, static_cast<core::sample::wrap>(v.choice(p::wrap)), false);
        const core::image& dst = args.dst;
        core::parallel::for_pixels(dst.bounds, [&](int x, int y) {
            const float* o = offsets.view().at(x, y);
            const double from = warp - half_blur;
            const double to = warp + half_blur;
            core::simd::store4(dst.at(x, y),
                               core::warp::line(src, {x + 0.5 + (from * o[0]), y + 0.5 + (from * o[1])},
                                                {x + 0.5 + (to * o[0]), y + 0.5 + (to * o[1])}, 1.0f, 1.0f, 0));
        });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_distortblur",
            .name = "f_distortblur",
            .category = "Functional Distort",
            .description = "Blurs the clip along the brightness gradient of a lens layer, with an optional warp.",
            .params = PARAMS,
            .mask_input = "Matte",
            .background_input = "Lens",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::distortblur
