#include "effects/crt.hpp"
#include "core/blur.hpp"
#include "core/color.hpp"
#include "core/mask.hpp"
#include "core/fastmath.hpp"
#include "core/rows.hpp"
#include "core/sample.hpp"
#include <algorithm>
#include <vector>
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

    // marks pixels off the curved glass
    static constexpr float OFF = -1e30f;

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
        const core::buffer screen = core::buffer::uninitialized(b, 4);
        const int n = b.width();
        core::parallel::for_range(b.y0, b.y1, [&](int y_begin, int y_end) {
            const core::memory::scratch<double> at(static_cast<std::size_t>(n) * 2);
            const core::memory::scratch<float> level(static_cast<std::size_t>(n));
            double* px = at.data();
            double* py = px + n;
            for (int y = y_begin; y < y_end; ++y)
            {
                const double w = (y + 0.5 - cy) / hh;
                const double bend = 1.0 + (curvature * w * w);
                // where the bent picture is read; and how bright its scan lines leave it
                for (int x = 0; x < n; ++x)
                {
                    const double u = (b.x0 + x + 0.5 - cx) / hw;
                    const double bu = u * bend;
                    const double bw = w * (1.0 + (curvature * u * u));
                    px[x] = cx + (bu * hw);
                    py[x] = cy + (bw * hh);
                    // the scan lines follow the bent picture
                    const float wave = core::fastmath::sin_turns((g.to_ny(py[x]) / cell) + 0.25);
                    const float k = 1.0f - (scanlines * (0.5f - (0.5f * wave)));
                    const bool off = std::max(std::abs(bu), std::abs(bw)) > 1.0;
                    level[static_cast<std::size_t>(x)] = off ? OFF : k;
                }
                float* s = screen.view().at(b.x0, y);
                for (int x = 0; x < n; ++x, s += 4)
                {
                    const float k = level[static_cast<std::size_t>(x)];
                    if (k == OFF)
                    {
                        core::simd::store4(s, core::simd::f4{});
                        continue;
                    }
                    const core::simd::f4 c =
                        core::sample::bilinear4(args.src, px[x], py[x], core::sample::wrap::none);
                    core::simd::store4(s, core::simd::with_alpha(c * k, c));
                }
            }
        });
        const core::buffer bloom = glow > 0.0f ? core::buffer::copy_of(screen.view()) : core::buffer{};
        if (glow > 0.0f)
        {
            const double amount = g.to_px(cell);
            core::blur::gaussian(bloom.view(), amount, amount);
        }

        const core::image& dst = args.dst;
        const core::rect in = core::rows::clear_outside(dst, b);
        // the phosphor mask sits on the glass, so it isn't bent and every row has the same stripes
        std::vector<std::array<float, 3>> phosphors(static_cast<std::size_t>(std::max(in.width(), 0)));
        std::vector<char> odd(phosphors.size());
        for (std::size_t x = 0; x < phosphors.size(); ++x)
        {
            const double across = g.to_nx(in.x0 + static_cast<double>(x) + 0.5) / cell;
            odd[x] = static_cast<std::int64_t>(std::floor(across)) % 2 != 0 ? 1 : 0;
            for (int c = 0; c < 3; ++c)
            {
                phosphors[x][c] = static_cast<float>(core::color::nsin(across - (c / 3.0) + 0.25));
            }
        }
        core::rows::each(in, [&](int y) {
            std::array<float, 2> slot{1.0f, 1.0f};
            for (std::size_t i = 0; slots && i < 2; ++i)
            {
                const double stagger = i == 1 ? 0.5 : 0.0;
                const auto gap =
                    static_cast<float>(core::color::nsin((g.to_ny(y + 0.5) / (cell * SLOT_CELLS)) + stagger + 0.25));
                slot[i] = std::min(1.0f, 4.0f * gap);
            }
            const float* s = screen.view().at(in.x0, y);
            const float* bl = glow > 0.0f ? bloom.view().at(in.x0, y) : nullptr;
            float* d = dst.at(in.x0, y);
            for (std::size_t x = 0; x < phosphors.size(); ++x)
            {
                const float open = slot[static_cast<std::size_t>(odd[x])];
                const core::simd::f4 phosphor{phosphors[x][0] * open, phosphors[x][1] * open, phosphors[x][2] * open,
                                              1.0f};
                const core::simd::f4 px = core::simd::load4(s + (x * 4));
                core::simd::f4 lit =
                    core::simd::with_alpha(px * ((1.0f - (strength * (1.0f - phosphor))) * brightness), px);
                if (bl != nullptr)
                {
                    const core::simd::f4 over = core::simd::load4(bl + (x * 4)) * glow;
                    lit = core::simd::max(lit + over - (lit * over), core::simd::max(lit, over));
                }
                core::simd::store4(d + (x * 4), lit);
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
