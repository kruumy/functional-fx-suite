#include "effects/vignette.hpp"
#include "core/blur.hpp"
#include "core/color.hpp"
#include "core/edges.hpp"
#include "core/fastmath.hpp"
#include "core/memory.hpp"
#include "core/parallel.hpp"
#include "core/rows.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>

namespace functional_fx_suite::effects::vignette
{
    enum class p : std::uint8_t
    {
        center,
        squareness,
        radius,
        rel_height,
        rel_width,
        rotate,
        edge_softness,
        smooth_curve,
        color,
        opacity,
        blur_amount,
        blur_inside,
        source_brightness,
        combine,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    // Rotate is in degrees
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::point(1, "center", "Center").value({0, 0, 0}),
        param::scalar(2, "squareness", "Squareness").value(0).range(0, 1),
        param::scalar(3, "radius", "Radius").value(0.9).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::scalar(4, "rel_height", "Rel Height").value(0.75).range(0.05, UNBOUNDED).slider(0.05, 2),
        param::scalar(5, "rel_width", "Rel Width").value(1).range(0.05, UNBOUNDED).slider(0.05, 2),
        param::scalar(6, "rotate", "Rotate").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::scalar(7, "edge_softness", "Edge Softness").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 1),
        param::scalar(8, "smooth_curve", "Smooth Curve").value(0.4).range(-UNBOUNDED, 1).slider(0, 1),
        param::color(9, "color", "Color").value({0, 0, 0}),
        param::scalar(10, "opacity", "Opacity").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(11, "blur_amount", "Blur Amount").value(0).range(0, UNBOUNDED).slider(0, 2),
        param::toggle(12, "blur_inside", "Blur Inside"),
        param::scalar(13, "source_brightness", "Source Brightness").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::choice(14, "combine", "Combine",
                      "Composite|Mult|Add|Screen|Subtract Inv|Vignette Only|Vignette Only Inv"),
    };

    struct shape
    {
        double cx = 0;
        double cy = 0;
        double cos_t = 1;
        double sin_t = 0;
        double rel_width = 1;
        double rel_height = 1;
        double inner = 0; // radius - softness / 2, where the vignette starts
        double softness = 1;
        double corner = 0;
        double ellipse_amount = 1;
        double smooth_curve = 0;

        // out[i] = 0 inside, rising to 1 past the soft edge, at frame position (nx + i * step, ny)
        FFX_INLINE void row(double nx, double step, double ny, float* out, int n) const
        {
            // the shape params are in xy units
            const auto dy = static_cast<float>((ny - cy) * core::XY_PER_FRAME_UNIT);
            const auto across = static_cast<float>(1.0 / rel_width);
            const auto down = static_cast<float>(1.0 / rel_height);
            const auto c = static_cast<float>(cos_t);
            const auto s = static_cast<float>(sin_t);
            const auto round = static_cast<float>(corner);
            const auto ellipses = static_cast<float>(ellipse_amount);
            const auto start = static_cast<float>(inner);
            // without softness the edge is a step
            const float slope = softness != 0.0 ? static_cast<float>(1.0 / softness) : std::numeric_limits<float>::max();
            const auto curve = static_cast<float>(smooth_curve);
            for (int i = 0; i < n; ++i)
            {
                const auto dx = static_cast<float>((nx + (step * i) - cx) * core::XY_PER_FRAME_UNIT);
                const float mx = std::abs(((c * dx) - (s * dy)) * across);
                const float my = std::abs(((s * dx) + (c * dy)) * down);
                const float bent = round + core::fastmath::hypot(mx - round, my - round);
                const float rounded = std::min(mx, my) > round ? bent : std::max(mx, my);
                constexpr float FAR = 15.0f;
                const float ellipse = core::fastmath::hypot(std::min(FAR, mx), std::min(FAR, my));
                const float d = core::color::lerp(rounded, ellipse, ellipses);
                const float linear = std::clamp((d - start) * slope, 0.0f, 1.0f);
                const float smooth = 0.5f + (0.5f * core::fastmath::cos_turns(0.5f - (0.5f * linear)));
                out[i] = core::color::lerp(linear, smooth, curve);
            }
        }
    };

    static shape read_shape(const core::param_values& v)
    {
        const double angle = -v.scalar(p::rotate) * std::numbers::pi / 180.0;
        const double softness = v.scalar(p::edge_softness);
        const double inner = v.scalar(p::radius) - 0.5 * softness;
        const double square = v.scalar(p::squareness);
        return shape{v.vec(p::center)[0],
                     v.vec(p::center)[1],
                     std::cos(angle),
                     std::sin(angle),
                     v.scalar(p::rel_width),
                     v.scalar(p::rel_height),
                     inner,
                     softness,
                     inner * square,
                     (1.0 - square) * (1.0 - square),
                     v.scalar(p::smooth_curve)};
    }

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const shape sh = read_shape(v);
        const auto& color = v.vec(p::color);
        const std::array<float, 3> tint{static_cast<float>(color[0]), static_cast<float>(color[1]),
                                        static_cast<float>(color[2])};
        const float opacity = v.scalar_f(p::opacity);
        const float brightness = v.scalar_f(p::source_brightness);
        const int mode = v.choice(p::combine);
        const bool blur_inside = v.toggle(p::blur_inside);

        // Blur Amount scaled by the vignette, approximated by blending fixed blur steps
        constexpr int BLUR_STEPS = 3;
        std::array<core::buffer, BLUR_STEPS> steps;
        const double amount = core::blur::amount_px(v.scalar(p::blur_amount), args.geometry);
        if (amount > 0.0)
        {
            const core::buffer straight = core::edges::straight_rgb(args.src);
            for (int k = 0; k < BLUR_STEPS; ++k)
            {
                core::buffer& b = steps[k];
                b = core::buffer::uninitialized(args.src.bounds, 3);
                const double a = amount * (k + 1) / BLUR_STEPS;
                core::blur::gaussian(straight.view(), b.view(), a, a, core::blur::edge::transparent, 3);
            }
        }
        const core::image& dst = args.dst;
        const core::rect in = core::rows::clear_outside(dst, args.src.bounds);
        core::parallel::for_range(in.y0, in.y1, [&](int y_begin, int y_end) {
            const int n = in.width();
            const core::memory::scratch<float> work(static_cast<std::size_t>(n) * 4);
            float* shade = work.data();
            float* rgb = shade + n;
            const core::frame& f = args.geometry;
            for (int y = y_begin; y < y_end; ++y)
            {
                sh.row(f.to_nx(in.x0 + 0.5), 1.0 / f.width, f.to_ny(y + 0.5), shade, n);
                const float* s = args.src.at(in.x0, y);
                for (int x = 0; x < n; ++x)
                {
                    const float a = s[(x * 4) + 3];
                    const float inv = a > 0.0f ? 1.0f / a : 0.0f;
                    rgb[x * 3] = s[x * 4] * inv;
                    rgb[(x * 3) + 1] = s[(x * 4) + 1] * inv;
                    rgb[(x * 3) + 2] = s[(x * 4) + 2] * inv;
                }
                for (int k = 0; amount > 0.0 && k < BLUR_STEPS; ++k)
                {
                    // from one step on to the next, which leaves only the two around the level
                    const float* next = steps[k].view().at(in.x0, y);
                    for (int x = 0; x < n; ++x)
                    {
                        const float level = (blur_inside ? 1.0f - shade[x] : shade[x]) * BLUR_STEPS;
                        const float t = std::clamp(level - static_cast<float>(k), 0.0f, 1.0f);
                        for (int c = 0; c < 3; ++c)
                        {
                            float& to = rgb[(x * 3) + c];
                            to = core::color::lerp(to, next[(x * 3) + c], t);
                        }
                    }
                }
                float* d = dst.at(in.x0, y);
                const auto combine = [&](const auto& mix) {
                    for (int x = 0; x < n; ++x)
                    {
                        const float a = s[(x * 4) + 3];
                        for (int c = 0; c < 3; ++c)
                        {
                            d[(x * 4) + c] = mix(rgb[(x * 3) + c] * brightness, tint[c], shade[x]) * a;
                        }
                        d[(x * 4) + 3] = a;
                    }
                };
                switch (mode)
                {
                case 1:
                    combine([&](float sc, float col, float g) {
                        return sc * core::color::lerp(1.0f, col, opacity * g);
                    });
                    break;
                case 2:
                    combine([&](float sc, float col, float g) { return sc + (col * (opacity * g)); });
                    break;
                case 3:
                    combine([&](float sc, float col, float g) {
                        return core::color::screen_super(sc, col * (opacity * g));
                    });
                    break;
                case 4:
                    combine([&](float sc, float col, float g) { return sc - ((1.0f - col) * (opacity * g)); });
                    break;
                case 5:
                    combine([](float, float, float g) { return g; });
                    break;
                case 6:
                    combine([](float, float, float g) { return 1.0f - g; });
                    break;
                default:
                    combine([&](float sc, float col, float g) { return core::color::lerp(sc, col, opacity * g); });
                    break;
                }
            }
        });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_vignette",
            .name = "f_vignette",
            .category = "Functional Stylize",
            .description =
                "Darkens, tints or blurs the border of the clip around an elliptical or rounded-rectangle area.",
            .params = PARAMS,
            .mask_input = "",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::vignette
