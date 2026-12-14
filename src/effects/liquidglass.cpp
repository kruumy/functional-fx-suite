#include "effects/liquidglass.hpp"
#include "core/blur.hpp"
#include "core/buffer.hpp"
#include "core/color.hpp"
#include "core/parallel.hpp"
#include "core/sample.hpp"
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
        core::buffer out(r, 1);
        const core::image& o = out.view();
        const auto covered = [&](int x, int y) {
            return src.bounds.contains(x, y) && src.at(x, y)[3] > 0.0f ? 1.0f : 0.0f;
        };
        if (round_blur <= 0.0)
        {
            core::parallel::for_pixels(r, [&](int x, int y) { *o.at(x, y) = covered(x, y); });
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
        const core::rect grid =
            cover(r).grown(margin).intersected(cover(src.bounds).grown(margin)).united(cover(r));
        core::buffer grid_buffer(grid, 1);
        const core::image& g = grid_buffer.view();
        const auto area = static_cast<float>(s * s);
        core::parallel::for_pixels(grid, [&](int cx, int cy) {
            float sum = 0.0f;
            for (int y = cy * s; y < (cy + 1) * s; ++y)
            {
                for (int x = cx * s; x < (cx + 1) * s; ++x)
                {
                    sum += covered(x, y);
                }
            }
            *g.at(cx, cy) = sum / area;
        });
        core::blur::gaussian(g, amount, amount);
        const auto at = [&](int x, int y) {
            return core::sample::bilinear(g, (x + 0.5) / s, (y + 0.5) / s, core::sample::wrap::none)[0];
        };
        core::parallel::for_pixels(r, [&](int x, int y) {
            const float v = at(x, y);
            const float slope = 0.5f * std::hypot(at(x + 1, y) - at(x - 1, y), at(x, y + 1) - at(x, y - 1));
            *o.at(x, y) = std::clamp(0.5f + (v - 0.5f) / std::max(slope, 1e-3f), 0.0f, 1.0f);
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

    // distance in pixels from each pixel centre inside the outline (rounded coverage at least one half) to its edge
    static core::buffer edge_distance(const core::image& shape, const core::rect& r)
    {
        core::buffer out(r, 1);
        const core::image& o = out.view();
        core::parallel::for_pixels(r, [&](int x, int y) { *o.at(x, y) = *shape.at(x, y) >= 0.5f ? FAR : 0.0f; });
        core::parallel::for_range(r.x0, r.x1, [&](int x_begin, int x_end) {
            std::vector<float> column(r.height());
            std::vector<int> sites;
            std::vector<double> bounds;
            std::vector<float> line;
            for (int x = x_begin; x < x_end; ++x)
            {
                for (int y = r.y0; y < r.y1; ++y)
                {
                    column[y - r.y0] = *o.at(x, y);
                }
                distance_line(column, sites, bounds, line);
                for (int y = r.y0; y < r.y1; ++y)
                {
                    *o.at(x, y) = column[y - r.y0];
                }
            }
        });
        core::parallel::for_range(r.y0, r.y1, [&](int y_begin, int y_end) {
            std::vector<int> sites;
            std::vector<double> bounds;
            std::vector<float> line;
            for (int y = y_begin; y < y_end; ++y)
            {
                distance_line(std::span<float>(o.at(r.x0, y), r.width()), sites, bounds, line);
            }
        });
        // the edge lies half a pixel past the last outside pixel centre
        core::parallel::for_pixels(r, [&](int x, int y) {
            float* q = o.at(x, y);
            *q = *q >= FAR ? FAR : std::max(std::sqrt(*q) - 0.5f, 0.0f);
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
        const core::buffer distance = edge_distance(shape.view(), distance_rect);

        // glass height in pixels: a quarter circle from the edge up to the flat top, smoothed so the
        // pixel-stepped distances don't ripple the refraction
        core::buffer height_buffer(smooth_rect, 1);
        const core::image& height = height_buffer.view();
        core::parallel::for_pixels(height.bounds, [&](int x, int y) {
            const float dist = *distance.view().at(x, y);
            const float t = bevel_px > 0.0 ? std::min(dist / static_cast<float>(bevel_px), 1.0f) : 1.0f;
            *height.at(x, y) = static_cast<float>(bevel_px) * std::sqrt(t * (2.0f - t));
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
            frosted = core::buffer::copy_of(region);
            core::blur::gaussian(frosted.view(), frost, frost);
        }
        const core::image& behind = frosted.view_if_set() != nullptr ? frosted.view() : args.src;

        const auto saturation = static_cast<float>(v.scalar(p::saturation));
        const auto& tint = v.vec(p::tint);
        const auto tint_opacity = static_cast<float>(v.scalar(p::tint_opacity));
        const double highlight = v.scalar(p::highlight);
        const double angle = v.scalar(p::light_angle) * std::numbers::pi / 180.0;
        const double lx = std::cos(angle);
        const double ly = -std::sin(angle);

        core::parallel::for_pixels(d, [&](int x, int y) {
            float* out = args.dst.at(x, y);
            const float alpha = args.src.bounds.contains(x, y) ? std::clamp(args.src.at(x, y)[3], 0.0f, 1.0f) : 0.0f;
            const float m = *shape.view().at(x, y) * alpha;
            if (m <= 0.0f)
            {
                std::fill_n(out, 4, 0.0f);
                return;
            }

            const double gx = 0.5 * (*height.at(x + 1, y) - *height.at(x - 1, y));
            const double gy = 0.5 * (*height.at(x, y + 1) - *height.at(x, y - 1));
            const double len = std::sqrt(1.0 + gx * gx + gy * gy);
            // the surface normal's xy points outward; positive refraction draws the rim's image in from the middle
            const double nx = -gx / len;
            const double ny = -gy / len;
            const double slope = std::hypot(gx, gy) / len;

            // straight color per channel, so the transparent edge around the layer doesn't darken the rim; a sample
            // that lands in a hole or past a thin stroke has no color, so the pixel keeps its own
            const core::sample::pixel own = core::sample::bilinear(behind, x + 0.5, y + 0.5, core::sample::wrap::none);
            core::color::rgb color{};
            for (int ch = 0; ch < 3; ++ch)
            {
                const double k = refraction_px * (1.0 + dispersion * (ch - 1));
                core::sample::pixel s =
                    core::sample::bilinear(behind, x + 0.5 - nx * k, y + 0.5 - ny * k, core::sample::wrap::none);
                s = s[3] > 0.0f ? s : own;
                color[ch] = s[3] > 0.0f ? s[ch] / s[3] : 0.0f;
            }
            color = core::color::sat_scale(color, saturation);

            // a bright rim facing the light, a dimmer one opposite and a faint one all around
            const double facing = slope > 0.0 ? (nx * lx + ny * ly) / slope : 0.0;
            const double lobe = std::pow(std::max(facing, 0.0), 3.0) + 0.6 * std::pow(std::max(-facing, 0.0), 3.0);
            const auto shine = static_cast<float>(highlight * std::pow(slope, 4.0) * (lobe + 0.2));
            for (int ch = 0; ch < 3; ++ch)
            {
                out[ch] = (core::color::lerp(color[ch], static_cast<float>(tint[ch]), tint_opacity) + shine) * m;
            }
            out[3] = m;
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
