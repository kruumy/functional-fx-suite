#include "effects/liquidglass.hpp"
#include "core/blur.hpp"
#include "core/buffer.hpp"
#include "core/color.hpp"
#include "core/fastmath.hpp"
#include "core/rows.hpp"
#include "core/sample.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>
#include <vector>

namespace functional_fx_suite::effects::liquidglass
{
    enum class p : std::uint8_t
    {
        roundness,
        bevel,
        refraction,
        dispersion,
        frost,
        saturation,
        tint,
        tint_opacity,
        highlight,
        light_angle,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;
    // blur on the glass height, as a share of the bevel: it softens the seam a square corner's rim
    // folds along, and the pixel steps of the distances
    static constexpr double SEAM = 0.2;

    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::scalar(1, "roundness", "Roundness").value(0.03).range(0, UNBOUNDED).slider(0, 0.2),
        param::scalar(2, "bevel", "Bevel").value(0.04).range(0, UNBOUNDED).slider(0, 0.2),
        param::scalar(3, "refraction", "Refraction").value(0.03).range(-UNBOUNDED, UNBOUNDED).slider(-0.2, 0.2),
        param::scalar(4, "dispersion", "Dispersion").value(0.25).range(-UNBOUNDED, UNBOUNDED).slider(0, 1),
        param::scalar(5, "frost", "Frost").value(0).range(0, UNBOUNDED).slider(0, 1),
        param::scalar(6, "saturation", "Saturation").value(1.1).range(-2, 8).slider(0, 2),
        param::color(7, "tint", "Tint").value({1, 1, 1}),
        param::scalar(8, "tint_opacity", "Tint Opacity").value(0.05).range(0, 1),
        param::scalar(9, "highlight", "Highlight").value(0.25).range(0, UNBOUNDED).slider(0, 2),
        param::scalar(10, "light_angle", "Light Angle").value(135).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
    };

    // pixels a region grows by to cover `px`, capped so huge params can't overflow the rect
    static int reach(double px)
    {
        constexpr double MAX_REACH = 1 << 24;
        return static_cast<int>(std::ceil(std::clamp(px, 0.0, MAX_REACH))) + 2;
    }

