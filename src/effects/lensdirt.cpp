#include "effects/lensdirt.hpp"
#include "core/blur.hpp"
#include "core/color.hpp"
#include "core/fastmath.hpp"
#include "core/glow.hpp"
#include "core/memory.hpp"
#include "core/mip.hpp"
#include "core/noise.hpp"
#include "core/rows.hpp"
#include "core/sample.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

namespace functional_fx_suite::effects::lensdirt
{
    enum class p : std::uint8_t
    {
        threshold,
        combine,
        flare,
        flare_color,
        flare_intensity,
        pivot_angle,
        flare_blur,
        haze,
        flare_end,
        dirt,
        intensity,
        spread,
        smudges,
        smudge_size,
        specks,
        speck_size,
        seed,
        dirt_end,
        show,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    // sizes are in frame widths
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "threshold", "Threshold").value(0.6).range(0, UNBOUNDED).slider(0, 1),
        param::choice(4, "combine", "Combine", "Screen|Add|Dirt Only"),
        param::group(13, "flare", "Flare"),
        param::color(20, "flare_color", "Color").value({1, 1, 1}),
        param::scalar(14, "flare_intensity", "Intensity").value(1).range(0, UNBOUNDED).slider(0, 4),
        param::scalar(15, "pivot_angle", "Pivot Angle").value(90).range(0, 180),
        param::scalar(16, "flare_blur", "Blur").value(0.1).range(0, 1000).slider(0, 2),
        param::scalar(17, "haze", "Haze").value(0.5).range(0, 1),
        param::group_end(18, "flare_end"),
        param::group(5, "dirt", "Built-in Dirt"),
        param::scalar(2, "intensity", "Intensity").value(1.5).range(0, UNBOUNDED).slider(0, 4),
        param::scalar(3, "spread", "Spread").value(0.6).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(6, "smudges", "Smudges").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(7, "smudge_size", "Smudge Size").value(0.12).range(0.001, UNBOUNDED).slider(0.01, 0.5),
        param::scalar(8, "specks", "Specks").value(1).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(9, "speck_size", "Speck Size").value(0.006).range(0.0005, UNBOUNDED).slider(0.001, 0.03),
        param::scalar(10, "seed", "Seed").value(0.2).range(-UNBOUNDED, UNBOUNDED).slider(0, 1),
        param::group_end(11, "dirt_end"),
        param::choice(12, "show", "Show", "Result|Light|Dirt"),
    };

    // specks sit one per cell at most, in cells this many speck sizes wide
    static constexpr double SPECK_CELLS = 6.0;

    struct built_in
    {
        std::uint32_t seed = 0;
        double smudges = 0;
        double smudge_size = 1;
        double specks = 0;
        double speck_size = 1;


        // the dirt, 0..1, along n pixels of row y from x0
        FFX_INLINE void row(const core::frame& f, int x0, int y, core::noise::row_noise& cache, float* out, int n) const
        {
            constexpr int OCTAVES = 4;
            const double step = 1.0 / f.width;
            const double from = f.to_nx(x0 + 0.5);
            const double ny = f.to_ny(y + 0.5);
            cache.fbm_2d(seed, from / smudge_size, step / smudge_size, ny / smudge_size, OCTAVES, out, n);
            // only the noise's peaks become smudges, faded in over a soft edge
            constexpr float LOW = 0.5f;
            constexpr float HIGH = 0.75f;
            const auto amount = static_cast<float>(smudges);
            for (int i = 0; i < n; ++i)
            {
                out[i] = amount * std::clamp((out[i] - LOW) / (HIGH - LOW), 0.0f, 1.0f);
            }
            add_specks(from, step, ny, out, n);
            for (int i = 0; i < n; ++i)
            {
                out[i] = std::min(out[i], 1.0f);
            }
        }

      private:
        // every pixel takes the strongest speck over it; a speck reaches one cell past its own at most
        FFX_INLINE void add_specks(double from, double step, double ny, float* out, int n) const
        {
            const double cell = speck_size * SPECK_CELLS;
            const double first = std::floor(from / cell) - 1.0;
            const double last = std::floor((from + (step * (n - 1))) / cell) + 1.0;
            const double row = std::floor(ny / cell);
            const core::memory::scratch<float> strongest(static_cast<std::size_t>(n));
            float* best = strongest.data();
            std::fill_n(best, n, 0.0f);
            for (int j = -1; j <= 1; ++j)
            {
                const std::uint32_t row_seed = core::noise::combine(seed + 1, core::noise::cell(row + j));
                for (double c = first; c <= last; ++c)
                {
                    const std::uint32_t h = core::noise::combine(row_seed, core::noise::cell(c));
                    constexpr double PRESENT = 0.5;
                    if (core::noise::unit(h) > PRESENT)
                    {
                        continue;
                    }
                    const double dy = ny - ((row + j + core::noise::unit(core::noise::hash(h + 2))) * cell);
                    const double r = speck_size * (0.3 + 0.7 * core::noise::unit(core::noise::hash(h + 3)));
                    if (std::abs(dy) >= r)
                    {
                        continue;
                    }
                    const double px = (c + core::noise::unit(core::noise::hash(h + 1))) * cell;
                    const auto level =
                        static_cast<float>(0.3 + 0.7 * core::noise::unit(core::noise::hash(h + 4)));
                    const double half = std::sqrt((r * r) - (dy * dy));
                    const int begin = static_cast<int>(std::clamp(std::floor((px - half - from) / step), 0.0, n + 0.0));
                    const int end =
                        static_cast<int>(std::clamp(std::ceil((px + half - from) / step) + 1.0, 0.0, n + 0.0));
                    // in units of the speck's radius
                    const auto y2 = static_cast<float>((dy * dy) / (r * r));
                    const auto x_step = static_cast<float>(step / r);
                    const auto x_from = static_cast<float>((from + (step * begin) - px) / r);
                    for (int i = 0; i < end - begin; ++i)
                    {
                        const float x = x_from + (x_step * static_cast<float>(i));
                        const float edge = std::clamp((1.0f - std::sqrt((x * x) + y2)) * 2.0f, 0.0f, 1.0f);
                        best[begin + i] = std::max(best[begin + i], edge * level);
                    }
                }
            }
            const auto amount = static_cast<float>(specks);
            for (int i = 0; i < n; ++i)
            {
                out[i] += amount * best[i];
            }
        }
    };

    // the flare at 1/scale resolution over the light's bounds, rgb in 4 channels
    struct flare_map
    {
        core::buffer low;
        core::rect bounds;
        int scale = 1;

        [[nodiscard]] FFX_INLINE core::simd::f4 at(int x, int y) const
        {
            return core::sample::bilinear4(low.view(), (x + 0.5 - bounds.x0) / scale, (y + 0.5 - bounds.y0) / scale,
                                           core::sample::wrap::reflect);
        }
    };

    // works at about 480 pixels across: the flare is too soft to need more
    static constexpr double FLARE_WIDTH = 480.0;
    // angle steps of the polar resampling the spin is a box blur in
    static constexpr int ANGLES = 720;

    static flare_map flare_of(const core::image& light, const core::frame& f, double pivot_deg, double blur_px)
    {
        flare_map out;
        out.bounds = light.bounds;
        out.scale = std::max(1, static_cast<int>(std::lround(f.width / FLARE_WIDTH)));
        const int k = out.scale;
        const core::rect& b = light.bounds;
        const int lw = (b.width() + k - 1) / k;
        const int lh = (b.height() + k - 1) / k;
        if (lw <= 0 || lh <= 0)
        {
            return out;
        }
        const core::buffer down = core::box_mean(light, k);
        const core::image& dn = down.view();

        // the spin is a box blur along each ring of a polar resampling about the frame centre
        const double cx = (f.cx - b.x0) / k;
        const double cy = (f.cy - b.y0) / k;
        const double rmax = std::max(std::hypot(std::max(cx, lw - cx), std::max(cy, lh - cy)), 1.0);
        const int rings = static_cast<int>(std::ceil(rmax)) + 2;
        const auto ring_size = static_cast<std::size_t>(ANGLES);
        std::vector<core::simd::f4> polar(static_cast<std::size_t>(rings) * ring_size);
        const int half = std::min(ANGLES / 2 - 1, static_cast<int>(std::lround(pivot_deg / 360.0 * ANGLES)));
        std::vector<std::array<double, 2>> turn(ring_size);
        for (std::size_t a = 0; a < ring_size; ++a)
        {
            const double t = 2.0 * std::numbers::pi * static_cast<double>(a) / ANGLES;
            turn[a] = {std::cos(t), std::sin(t)};
        }
        core::parallel::for_range(0, rings, [&](int begin, int end) {
            using core::simd::f4;
            std::vector<f4> ring(ring_size);
            for (int r = begin; r < end; ++r)
            {
                for (std::size_t a = 0; a < ring_size; ++a)
                {
                    ring[a] = core::sample::bilinear4(dn, cx + r * turn[a][0], cy + r * turn[a][1],
                                                      core::sample::wrap::none);
                }
                // a running sum over the 2 * half + 1 angles around each one, wrapping round the ring
                f4 run{};
                for (int a = -half; a <= half; ++a)
                {
                    run += ring[static_cast<std::size_t>((a + ANGLES) % ANGLES)];
                }
                const float inv = 1.0f / static_cast<float>((2 * half) + 1);
                f4* o = polar.data() + (static_cast<std::size_t>(r) * ring_size);
                for (int a = 0; a < ANGLES; ++a)
                {
                    o[a] = run * inv;
                    run += ring[static_cast<std::size_t>((a + half + 1) % ANGLES)] -
                           ring[static_cast<std::size_t>((a - half + ANGLES) % ANGLES)];
                }
            }
        });

        // back to pixels, half a turn round: the mirror through the centre
        out.low = core::buffer::uninitialized(core::rect{0, 0, lw, lh}, 4);
        const core::image& lo = out.low.view();
        core::rows::each(lo.bounds, [&](int j) {
            using core::simd::f4;
            const auto dy = static_cast<float>(j + 0.5 - cy);
            const auto last_ring = static_cast<float>(rings - 1.001);
            float* o = lo.at(0, j);
            for (int i = 0; i < lw; ++i, o += 4)
            {
                const auto dx = static_cast<float>(i + 0.5 - cx);
                const float r = std::min(core::fastmath::hypot(dx, dy), last_ring);
                const float a = (core::fastmath::atan2_turns(dy, dx) + 0.5f) * static_cast<float>(ANGLES);
                const int r0 = static_cast<int>(r);
                const int whole = static_cast<int>(a);
                const int a0 = whole % ANGLES;
                const int a1 = (a0 + 1) % ANGLES;
                const float tr = r - static_cast<float>(r0);
                const float ta = a - static_cast<float>(whole);
                const f4* near = polar.data() + (static_cast<std::size_t>(r0) * ring_size);
                const f4* far = near + ring_size;
                const f4 n = near[a0] + ((near[a1] - near[a0]) * ta);
                const f4 m = far[a0] + ((far[a1] - far[a0]) * ta);
                core::simd::store4(o, n + ((m - n) * tr));
                o[3] = 1.0f;
            }
        });
        const double soft = blur_px / k;
        core::blur::gaussian(lo, soft, soft, core::blur::edge::reflect);
        return out;
    }

    static void render(const core::render_args& args)
    {
        using core::simd::f4;
        const core::param_values& v = *args.params;
        const core::frame& f = args.geometry;
        const core::rect& sb = args.src.bounds;

        // the light layer stands in for the source as the light
        core::render_args lit = args;
        if (args.mask != nullptr)
        {
            lit.src = *args.mask;
        }
        const core::buffer light = core::glow::source(lit, nullptr, 0.0);
        const core::image& l = light.view();
        const double t = v.scalar(p::threshold);
        core::glow::threshold(l, {t, t, t});
        const float flare_intensity = v.scalar_f(p::flare_intensity);
        const auto& flare_tint = v.vec(p::flare_color);
        const std::array<float, 3> flare_color{static_cast<float>(flare_tint[0]) * flare_intensity,
                                               static_cast<float>(flare_tint[1]) * flare_intensity,
                                               static_cast<float>(flare_tint[2]) * flare_intensity};
        const flare_map flare = flare_intensity > 0.0f ? flare_of(l, f, v.scalar(p::pivot_angle),
                                                                  core::blur::amount_px(v.scalar(p::flare_blur), f))
                                                       : flare_map{};
        const float haze = v.scalar_f(p::haze);
        const double spread = core::blur::amount_px(v.scalar(p::spread), f);
        core::blur::gaussian(l, spread, spread, core::blur::edge::reflect);

        const built_in dirt{
            .seed = core::noise::seed_bits(v.scalar(p::seed)),
            .smudges = v.scalar(p::smudges),
            .smudge_size = v.scalar(p::smudge_size),
            .specks = v.scalar(p::specks),
            .speck_size = v.scalar(p::speck_size),
        };
        const float intensity = v.scalar_f(p::intensity);
        const int combine = v.choice(p::combine);
        const int show = v.choice(p::show);
        const core::image& dst = args.dst;
        const f4 paint{flare_color[0], flare_color[1], flare_color[2], 0.0f};
        const core::rect& out = dst.bounds;
        const int w = out.width();
        core::parallel::for_range(out.y0, out.y1, [&](int y_begin, int y_end) {
            core::noise::row_noise cache;
            const core::memory::scratch<float> built(static_cast<std::size_t>(std::max(w, 0)));
            for (int y = y_begin; y < y_end; ++y)
            {
                const float* own = nullptr; // the dirt layer's pixels
                if (args.background == nullptr)
                {
                    dirt.row(f, out.x0, y, cache, built.data(), w);
                }
                else if (y >= args.background->bounds.y0 && y < args.background->bounds.y1)
                {
                    own = args.background->at(args.background->bounds.x0, y);
                }
                float* o = dst.at(out.x0, y);
                for (int i = 0; i < w; ++i, o += 4)
                {
                    const int x = out.x0 + i;
                    f4 d{};
                    if (args.background == nullptr)
                    {
                        d += built[static_cast<std::size_t>(i)];
                    }
                    else if (own != nullptr && x >= args.background->bounds.x0 && x < args.background->bounds.x1)
                    {
                        const std::ptrdiff_t at = x - args.background->bounds.x0;
                        d = core::simd::max(core::simd::load4(own + (at * 4)), f4{});
                    }
                    const f4 lc = l.bounds.contains(x, y) ? core::simd::load4(l.at(x, y)) * intensity : f4{};
                    const f4 fc =
                        flare.low.view_if_set() != nullptr ? core::simd::max(flare.at(x, y), f4{}) * paint : f4{};
                    f4 fr = show == 1   ? lc + fc
                            : show == 2 ? d
                                        : (d * lc) + (fc * (haze + ((1.0f - haze) * d)));
                    fr[3] = show != 0 ? 1.0f : std::min(1.0f, std::max(std::max(fr[0], fr[1]), fr[2]));
                    const f4 bg = sb.contains(x, y) ? core::simd::load4(args.src.at(x, y)) : f4{};
                    const f4 screened =
                        core::simd::max(bg + fr - (bg * fr), core::simd::max(bg, fr));
                    core::simd::store4(o, show != 0 || combine == 2 ? fr : combine == 1 ? bg + fr : screened);
                }
            }
        });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_lensdirt",
            .name = "f_lensdirt",
            .category = "Functional Lighting",
            .description = "Lights up dust and smudges on the lens wherever bright light falls near them.",
            .params = PARAMS,
            .mask_input = "Light Layer",
            .background_input = "Dirt Layer",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::lensdirt
