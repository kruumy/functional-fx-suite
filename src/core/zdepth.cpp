#include "core/zdepth.hpp"
#include "core/blur.hpp"
#include "core/color.hpp"
#include "core/parallel.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <cmath>
#include <vector>

namespace functional_fx_suite::core::zdepth
{
    buffer depth(const render_args& args, bool white_near, bool use_alpha)
    {
        const image* zb = args.background;
        buffer out = buffer::uninitialized(args.src.bounds, 1);
        const image& o = out.view();
        const rect& b = o.bounds;
        const rect known = zb != nullptr ? b.intersected(zb->bounds) : rect{};
        const float none = white_near ? 1.0f : 0.0f;
        const float sign = white_near ? -1.0f : 1.0f;
        parallel::for_range(b.y0, b.y1, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                float* d = o.at(b.x0, y);
                if (known.empty() || y < known.y0 || y >= known.y1)
                {
                    std::fill_n(d, b.width(), none);
                    continue;
                }
                std::fill(d, d + (known.x0 - b.x0), none);
                std::fill(d + (known.x1 - b.x0), d + b.width(), none);
                d += known.x0 - b.x0;
                const float* q = zb->at(known.x0, y);
                for (int x = 0; x < known.width(); ++x)
                {
                    const float* p = q + (static_cast<std::ptrdiff_t>(x) * 4);
                    const float value = use_alpha ? p[3] : color::luma(p[0], p[1], p[2]);
                    d[x] = none + (sign * value);
                }
            }
        });
        return out;
    }

    void show_zone(const render_args& args, const image& z, double focal_depth, double depth_of_field)
    {
        const double d = std::max(0.001, depth_of_field / 2.0);
        const double lo = focal_depth - d;
        const double hi = focal_depth + d;
        const image& dst = args.dst;
        parallel::for_pixels(dst.bounds, [&](int x, int y) {
            float* o = dst.at(x, y);
            if (!args.src.bounds.contains(x, y))
            {
                std::fill_n(o, 4, 0.0f);
                return;
            }
            const float* s = args.src.at(x, y);
            const float zv = *z.at(x, y);
            const float sharp = std::clamp(zv, 0.0f, 1.0f) > lo && zv <= hi ? 0.5f : 0.0f;
            for (int c = 0; c < 3; ++c)
            {
                o[c] = color::screen_super(s[c] * 0.6f * (1.0f - sharp), sharp);
            }
            o[3] = s[3];
        });
    }

    buffer fog(const image& src, const image& z, float near, float far, const std::array<double, 3>& color)
    {
        const rect& b = src.bounds;
        buffer fogged = buffer::uninitialized(b, 4);
        const image& f = fogged.view();
        const std::array<float, 4> tint{static_cast<float>(color[0]), static_cast<float>(color[1]),
                                        static_cast<float>(color[2]), 1.0f};
        parallel::for_range(b.y0, b.y1, [&](int y_begin, int y_end) {
            const std::array<float, 4> tinted = tint;
            for (int y = y_begin; y < y_end; ++y)
            {
                const float* s = src.at(b.x0, y);
                const float* depth = z.at(b.x0, y);
                float* o = f.at(b.x0, y);
                for (int x = 0; x < b.width(); ++x)
                {
                    const float amount = std::clamp(color::dissolve(near, far, depth[x]), 0.0f, 1.0f);
                    const simd::f4 in = simd::load4(s + (static_cast<std::ptrdiff_t>(x) * 4));
                    // the tint's alpha of 1 leaves alpha alone
                    const simd::f4 to = simd::load4(tinted.data()) * in[3];
                    simd::store4(o + (static_cast<std::ptrdiff_t>(x) * 4), in + ((to - in) * amount));
                }
            }
        });
        return fogged;
    }

    // the rows of z whose depths belong to each layer: an empty range for layers without any
    struct row_range
    {
        int y0 = 0;
        int y1 = 0;
    };
    static std::vector<row_range> occupied_rows(const image& z, int count)
    {
        const rect& b = z.bounds;
        std::vector<row_range> out(static_cast<std::size_t>(count));
        if (b.empty())
        {
            return out;
        }
        // each row's depth range, then the layers it touches
        std::vector<std::array<float, 2>> range(static_cast<std::size_t>(b.height()));
        parallel::for_range(0, b.height(), [&](int begin, int end) {
            for (int y = begin; y < end; ++y)
            {
                const float* p = z.at(b.x0, b.y0 + y);
                float lo = 1.0f;
                float hi = 0.0f;
                for (int x = 0; x < b.width(); ++x)
                {
                    const float v = std::clamp(p[x], 0.0f, 1.0f);
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
                range[static_cast<std::size_t>(y)] = {lo, hi};
            }
        });
        for (int y = 0; y < b.height(); ++y)
        {
            const auto [lo, hi] = range[static_cast<std::size_t>(y)];
            const int first = static_cast<int>(std::floor(lo * static_cast<float>(count - 1)));
            const int last = static_cast<int>(std::ceil(hi * static_cast<float>(count - 1)));
            for (int k = first; k <= std::min(last, count - 1); ++k)
            {
                row_range& r = out[static_cast<std::size_t>(k)];
                r.y0 = r.y0 == r.y1 ? b.y0 + y : r.y0;
                r.y1 = b.y0 + y + 1;
            }
        }
        return out;
    }

    void composite(const render_args& args, const image& src, const image& z, const layers& settings,
                   const defocus_fn& defocus)
    {
        const int n = settings.count;
        const bool comp = settings.comp;
        const rect& b = src.bounds;
        const image& dst = args.dst;
        const rect overlap = b.intersected(dst.bounds);
        const buffer masked = comp ? buffer::uninitialized(b, 4) : buffer{};
        const buffer blurred = buffer::uninitialized(b, 4);
        // dst is the accumulator; outside the source it stays transparent
        parallel::for_range(dst.bounds.y0, dst.bounds.y1, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                std::fill_n(dst.at(dst.bounds.x0, y), static_cast<std::size_t>(dst.bounds.width()) * 4, 0.0f);
            }
        });
        if (overlap.empty())
        {
            return;
        }
        const std::vector<row_range> occupied = occupied_rows(z, n);

        // far layers first so nearer ones composite over them
        for (int k = n - 1; k >= 0; --k)
        {
            const row_range& rows = occupied[static_cast<std::size_t>(k)];
            if (rows.y0 == rows.y1)
            {
                continue;
            }
            const double d = static_cast<double>(k) / (n - 1);
            // blur grows with the distance outside the in-focus zone
            const double out_of_focus = focus_distance(settings, d);
            // each depth belongs to its two nearest layers by a tent weight
            const auto top = static_cast<float>(n - 1);
            const auto weight = [top, at = static_cast<float>(k)](float depth) {
                const float u = std::clamp(depth, 0.0f, 1.0f) * top;
                return std::max(0.0f, 1.0f - std::abs(u - at));
            };
            if (comp)
            {
                parallel::for_range(b.y0, b.y1, [&](int y_begin, int y_end) {
                    for (int y = y_begin; y < y_end; ++y)
                    {
                        const float* s = src.at(b.x0, y);
                        const float* depth = z.at(b.x0, y);
                        float* o = masked.view().at(b.x0, y);
                        for (int x = 0; x < b.width(); ++x)
                        {
                            const std::ptrdiff_t i = static_cast<std::ptrdiff_t>(x) * 4;
                            simd::store4(o + i, simd::load4(s + i) * weight(depth[x]));
                        }
                    }
                });
            }
            const int y0 = comp ? overlap.y0 : std::max(rows.y0, overlap.y0);
            const int y1 = comp ? overlap.y1 : std::min(rows.y1, overlap.y1);
            if (y0 >= y1)
            {
                continue;
            }
            const image& layer = defocus(comp ? masked.view() : src, blurred.view(), out_of_focus, y0, y1);
            parallel::for_range(y0, y1, [&](int y_begin, int y_end) {
                for (int y = y_begin; y < y_end; ++y)
                {
                    const float* s = layer.at(overlap.x0, y);
                    const float* depth = z.at(overlap.x0, y);
                    float* a = dst.at(overlap.x0, y);
                    for (int x = 0; x < overlap.width(); ++x)
                    {
                        const std::ptrdiff_t i = static_cast<std::ptrdiff_t>(x) * 4;
                        const simd::f4 over = simd::load4(s + i);
                        const simd::f4 behind = simd::load4(a + i);
                        // comp: the layer over what is behind it; interp: each pixel mixes the layers around its depth
                        simd::store4(a + i,
                                     comp ? over + (behind * (1.0f - over[3])) : behind + (over * weight(depth[x])));
                    }
                }
            });
        }
    }

    const image& blur_layer(const image& in, const image& out, double amount_x, double amount_y, int y_begin, int y_end)
    {
        if (amount_x == 0.0 && amount_y == 0.0)
        {
            return in;
        }
        // rows the needed ones don't see can be left out, which moves the blur's edges out of reach
        const int reach = std::min(blur::reach(amount_y), out.bounds.height());
        const int y0 = std::max(out.bounds.y0, y_begin - reach);
        const int y1 = std::min(out.bounds.y1, y_end + reach);
        const image part{out.at(out.bounds.x0, y0), rect{out.bounds.x0, y0, out.bounds.x1, y1}, out.stride,
                         out.channels};
        blur::gaussian(in, part, amount_x, amount_y, blur::edge::reflect, 4);
        return out;
    }
} // namespace functional_fx_suite::core::zdepth