    // the layer's coverage (any alpha at all), with corners rounded by thresholding a blur of it at one half,
    // antialiased over a pixel; the layer's own alpha multiplies it later, so faint layers keep their opacity
    static core::buffer outline(const core::image& src, const core::rect& r, double round_blur)
    {
        core::buffer out = core::buffer::uninitialized(r, 1);
        const core::image& o = out.view();
        const core::rect known = r.intersected(src.bounds);
        if (round_blur <= 0.0)
        {
            core::rows::each(r, [&](int y) {
                float* d = o.at(r.x0, y);
                std::fill_n(d, r.width(), 0.0f);
                if (known.empty() || y < known.y0 || y >= known.y1)
                {
                    return;
                }
                const float* s = src.at(known.x0, y);
                d += known.x0 - r.x0;
                for (int x = 0; x < known.width(); ++x)
                {
                    d[x] = s[(x * 4) + 3] > 0.0f ? 1.0f : 0.0f;
                }
            });
            return out;
        }
        // the rounding is smooth, so its blur runs on a grid of cells an eighth of its width, which keeps a big
        // Roundness from needing layer-sized buffers
        constexpr double CELLS_PER_BLUR = 8.0;
        const int s = std::max(static_cast<int>(round_blur / CELLS_PER_BLUR), 1);
        const auto cell = [s](int i) { return i >= 0 ? i / s : -((s - 1 - i) / s); };
        const auto cover = [&](const core::rect& f) {
            return core::rect{.x0 = cell(f.x0), .y0 = cell(f.y0), .x1 = cell(f.x1 - 1) + 1, .y1 = cell(f.y1 - 1) + 1};
        };
        const double amount = round_blur / s;
        // the blur runs its passes a full reach past the layer, or the edge would lose weight and creep in
        const int margin = core::blur::reach(amount);
        const core::rect grid = cover(r).grown(margin).intersected(cover(src.bounds).grown(margin)).united(cover(r));
        const core::buffer grid_buffer = core::buffer::uninitialized(grid, 1);
        const core::image& g = grid_buffer.view();
        const float share = 1.0f / static_cast<float>(s * s);
        const core::rect& sb = src.bounds;
        core::rows::each(grid, [&](int cy) {
            float* d = g.at(grid.x0, cy);
            std::fill_n(d, grid.width(), 0.0f);
            for (int y = std::max(cy * s, sb.y0); y < std::min((cy + 1) * s, sb.y1); ++y)
            {
                for (int cx = 0; cx < grid.width(); ++cx)
                {
                    const int x0 = std::max((grid.x0 + cx) * s, sb.x0);
                    const int x1 = std::min((grid.x0 + cx + 1) * s, sb.x1);
                    const float* p = x0 < x1 ? src.at(x0, y) + 3 : nullptr;
                    float sum = 0.0f;
                    for (int x = 0; x < x1 - x0; ++x)
                    {
                        sum += p[x * 4] > 0.0f ? 1.0f : 0.0f;
                    }
                    d[cx] += sum;
                }
            }
            for (int cx = 0; cx < grid.width(); ++cx)
            {
                d[cx] *= share;
            }
        });
        core::blur::gaussian(g, amount, amount);
        // the blur read back at full size, bilinearly: for each column of the output, and one more on either side, the
        // cell to the left and the share of the one to the right
        const int w = r.width() + 2;
        std::vector<int> left(static_cast<std::size_t>(w));
        std::vector<float> right_share(left.size());
        for (int x = 0; x < w; ++x)
        {
            const double at = ((r.x0 - 1 + x + 0.5) / s) - 0.5 - grid.x0;
            left[static_cast<std::size_t>(x)] = static_cast<int>(std::floor(at));
            right_share[static_cast<std::size_t>(x)] = static_cast<float>(at - std::floor(at));
        }
        core::parallel::for_range(r.y0, r.y1, [&](int y_begin, int y_end) {
            // cells past the grid are empty
            constexpr int PAD = 2;
            const int gw = grid.width();
            const core::memory::scratch<float> cells(static_cast<std::size_t>(gw) + (2 * PAD));
            const core::memory::scratch<float> store(static_cast<std::size_t>(w) * 3);
            std::fill_n(cells.data(), static_cast<std::size_t>(gw) + (2 * PAD), 0.0f);
            const auto read = [&](int y, float* row) FFX_INLINE_LAMBDA {
                const double at = ((y + 0.5) / s) - 0.5;
                const int above = static_cast<int>(std::floor(at));
                const auto t = static_cast<float>(at - above);
                const float* a = above >= grid.y0 && above < grid.y1 ? g.at(grid.x0, above) : nullptr;
                const float* b = above + 1 >= grid.y0 && above + 1 < grid.y1 ? g.at(grid.x0, above + 1) : nullptr;
                float* c = cells.data() + PAD;
                for (int x = 0; x < gw; ++x)
                {
                    c[x] = ((a != nullptr ? a[x] : 0.0f) * (1.0f - t)) + ((b != nullptr ? b[x] : 0.0f) * t);
                }
                const int* from = left.data();
                const float* share_of = right_share.data();
                for (int x = 0; x < w; ++x)
                {
                    const int i = std::clamp(from[x], -PAD, gw);
                    row[x] = c[i] + ((c[i + 1] - c[i]) * share_of[x]);
                }
            };
            std::array<float*, 3> row{store.data(), store.data() + w,
                                      store.data() + (static_cast<std::ptrdiff_t>(w) * 2)};
            read(y_begin - 1, row[0]);
            read(y_begin, row[1]);
            for (int y = y_begin; y < y_end; ++y)
            {
                read(y + 1, row[2]);
                const float* up = row[0] + 1;
                const float* v = row[1] + 1;
                const float* down = row[2] + 1;
                float* d = o.at(r.x0, y);
                for (int x = 0; x < w - 2; ++x)
                {
                    const float slope = 0.5f * core::fastmath::hypot(v[x + 1] - v[x - 1], down[x] - up[x]);
                    d[x] = std::clamp(0.5f + ((v[x] - 0.5f) / std::max(slope, 1e-3f)), 0.0f, 1.0f);
                }
                std::rotate(row.begin(), row.begin() + 1, row.end());
            }
        });
        return out;
    }

