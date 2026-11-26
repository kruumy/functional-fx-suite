#include "effects/crt.hpp"
#include "core/blur.hpp"
#include "core/color.hpp"
#include "core/mask.hpp"
#include "core/parallel.hpp"
#include "core/sample.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace functional_fx_suite::effects::crt
{
    enum class p : std::uint8_t
    {
        mask,
        cell_size,
        mask_strength,
        scanlines,
        curvature,
        glow,
        brightness,
        mask_use,
        blur_mask,
        invert_mask,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    // Cell Size is the width of one red, green and blue triad and the pitch of the scan lines, in frame widths
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::choice(1, "mask", "Mask", "Aperture Grille|Slot Mask"),
        param::scalar(2, "cell_size", "Cell Size").value(0.005).range(0.0005, UNBOUNDED).slider(0.001, 0.02).digits(4),
        param::scalar(3, "mask_strength", "Mask Strength").value(0.7).range(0, 1),
        param::scalar(4, "scanlines", "Scanlines").value(0.5).range(0, 1),
        param::scalar(5, "curvature", "Curvature").value(0.1).range(0, UNBOUNDED).slider(0, 0.5),
        param::scalar(6, "glow", "Glow").value(0.3).range(0, UNBOUNDED).slider(0, 1),
        param::scalar(7, "brightness", "Brightness").value(1.5).range(0, UNBOUNDED).slider(0, 3),
        param::choice(8, "mask_use", "Mask Use", "Luma|Alpha"),
        param::scalar(9, "blur_mask", "Blur Mask").value(0.05).range(0, 1000).slider(0, 2),
        param::toggle(10, "invert_mask", "Invert Mask"),
    };

    enum class mask : std::uint8_t
    {
        aperture_grille,
        slot_mask
    };

    // slots are this many cells tall, staggered by half a slot between neighbouring triads
    static constexpr double SLOT_CELLS = 3.0;

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::frame& g = args.geometry;
        const core::rect& b = args.src.bounds;
        const double cell = v.scalar(p::cell_size);
        const auto strength = v.scalar_f(p::mask_strength);
        const auto scanlines = v.scalar_f(p::scanlines);
        const double curvature = v.scalar(p::curvature);
        const auto brightness = v.scalar_f(p::brightness);
        const auto glow = v.scalar_f(p::glow);
        const bool slots = static_cast<mask>(v.choice(p::mask)) == mask::slot_mask;

        const double cx = (b.x0 + b.x1) / 2.0;
        const double cy = (b.y0 + b.y1) / 2.0;
        const double hw = b.width() / 2.0;
        const double hh = b.height() / 2.0;
        const core::buffer screen(b, 4);
        core::parallel::for_pixels(b, [&](int x, int y) {
            const double u = (x + 0.5 - cx) / hw;
            const double w = (y + 0.5 - cy) / hh;
            const double bu = u * (1.0 + (curvature * w * w));
            const double bw = w * (1.0 + (curvature * u * u));
            if (std::abs(bu) > 1.0 || std::abs(bw) > 1.0)
            {
                return;
            }
            const double sy = cy + (bw * hh);
            const core::sample::pixel px =
                core::sample::bilinear(args.src, cx + (bu * hw), sy, core::sample::wrap::none);
            // the scan lines follow the bent picture
            const auto line = static_cast<float>(core::color::nsin((g.to_ny(sy) / cell) + 0.25));
            const float k = 1.0f - (scanlines * (1.0f - line));
            float* s = screen.view().at(x, y);
            std::transform(px.begin(), px.begin() + 3, s, [k](float c) { return c * k; });
            s[3] = px[3];
        });
        const core::buffer bloom = glow > 0.0f ? core::buffer::copy_of(screen.view()) : core::buffer{};
        if (glow > 0.0f)
        {
            const double amount = g.to_px(cell);
            core::blur::gaussian(bloom.view(), amount, amount);
        }

        const core::image& dst = args.dst;
        core::parallel::for_pixels(dst.bounds, [&](int x, int y) {
            float* d = dst.at(x, y);
            if (!b.contains(x, y))
            {
                std::fill_n(d, 4, 0.0f);
                return;
            }
            // the phosphor mask sits on the glass, so it isn't bent
            const double across = g.to_nx(x + 0.5) / cell;
            float slot = 1.0f;
            if (slots)
            {
                const double stagger = static_cast<std::int64_t>(std::floor(across)) % 2 != 0 ? 0.5 : 0.0;
                const auto gap =
                    static_cast<float>(core::color::nsin((g.to_ny(y + 0.5) / (cell * SLOT_CELLS)) + stagger + 0.25));
                slot = std::min(1.0f, 4.0f * gap);
            }
            const float* s = screen.view().at(x, y);
            const float* bl = glow > 0.0f ? bloom.view().at(x, y) : nullptr;
            for (int c = 0; c < 4; ++c)
            {
                float lit = s[c];
                if (c < 3)
                {
                    const auto phosphor = static_cast<float>(core::color::nsin(across - (c / 3.0) + 0.25)) * slot;
                    lit *= (1.0f - (strength * (1.0f - phosphor))) * brightness;
                }
                d[c] = bl != nullptr ? core::color::screen_super(lit, bl[c] * glow) : lit;
            }
        });

        core::mask::apply(args, core::mask::luma_or_alpha(v.choice(p::mask_use)), v.scalar(p::blur_mask),
                          v.toggle(p::invert_mask));
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_crt",
            .name = "f_crt",
            .category = "Functional Stylize",
            .description = "Shows the clip on an old tube screen: red, green and blue phosphors, scan lines and curved "
                           "glass.",
            .params = PARAMS,
            .mask_input = "Mask",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::crt
