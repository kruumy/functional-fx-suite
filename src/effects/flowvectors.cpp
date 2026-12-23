#include "effects/flowvectors.hpp"
#include "core/color.hpp"
#include "core/flow.hpp"
#include "core/noise.hpp"
#include "core/parallel.hpp"
#include "core/retime.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

namespace functional_fx_suite::effects::flowvectors
{
    enum class p : std::uint8_t
    {
        delay_frames,
        smoothness,
        threshold,
        spacing,
        randomness,
        seed,
        length_mode,
        length,
        fixed_length,
        rotate,
        centered,
        style,
        line_width,
        taper,
        color_mode,
        color,
        color_2,
        speed_range,
        output,
        opacity,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;

    // Spacing, widths, lengths and speeds are in frame widths; Length 1 draws the motion since Delay Frames as is
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "delay_frames", "Delay Frames").value(1).range(-UNBOUNDED, UNBOUNDED).slider(1, 10).digits(0),
        param::scalar(2, "smoothness", "Smoothness").value(0.1).range(0.001, 2).slider(0.01, 0.5),
        param::scalar(3, "threshold", "Threshold").value(0.001).range(0, 1).slider(0, 0.01).digits(4),
        param::scalar(4, "spacing", "Spacing").value(0.03).range(0.001, 1).slider(0.002, 0.1).digits(4),
        param::scalar(5, "randomness", "Randomness").value(0).range(0, 1),
        param::scalar(6, "seed", "Seed").value(0).range(0, UNBOUNDED).slider(0, 10),
        param::choice(7, "length_mode", "Length Mode", "Motion|Fixed"),
        param::scalar(8, "length", "Length").value(4).range(-UNBOUNDED, UNBOUNDED).slider(0, 20),
        param::scalar(9, "fixed_length", "Fixed Length").value(0.02).range(0, 1).slider(0, 0.1).digits(4),
        param::scalar(10, "rotate", "Rotate").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::toggle(11, "centered", "Centered"),
        param::choice(12, "style", "Style", "Lines|Arrows|Dots|Heatmap").value(1),
        param::scalar(13, "line_width", "Line Width").value(0.0015).range(0, 0.05).slider(0, 0.005).digits(4),
        param::scalar(14, "taper", "Taper").value(0).range(0, 1),
        param::choice(15, "color_mode", "Color Mode", "Solid|Direction|Source|Speed|Heat"),
        param::color(16, "color", "Color").value({0.2, 1, 0.4}),
        param::color(17, "color_2", "Color 2").value({1, 0.2, 0.1}),
        param::scalar(18, "speed_range", "Speed Range").value(0.02).range(0.0001, 1).slider(0.001, 0.1).digits(4),
        param::choice(19, "output", "Output", "Over Clip|Vectors Only|Add"),
        param::scalar(20, "opacity", "Opacity").value(1).range(0, 1),
    };

    enum class color_mode : std::uint8_t
    {
        solid,
        direction,
        source,
        speed,
        heat
    };

    enum class style : std::uint8_t
    {
        lines,
        arrows,
        dots,
        heatmap
    };

    enum class output : std::uint8_t
    {
        over,
        only,
        add
    };

    using vec2 = std::array<double, 2>;

    // a line from a to b, `half_a` pixels either side at a narrowing to `half_b` at b; a dot when a == b
    struct stroke
    {
        vec2 a{};
        vec2 b{};
        double half_a = 0;
        double half_b = 0;
        core::color::rgb color{};
    };

    static core::color::rgb heat(float t)
    {
        static constexpr std::array<core::color::rgb, 5> STOPS{
            {{0.0f, 0.0f, 0.0f}, {0.1f, 0.0f, 0.8f}, {0.9f, 0.0f, 0.2f}, {1.0f, 0.8f, 0.0f}, {1.0f, 1.0f, 1.0f}}};
        const float at = std::clamp(t, 0.0f, 1.0f) * static_cast<float>(STOPS.size() - 1);
        const auto lo = std::min(static_cast<std::size_t>(at), STOPS.size() - 2);
        const float f = at - static_cast<float>(lo);
        core::color::rgb c{};
        for (std::size_t k = 0; k < 3; ++k)
        {
            c[k] = core::color::lerp(STOPS[lo][k], STOPS[lo + 1][k], f);
        }
        return c;
    }

    static std::vector<int> frame_offsets(const core::param_values& v, int /*frame*/)
    {
        return core::retime::offsets(-v.whole(p::delay_frames));
    }

    // the stroke's pixels in rows [y0, y1), antialiased, laid over the premultiplied strokes drawn so far
    FFX_INLINE static void draw(const core::image& img, const stroke& s, int y0, int y1)
    {
        const double reach = std::max(s.half_a, s.half_b) + 1.0;
        const core::rect& r = img.bounds;
        const int x0 = std::max(r.x0, static_cast<int>(std::floor(std::min(s.a[0], s.b[0]) - reach)));
        const int x1 = std::min(r.x1, static_cast<int>(std::ceil(std::max(s.a[0], s.b[0]) + reach)));
        y0 = std::max(y0, static_cast<int>(std::floor(std::min(s.a[1], s.b[1]) - reach)));
        y1 = std::min(y1, static_cast<int>(std::ceil(std::max(s.a[1], s.b[1]) + reach)));
        const vec2 ab{s.b[0] - s.a[0], s.b[1] - s.a[1]};
        const double len2 = (ab[0] * ab[0]) + (ab[1] * ab[1]);
        for (int y = y0; y < y1; ++y)
        {
            for (int x = x0; x < x1; ++x)
            {
                const vec2 q{x + 0.5 - s.a[0], y + 0.5 - s.a[1]};
                const double t = len2 > 0.0 ? std::clamp(((q[0] * ab[0]) + (q[1] * ab[1])) / len2, 0.0, 1.0) : 0.0;
                const double dist = std::hypot(q[0] - (t * ab[0]), q[1] - (t * ab[1]));
                const double half = s.half_a + ((s.half_b - s.half_a) * t);
                // a line thinner than a pixel covers only its width, so Line Width 0 and tapered tips vanish
                const auto cover = static_cast<float>(std::clamp(half + 0.5 - dist, 0.0, std::min(1.0, 2.0 * half)));
                if (cover <= 0.0f)
                {
                    continue;
                }
                float* d = img.at(x, y);
                for (int k = 0; k < 3; ++k)
                {
                    d[k] = (s.color[k] * cover) + (d[k] * (1.0f - cover));
                }
                d[3] = cover + (d[3] * (1.0f - cover));
            }
        }
    }

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::frame& g = args.geometry;
        const core::image& src = args.src;
        const core::image& dst = args.dst;
        const core::buffer flow = core::flow::measure_since(args, v.whole(p::delay_frames), v.scalar(p::smoothness));
        const core::image& fl = flow.view();

        core::buffer lines(dst.bounds, 4);
        const core::image& li = lines.view();
        if (fl.data != nullptr)
        {
            const double spacing = std::max(1.0, g.to_px(v.scalar(p::spacing)));
            const double jitter = v.scalar(p::randomness) * spacing / 2.0;
            const std::uint32_t seed = core::noise::seed_bits(v.scalar(p::seed));
            const bool fixed = v.choice(p::length_mode) == 1;
            const double length = v.scalar(p::length);
            const double fixed_px = g.to_px(v.scalar(p::fixed_length));
            const double turn = v.scalar(p::rotate) * std::numbers::pi / 180.0;
            const double cos_turn = std::cos(turn);
            const double sin_turn = std::sin(turn);
            const bool centered = v.toggle(p::centered);
            const auto shape = static_cast<style>(v.choice(p::style));
            const double half = g.to_px(v.scalar(p::line_width)) / 2.0;
            const double tip = half * (1.0 - v.scalar(p::taper));
            const double threshold = g.to_px(v.scalar(p::threshold));
            const auto mode = static_cast<color_mode>(v.choice(p::color_mode));
            const auto& c1 = v.vec(p::color);
            const auto& c2 = v.vec(p::color_2);
            const double speed_range = g.to_px(v.scalar(p::speed_range));
            // keeps a wild Length from drawing over the whole frame for every vector
            const double longest = 4.0 * g.width;
            const core::rect& b = fl.bounds;

            const auto color_of = [&](const vec2& m, double speed, int x, int y) FFX_INLINE_LAMBDA -> core::color::rgb {
                const auto t = static_cast<float>(std::min(1.0, speed / speed_range));
                switch (mode)
                {
                case color_mode::solid:
                    break;
                case color_mode::direction:
                    // y up, so the hue turns the way the drawn line does on screen
                    return core::color::hsv_to_rgb(std::atan2(-m[1], m[0]) / (2.0 * std::numbers::pi), 1.0f, 1.0f);
                case color_mode::source: {
                    const float* px = src.at(x, y);
                    const float inv = px[3] > 0.0f ? 1.0f / px[3] : 0.0f;
                    return {px[0] * inv, px[1] * inv, px[2] * inv};
                }
                case color_mode::speed: {
                    core::color::rgb c{};
                    for (std::size_t k = 0; k < 3; ++k)
                    {
                        c[k] = core::color::lerp(static_cast<float>(c1[k]), static_cast<float>(c2[k]), t);
                    }
                    return c;
                }
                case color_mode::heat:
                    return heat(t);
                }
                return {static_cast<float>(c1[0]), static_cast<float>(c1[1]), static_cast<float>(c1[2])};
            };

            if (shape == style::heatmap)
            {
                core::parallel::for_pixels(li.bounds, [&](int x, int y) {
                    if (!b.contains(x, y))
                    {
                        return;
                    }
                    const float* f = fl.at(x, y);
                    const double speed = std::hypot(f[0], f[1]);
                    if (speed <= threshold)
                    {
                        return;
                    }
                    const vec2 m{(f[0] * cos_turn) - (f[1] * sin_turn), (f[0] * sin_turn) + (f[1] * cos_turn)};
                    const core::color::rgb c = color_of(m, speed, x, y);
                    // Speed Range is full strength, so slow motion fades out instead of cutting off
                    const auto cover = static_cast<float>(std::min(1.0, speed / speed_range));
                    float* d = li.at(x, y);
                    std::transform(c.begin(), c.end(), d, [cover](float k) { return k * cover; });
                    d[3] = cover;
                });
            }
            else
            {
                // the grid is pinned to the frame centre, so it holds still when the source bounds change
                const auto strokes_at = [&](double i, double j, auto&& emit) FFX_INLINE_LAMBDA {
                    const vec2 base{g.cx + (i * spacing), g.cy + (j * spacing)};
                    const std::uint32_t h = core::noise::combine(
                        core::noise::combine(seed, static_cast<std::uint32_t>(static_cast<std::int64_t>(i))),
                        static_cast<std::uint32_t>(static_cast<std::int64_t>(j)));
                    const vec2 a{base[0] + (jitter * core::noise::signed_unit(h)),
                                 base[1] + (jitter * core::noise::signed_unit(core::noise::hash(h)))};
                    const int ax = std::clamp(static_cast<int>(std::floor(a[0])), b.x0, b.x1 - 1);
                    const int ay = std::clamp(static_cast<int>(std::floor(a[1])), b.y0, b.y1 - 1);
                    const float* f = fl.at(ax, ay);
                    const double speed = std::hypot(f[0], f[1]);
                    if (speed <= threshold || speed == 0.0)
                    {
                        return;
                    }
                    const double size = fixed ? fixed_px : std::clamp(length * speed, -longest, longest);
                    const double cs = cos_turn * size / speed;
                    const double sn = sin_turn * size / speed;
                    const vec2 m{(f[0] * cs) - (f[1] * sn), (f[0] * sn) + (f[1] * cs)};

                    stroke s{.a = a, .b = a, .half_a = half, .half_b = half, .color = color_of(m, speed, ax, ay)};

                    if (shape == style::dots)
                    {
                        s.half_a = s.half_b = std::max(half, std::abs(size) / 2.0);
                        emit(s);
                        return;
                    }
                    if (centered)
                    {
                        s.a = {a[0] - (m[0] / 2.0), a[1] - (m[1] / 2.0)};
                    }
                    s.b = {s.a[0] + m[0], s.a[1] + m[1]};
                    s.half_b = tip;
                    emit(s);
                    if (shape == style::arrows)
                    {
                        // two barbs a third of the line long, 25 degrees off it
                        constexpr double BARB = 25.0 * std::numbers::pi / 180.0;
                        for (const double barb : {BARB, -BARB})
                        {
                            const double bc = std::cos(barb) / 3.0;
                            const double bs = std::sin(barb) / 3.0;
                            emit(stroke{
                                .a = s.b,
                                .b = {s.b[0] - ((m[0] * bc) - (m[1] * bs)), s.b[1] - ((m[0] * bs) + (m[1] * bc))},
                                .half_a = tip,
                                .half_b = tip,
                                .color = s.color});
                        }
                    }
                };

                const auto first = [&](int lo, double centre) { return std::ceil(((lo + 0.5) - centre) / spacing); };
                const double i0 = first(b.x0, g.cx);
                const double j0 = first(b.y0, g.cy);
                const int ni = std::max(0, static_cast<int>(std::ceil((b.x1 - g.cx) / spacing) - i0));
                const int nj = std::max(0, static_cast<int>(std::ceil((b.y1 - g.cy) / spacing) - j0));
                // the rows each point's strokes cover, and per grid row the union, so bands skip points out of reach
                // an empty extent runs backwards from the largest finite double to the lowest, so it reaches no
                // band and any real extent replaces it; finite, since fast-math builds assume infinity never occurs
                using extent = std::array<double, 2>;
                constexpr extent NONE{std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest()};
                std::vector<extent> points(static_cast<std::size_t>(ni) * static_cast<std::size_t>(nj), NONE);
                std::vector<extent> rows(static_cast<std::size_t>(nj), NONE);
                const auto cover = [](extent& c, const extent& add) {
                    c = {std::min(c[0], add[0]), std::max(c[1], add[1])};
                };
                core::parallel::for_range(0, nj, [&](int row_begin, int row_end) {
                    for (int jj = row_begin; jj < row_end; ++jj)
                    {
                        for (int ii = 0; ii < ni; ++ii)
                        {
                            extent& c = points[(static_cast<std::size_t>(jj) * ni) + ii];
                            strokes_at(i0 + ii, j0 + jj, [&](const stroke& s) FFX_INLINE_LAMBDA {
                                const double grow = std::max(s.half_a, s.half_b) + 1.0;
                                cover(c, {std::min(s.a[1], s.b[1]) - grow, std::max(s.a[1], s.b[1]) + grow});
                            });
                            cover(rows[jj], c);
                        }
                    }
                });

                // bands of rows draw in parallel; inside a band strokes go down in grid order, so overlaps match
                constexpr int BAND = 32;
                const core::rect& r = li.bounds;
                const int bands = (r.height() + BAND - 1) / BAND;
                core::parallel::for_range(0, bands, [&](int first_band, int last_band) {
                    for (int band = first_band; band < last_band; ++band)
                    {
                        const int y0 = r.y0 + (band * BAND);
                        const int y1 = std::min(r.y1, y0 + BAND);
                        const auto reaches = [&](const extent& c) { return c[0] < y1 && c[1] > y0; };
                        for (int jj = 0; jj < nj; ++jj)
                        {
                            if (!reaches(rows[jj]))
                            {
                                continue;
                            }
                            for (int ii = 0; ii < ni; ++ii)
                            {
                                if (reaches(points[(static_cast<std::size_t>(jj) * ni) + ii]))
                                {
                                    strokes_at(i0 + ii, j0 + jj,
                                               [&](const stroke& s) FFX_INLINE_LAMBDA { draw(li, s, y0, y1); });
                                }
                            }
                        }
                    }
                });
            }
        }

        const auto opacity = v.scalar_f(p::opacity);
        const auto out = static_cast<output>(v.choice(p::output));
        core::parallel::for_pixels(dst.bounds, [&](int x, int y) {
            float* d = dst.at(x, y);
            const float* l = li.at(x, y);
            const float cover = l[3] * opacity;
            const float* s = out != output::only && src.bounds.contains(x, y) ? src.at(x, y) : nullptr;
            for (int k = 0; k < 4; ++k)
            {
                const float base = s != nullptr ? s[k] : 0.0f;
                const float keep = out == output::add && k < 3 ? 1.0f : 1.0f - cover;
                d[k] = (l[k] * opacity) + (base * keep);
            }
        });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_flowvectors",
            .name = "f_flowvectors",
            .category = "Functional Time",
            .description = "Draws the motion of the clip as a grid of lines, arrows or dots, or as a heatmap.",
            .params = PARAMS,
            .mask_input = "",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
            .frame_offsets = frame_offsets,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::flowvectors