    // stands in for "no outside pixel in reach"; finite so fast-math builds keep it
    static constexpr float FAR = 1e20f;

    // squared distance transform of one line in place (Felzenszwalb-Huttenlocher): each entry becomes the least
    // (i - j)^2 + f[j]; entries at FAR are not sites
    static void distance_line(std::span<float> f, std::vector<int>& sites, std::vector<double>& bounds,
                              std::vector<float>& line)
    {
        const int n = static_cast<int>(f.size());
        sites.resize(n);
        bounds.resize(n + 1);
        const auto cross = [&](int q, int r) {
            return ((f[q] + (static_cast<double>(q) * q)) - (f[r] + (static_cast<double>(r) * r))) / (2.0 * (q - r));
        };
        int k = -1;
        for (int q = 0; q < n; ++q)
        {
            if (f[q] >= FAR)
            {
                continue;
            }
            double s = -1e30;
            while (k >= 0 && (s = cross(q, sites[k])) <= bounds[k])
            {
                --k;
            }
            ++k;
            sites[k] = q;
            bounds[k] = k == 0 ? -1e30 : s;
            bounds[k + 1] = 1e30;
        }
        if (k < 0)
        {
            return;
        }
        line.assign(f.begin(), f.end());
        for (int q = 0, j = 0; q < n; ++q)
        {
            while (bounds[j + 1] < q)
            {
                ++j;
            }
            const double dq = q - sites[j];
            f[q] = static_cast<float>(std::min((dq * dq) + line[sites[j]], static_cast<double>(FAR)));
        }
    }

    // distance in pixels from each pixel centre inside the outline (rounded coverage at least one half) to its edge, or
    // anything from `enough` up where it is at least that
    static core::buffer edge_distance(const core::image& shape, const core::rect& r, double enough)
    {
        core::buffer out = core::buffer::uninitialized(r, 1);
        const core::image& o = out.view();
        // up and down first: rows to the nearest outside pixel in the same column, squared
        const auto most = static_cast<float>(std::min(std::ceil(enough) + 1.0, 1e6));
        core::parallel::for_range(r.x0, r.x1, [&](int x_begin, int x_end) {
            const int n = x_end - x_begin;
            for (int y = r.y0; y < r.y1; ++y)
            {
                const float* s = shape.at(x_begin, y);
                float* d = o.at(x_begin, y);
                const float* above = y > r.y0 ? o.at(x_begin, y - 1) : nullptr;
                for (int x = 0; x < n; ++x)
                {
                    const float next = above != nullptr ? std::min(above[x] + 1.0f, most) : most;
                    d[x] = s[x] >= 0.5f ? next : 0.0f;
                }
            }
            for (int y = r.y1 - 2; y >= r.y0; --y)
            {
                float* d = o.at(x_begin, y);
                const float* below = o.at(x_begin, y + 1);
                for (int x = 0; x < n; ++x)
                {
                    d[x] = std::min(d[x], below[x] + 1.0f);
                }
            }
        });
        core::parallel::for_range(r.y0, r.y1, [&](int y_begin, int y_end) {
            std::vector<int> sites;
            std::vector<double> bounds;
            std::vector<float> line;
            for (int y = y_begin; y < y_end; ++y)
            {
                float* d = o.at(r.x0, y);
                float nearest = most;
                for (int x = 0; x < r.width(); ++x)
                {
                    nearest = std::min(nearest, d[x]);
                    d[x] = d[x] >= most ? FAR : d[x] * d[x];
                }
                if (nearest < most)
                {
                    distance_line(std::span<float>(d, r.width()), sites, bounds, line);
                }
                // the edge lies half a pixel past the last outside pixel centre
                for (int x = 0; x < r.width(); ++x)
                {
                    d[x] = d[x] >= FAR ? FAR : std::max(std::sqrt(d[x]) - 0.5f, 0.0f);
                }
            }
        });
        return out;
    }

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::frame& f = args.geometry;
        const core::rect& d = args.dst.bounds;

