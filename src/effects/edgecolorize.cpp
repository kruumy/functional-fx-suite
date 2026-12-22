#include "effects/edgecolorize.hpp"
#include "core/color.hpp"
#include "core/edges.hpp"
#include "core/mask.hpp"
#include "core/memory.hpp"
#include "core/parallel.hpp"
#include "core/rows.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace functional_fx_suite::effects::edgecolorize
{
    enum class p : std::uint8_t
    {
        edge_smooth,
        subpixel_smooth,
        brightness,
        rotate_colors,
        background,
        top,
        right,
        bottom,
        left,
        mask_use,
        blur_mask,
        invert_mask,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    // Rotate Colors is in degrees
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "edge_smooth", "Edge Smooth").value(0.0224).range(0, UNBOUNDED).slider(0, 1),
        param::toggle(2, "subpixel_smooth", "Subpixel Smooth").value(1),
        param::scalar(3, "brightness", "Brightness").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 10),
        param::scalar(4, "rotate_colors", "Rotate Colors").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::color(5, "background", "Background").value({0, 0, 0}),
        param::color(6, "top", "Top").value({1, 0.85, 0.5}),
        param::color(7, "right", "Right").value({0, 0.1, 0.5}),
        param::color(8, "bottom", "Bottom").value({0.3, 0.3, 0.3}),
        param::color(9, "left", "Left").value({0.5, 0, 0}),
        param::choice(10, "mask_use", "Mask Use", "Luma|Alpha"),
        param::scalar(11, "blur_mask", "Blur Mask").value(0.05).range(0, 1000).slider(0, 2),
        param::toggle(12, "invert_mask", "Invert Mask"),
    };

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::rect& b = args.src.bounds;
        const core::buffer luma = core::buffer::uninitialized(b, 1);
        const core::image& l = luma.view();
        core::rows::each(b, [&](int y) {
            const float* s = args.src.at(b.x0, y);
            float* o = l.at(b.x0, y);
            for (int x = 0; x < b.width(); ++x)
            {
                const float a = s[(x * 4) + 3];
                const float inv = a > 0.0f ? 1.0f / a : 0.0f;
                o[x] = core::color::luma(s[x * 4] * inv, s[(x * 4) + 1] * inv, s[(x * 4) + 2] * inv);
            }
        });
        const double smooth = v.scalar(p::edge_smooth);
        core::edges::prepare(l, smooth, v.scalar(p::brightness) * (smooth + 0.1), args.geometry);

        // the gradient is rotated against Rotate Colors, so the colors turn with it
        const double angle = -v.scalar(p::rotate_colors) * std::numbers::pi / 180.0;
        const auto cos_t = static_cast<float>(std::cos(angle));
        const auto sin_t = static_cast<float>(std::sin(angle));
        const auto& bg = v.vec(p::background);
        const auto& top = v.vec(p::top);
        const auto& right = v.vec(p::right);
        const auto& bottom = v.vec(p::bottom);
        const auto& left = v.vec(p::left);

        const core::image& dst = args.dst;
        // how far each side's color is from the background
        const auto from_background = [&](const std::array<double, 3>& c) {
            return std::array<float, 3>{static_cast<float>(c[0] - bg[0]), static_cast<float>(c[1] - bg[1]),
                                        static_cast<float>(c[2] - bg[2])};
        };
        const std::array<float, 3> t = from_background(top);
        const std::array<float, 3> r = from_background(right);
        const std::array<float, 3> bt = from_background(bottom);
        const std::array<float, 3> lf = from_background(left);
        const std::array<float, 3> base{static_cast<float>(bg[0]), static_cast<float>(bg[1]),
                                        static_cast<float>(bg[2])};
        const core::rect in = core::rows::clear_outside(dst, b);
        core::parallel::for_range(in.y0, in.y1, [&](int y_begin, int y_end) {
            const int w = b.width();
            const core::memory::scratch<float> grad(static_cast<std::size_t>(w) * 2);
            const float* ux = grad.data() + (in.x0 - b.x0);
            const float* uy = ux + w;
            for (int y = y_begin; y < y_end; ++y)
            {
                core::edges::gradient_row<1>(l, y, 0, grad.data(), grad.data() + w);
                const float* s = args.src.at(in.x0, y);
                float* d = dst.at(in.x0, y);
                for (int x = 0; x < in.width(); ++x)
                {
                    const float gx = (cos_t * ux[x]) - (sin_t * uy[x]);
                    const float gy = (sin_t * ux[x]) + (cos_t * uy[x]);
                    // brighter to the right lights a left-facing edge, brighter above a bottom-facing one
                    const float to_left = std::max(gx, 0.0f);
                    const float to_right = std::max(-gx, 0.0f);
                    const float to_bottom = std::max(gy, 0.0f);
                    const float to_top = std::max(-gy, 0.0f);
                    const float a = s[(x * 4) + 3];
                    for (int c = 0; c < 3; ++c)
                    {
                        d[(x * 4) + c] = (base[c] + (lf[c] * to_left) + (r[c] * to_right) + (bt[c] * to_bottom) +
                                          (t[c] * to_top)) *
                                         a;
                    }
                    d[(x * 4) + 3] = a;
                }
            }
        });
        core::mask::apply(args, core::mask::luma_or_alpha(v.choice(p::mask_use)), v.scalar(p::blur_mask),
                          v.toggle(p::invert_mask));
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_edgecolorize",
            .name = "f_edgecolorize",
            .category = "Functional Stylize",
            .description = "Colors the edges of the clip by the direction they face.",
            .params = PARAMS,
            .mask_input = "Mask",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::edgecolorize
