#include "effects/edgedetect.hpp"
#include "core/color.hpp"
#include "core/edges.hpp"
#include "core/mask.hpp"
#include "core/rows.hpp"
#include <algorithm>
#include <array>

namespace functional_fx_suite::effects::edgedetect
{
    enum class p : std::uint8_t
    {
        style,
        edge_smooth,
        subpixel_smooth,
        brightness,
        saturation,
        threshold,
        weight_red,
        weight_green,
        weight_blue,
        mask_use,
        blur_mask,
        invert_mask,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;
    static constexpr int STYLE = static_cast<int>(p::style);
    static constexpr std::uint32_t NOT_MONO = 0b011;

    // the three styles share every parameter; Mono ignores Saturation
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::choice(1, "style", "Style", "RGB Edges|Chroma Edges|Mono Edges"),
        param::scalar(2, "edge_smooth", "Edge Smooth").value(0.0224).range(0, UNBOUNDED).slider(0, 1),
        param::toggle(3, "subpixel_smooth", "Subpixel Smooth").value(1),
        param::scalar(4, "brightness", "Brightness").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 10),
        param::scalar(5, "saturation", "Saturation")
            .value(1)
            .range(-UNBOUNDED, 10)
            .slider(0, 2)
            .enabled_when(STYLE, NOT_MONO),
        param::scalar(6, "threshold", "Threshold").value(0).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::scalar(7, "weight_red", "Weight Red").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::scalar(8, "weight_green", "Weight Green").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::scalar(9, "weight_blue", "Weight Blue").value(1).range(-UNBOUNDED, UNBOUNDED).slider(0, 2),
        param::choice(10, "mask_use", "Mask Use", "Luma|Alpha"),
        param::scalar(11, "blur_mask", "Blur Mask").value(0.05).range(0, 1000).slider(0, 2),
        param::toggle(12, "invert_mask", "Invert Mask"),
    };

    enum class style : std::uint8_t
    {
        rgb,
        chroma,
        mono
    };

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const auto mode = static_cast<style>(v.choice(p::style));
        const std::array weight{v.scalar_f(p::weight_red), v.scalar_f(p::weight_green), v.scalar_f(p::weight_blue)};
        const core::rect& b = args.src.bounds;
        // what the edges are found in: weighted rgb, its difference from gray, or its monochrome
        const core::buffer input = core::buffer::uninitialized(b, mode == style::mono ? 1 : 3);
        const core::image& in = input.view();
        core::rows::each(b, [&](int y) {
            const float* s = args.src.at(b.x0, y);
            float* d = in.at(b.x0, y);
            const float gray = mode == style::chroma ? 1.0f / 3.0f : 0.0f;
            const auto weighted = [&](int x) {
                const float* c = s + (static_cast<std::ptrdiff_t>(x) * 4);
                const float inv = c[3] > 0.0f ? 1.0f / c[3] : 0.0f;
                const float ave = (c[0] + c[1] + c[2]) * inv * gray;
                return core::color::rgb{((c[0] * inv) - ave) * weight[0], ((c[1] * inv) - ave) * weight[1],
                                        ((c[2] * inv) - ave) * weight[2]};
            };
            if (mode == style::mono)
            {
                for (int x = 0; x < b.width(); ++x)
                {
                    const core::color::rgb w = weighted(x);
                    d[x] = core::color::luma(w[0], w[1], w[2]);
                }
                return;
            }
            for (int x = 0; x < b.width(); ++x)
            {
                const core::color::rgb w = weighted(x);
                d[x * 3] = w[0];
                d[(x * 3) + 1] = w[1];
                d[(x * 3) + 2] = w[2];
            }
        });
        const double smooth = v.scalar(p::edge_smooth);
        core::edges::prepare(in, smooth, v.scalar(p::brightness) * (smooth + 0.1), args.geometry);
        const core::buffer edges = core::edges::magnitude(in);

        const float threshold = v.scalar_f(p::threshold);
        const float saturation = v.scalar_f(p::saturation);
        const core::image& dst = args.dst;
        const core::rect part = core::rows::clear_outside(dst, b);
        core::rows::each(part, [&](int y) {
            const float* e = edges.view().at(part.x0, y);
            const float* s = args.src.at(part.x0, y);
            float* d = dst.at(part.x0, y);
            const auto write = [&](const auto& color) {
                for (int x = 0; x < part.width(); ++x)
                {
                    const float a = s[(x * 4) + 3];
                    const core::color::rgb out = color(x);
                    d[x * 4] = out[0] * a;
                    d[(x * 4) + 1] = out[1] * a;
                    d[(x * 4) + 2] = out[2] * a;
                    d[(x * 4) + 3] = a;
                }
            };
            switch (mode)
            {
            case style::rgb:
                write([&](int x) {
                    const core::color::rgb c =
                        core::color::sat_scale({e[x * 3], e[(x * 3) + 1], e[(x * 3) + 2]}, saturation);
                    return core::color::rgb{c[0] - threshold, c[1] - threshold, c[2] - threshold};
                });
                break;
            case style::chroma:
                write([&](int x) {
                    const float r = std::max(e[x * 3] - threshold, 0.0f);
                    const float g = std::max(e[(x * 3) + 1] - threshold, 0.0f);
                    const float bl = std::max(e[(x * 3) + 2] - threshold, 0.0f);
                    const float ave = (r + g + bl) / 3.0f;
                    return core::color::rgb{core::color::lerp(ave, r, saturation),
                                            core::color::lerp(ave, g, saturation),
                                            core::color::lerp(ave, bl, saturation)};
                });
                break;
            case style::mono:
                write([&](int x) {
                    const float c = e[x] - threshold;
                    return core::color::rgb{c, c, c};
                });
                break;
            }
        });
        core::mask::apply(args, core::mask::luma_or_alpha(v.choice(p::mask_use)), v.scalar(p::blur_mask),
                          v.toggle(p::invert_mask));
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_edgedetect",
            .name = "f_edgedetect",
            .category = "Functional Stylize",
            .description = "Finds the edges in the clip, in color, in chroma only or in brightness only.",
            .params = PARAMS,
            .mask_input = "Mask",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::edgedetect