        // the glass rises over a bevel's width from the outline's edge, so the rim keeps the outline's corners
        const double bevel_px = f.to_px(v.scalar(p::bevel));
        // past half the layer's shorter side the corners can't get any rounder nor the seam any softer; the caps
        // keep the blurs' margins, and so their memory, within the layer's size
        const double half_side = 0.5 * std::max(std::min(args.src.bounds.width(), args.src.bounds.height()), 0);
        const double round_blur = std::min(f.to_px(v.scalar(p::roundness)) * 0.75, half_side);
        const double smooth = std::clamp(bevel_px * SEAM, 1.5, std::max(half_side, 1.5));
        const core::rect smooth_rect = d.grown(1 + core::blur::reach(smooth));
        // everything a pixel past the layer is outside the glass, so no region needs to reach further than that
        const core::rect layer = args.src.bounds.grown(2);
        const core::rect distance_rect = smooth_rect.grown(reach(bevel_px)).intersected(layer).united(smooth_rect);
        const core::buffer shape = outline(args.src, distance_rect, round_blur);
        const core::buffer distance = edge_distance(shape.view(), distance_rect, bevel_px + 1.0);

        // glass height in pixels: a quarter circle from the edge up to the flat top, smoothed so the
        // pixel-stepped distances don't ripple the refraction
        const core::buffer height_buffer = core::buffer::uninitialized(smooth_rect, 1);
        const core::image& height = height_buffer.view();
        const auto bevel = static_cast<float>(bevel_px);
        core::rows::each(height.bounds, [&](int y) {
            const float* dist = distance.view().at(height.bounds.x0, y);
            float* h = height.at(height.bounds.x0, y);
            for (int x = 0; x < height.bounds.width(); ++x)
            {
                const float t = bevel > 0.0f ? std::min(dist[x] / bevel, 1.0f) : 1.0f;
                h[x] = bevel * std::sqrt(t * (2.0f - t));
            }
        });
        core::blur::gaussian(height, smooth, smooth, core::blur::edge::reflect);

        const double refraction_px = f.to_px(v.scalar(p::refraction));
        const double dispersion = v.scalar(p::dispersion);
        const double frost = core::blur::amount_px(v.scalar(p::frost), f);
        const core::rect frost_rect =
            d.grown(reach((std::abs(refraction_px) * (1.0 + std::abs(dispersion))) + (frost * 4.0 / 3.0)))
                .intersected(args.src.bounds);
        core::buffer frosted;
        if (frost > 0.0 && !frost_rect.empty())
        {
            const core::image region{.data = args.src.at(frost_rect.x0, frost_rect.y0),
                                     .bounds = frost_rect,
                                     .stride = args.src.stride,
                                     .channels = args.src.channels};
            frosted = core::buffer::uninitialized(frost_rect, 4);
            core::blur::gaussian(region, frosted.view(), frost, frost, core::blur::edge::transparent, 4);
        }
        const core::image& behind = frosted.view_if_set() != nullptr ? frosted.view() : args.src;

        const auto saturation = static_cast<float>(v.scalar(p::saturation));
        const auto& tint = v.vec(p::tint);
        const auto tint_opacity = static_cast<float>(v.scalar(p::tint_opacity));
        const double highlight = v.scalar(p::highlight);
        const double angle = v.scalar(p::light_angle) * std::numbers::pi / 180.0;
        const double lx = std::cos(angle);
        const double ly = -std::sin(angle);

        const auto light = static_cast<float>(highlight);
        const auto light_x = static_cast<float>(lx);
        const auto light_y = static_cast<float>(ly);
        const core::rect in = core::rows::clear_outside(args.dst, args.src.bounds);
        core::parallel::for_range(in.y0, in.y1, [&](int y_begin, int y_end) {
            using core::simd::f4;
            const int w = in.width();
            const core::memory::scratch<float> work(static_cast<std::size_t>(w) * 4);
            float* cover = work.data();
            float* normal_x = cover + w;
            float* normal_y = normal_x + w;
            float* shine = normal_y + w;
            const f4 paint{static_cast<float>(tint[0]), static_cast<float>(tint[1]), static_cast<float>(tint[2]), 0.0f};
            for (int y = y_begin; y < y_end; ++y)
            {
                const float* s = args.src.at(in.x0, y);
                const float* outline_row = shape.view().at(in.x0, y);
                const float* h = height.at(in.x0, y);
                const float* up = height.at(in.x0, y - 1);
                const float* down = height.at(in.x0, y + 1);
                for (int x = 0; x < w; ++x)
                {
                    cover[x] = outline_row[x] * std::clamp(s[(x * 4) + 3], 0.0f, 1.0f);
                    const float gx = 0.5f * (h[x + 1] - h[x - 1]);
                    const float gy = 0.5f * (down[x] - up[x]);
                    const float steep = (gx * gx) + (gy * gy);
                    const float inv = 1.0f / std::sqrt(1.0f + steep);
                    // the surface normal's xy points outward; positive refraction draws the rim's image in from the
                    // middle
                    const float nx = -gx * inv;
                    const float ny = -gy * inv;
                    const float slope = std::sqrt(steep) * inv;
                    // a bright rim facing the light, a dimmer one opposite and a faint one all around
                    const float facing = slope > 0.0f ? ((nx * light_x) + (ny * light_y)) / slope : 0.0f;
                    const float cube = facing * facing * facing;
                    const float lobe = cube > 0.0f ? cube : -0.6f * cube;
                    normal_x[x] = nx;
                    normal_y[x] = ny;
                    shine[x] = light * slope * slope * slope * slope * (lobe + 0.2f);
                }
                float* out = args.dst.at(in.x0, y);
                for (int x = 0; x < w; ++x, out += 4)
                {
                    const float m = cover[x];
                    if (m <= 0.0f)
                    {
                        core::simd::store4(out, f4{});
                        continue;
                    }
                    // straight color per channel, so the transparent edge around the layer doesn't darken the rim; a
                    // sample that lands in a hole or past a thin stroke has no color, so the pixel keeps its own
                    core::color::rgb color{};
                    const double px = in.x0 + x + 0.5;
                    const double py = y + 0.5;
                    for (int ch = 0; ch < 3; ++ch)
                    {
                        const double k = refraction_px * (1.0 + dispersion * (ch - 1));
                        f4 c = core::sample::bilinear4(behind, px - (normal_x[x] * k), py - (normal_y[x] * k),
                                                       core::sample::wrap::none);
                        if (c[3] <= 0.0f)
                        {
                            c = core::sample::bilinear4(behind, px, py, core::sample::wrap::none);
                        }
                        color[ch] = c[3] > 0.0f ? c[ch] / c[3] : 0.0f;
                    }
                    color = core::color::sat_scale(color, saturation);
                    const f4 glass{color[0], color[1], color[2], 0.0f};
                    f4 lit = (glass + ((paint - glass) * tint_opacity) + shine[x]) * m;
                    lit[3] = m;
                    core::simd::store4(out, lit);
                }
            }
        });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_liquidglass",
            .name = "f_liquidglass",
            .category = "Functional Distort",
            .description = "Turns the clip into a pane of liquid glass: rounded corners, a curved rim that bends and "
                           "splits the image, and highlights along the edge.",
            .params = PARAMS,
            .mask_input = "",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::liquidglass
