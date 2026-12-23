#include "core/glow.hpp"
#include "core/color.hpp"
#include "core/noise.hpp"
#include "core/rows.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <cmath>

namespace functional_fx_suite::core::glow
{
    using simd::f4;

    buffer source(const render_args& args, const image* matte, double from_alpha)
    {
        const rect& b = args.src.bounds;
        buffer out = buffer::uninitialized(b, 4);
        const image& o = out.view();
        const auto t = static_cast<float>(from_alpha);
        const rect matted = matte != nullptr ? b.intersected(matte->bounds) : rect{};
        rows::each(b, [&](int y) {
            const float* s = args.src.at(b.x0, y);
            float* d = o.at(b.x0, y);
            for (std::ptrdiff_t i = 0; i < static_cast<std::ptrdiff_t>(b.width()) * 4; i += 4)
            {
                const f4 v = simd::load4(s + i);
                simd::store4(d + i, v + ((v[3] - v) * t));
            }
            if (matted.empty() || y < matted.y0 || y >= matted.y1)
            {
                return;
            }
            const float* m = matte->at(matted.x0, y);
            d = o.at(matted.x0, y);
            const bool color = matte->channels == 3;
            for (int x = 0; x < matted.width(); ++x)
            {
                const float* q = m + (static_cast<std::ptrdiff_t>(x) * matte->channels);
                d[x * 4] *= q[0];
                d[(x * 4) + 1] *= q[color ? 1 : 0];
                d[(x * 4) + 2] *= q[color ? 2 : 0];
            }
        });
        return out;
    }

    // hotspots at one pixel, whose fourth value stays as it is
    FFX_INLINE static f4 hotspot(const f4& v, const f4& level)
    {
        const f4 over = simd::max(v - level, f4{});
        const f4 lit = simd::max(v, f4{});
        const float excess = over[0] + over[1] + over[2];
        const float total = lit[0] + lit[1] + lit[2];
        const float k = excess > 0.0f && total > 0.0f ? excess / total : 0.0f;
        return simd::with_alpha(v * k, v);
    }

    void hotspots(const image& img, const rgb& th)
    {
        const f4 level{static_cast<float>(th[0]), static_cast<float>(th[1]), static_cast<float>(th[2]), 0.0f};
        const rect& b = img.bounds;
        rows::each(b, [&, level](int y) {
            float* p = img.at(b.x0, y);
            if (img.channels == 3)
            {
                for (int x = 0; x < b.width(); ++x, p += 3)
                {
                    const f4 v = hotspot(f4{p[0], p[1], p[2], 0.0f}, level);
                    p[0] = v[0];
                    p[1] = v[1];
                    p[2] = v[2];
                }
                return;
            }
            for (int x = 0; x < b.width(); ++x, p += 4)
            {
                simd::store4(p, hotspot(simd::load4(p), level));
            }
        });
    }

    void threshold(const image& img, const rgb& th)
    {
        if (th[0] == 0.0 && th[1] == 0.0 && th[2] == 0.0)
        {
            return;
        }
        constexpr double MIN_HEADROOM = 1.0 / 128.0;
        const auto k = static_cast<float>(1.0 / std::max(MIN_HEADROOM, 1.0 - std::ranges::min(th)));
        const f4 level{static_cast<float>(th[0]), static_cast<float>(th[1]), static_cast<float>(th[2]), 0.0f};
        const rect& b = img.bounds;
        rows::each(b, [&, level](int y) {
            float* p = img.at(b.x0, y);
            for (std::ptrdiff_t i = 0; i < static_cast<std::ptrdiff_t>(b.width()) * 4; i += 4)
            {
                const f4 v = simd::load4(p + i);
                const f4 over = simd::max(v - level, f4{});
                const f4 lit = simd::max(v, f4{});
                const float excess = k * (over[0] + over[1] + over[2]);
                const float total = lit[0] + lit[1] + lit[2];
                // only ever darkens: bright cores keep their own value
                const float scale = excess <= 0.0f || total <= 0.0f ? 0.0f : total > excess ? excess / total : 1.0f;
                simd::store4(p + i, simd::with_alpha(v * scale, v));
            }
        });
    }

    void blur_channels(const image& img, const rgb& amount_x, const rgb& amount_y, const rgb& gain, blur::edge mode)
    {
        if (img.bounds.empty())
        {
            return;
        }
        const auto same = [](const rgb& v) { return v[0] == v[1] && v[1] == v[2]; };
        if (same(amount_x) && same(amount_y))
        {
            blur::gaussian(img, img, amount_x[0], amount_y[0], mode, 3);
        }
        else
        {
            for (int c = 0; c < 3; ++c)
            {
                const image plane{img.data + c, img.bounds, img.stride, img.channels};
                blur::gaussian(plane, plane, amount_x[c], amount_y[c], mode, 1);
            }
        }
        if (gain[0] == 1.0 && gain[1] == 1.0 && gain[2] == 1.0)
        {
            return;
        }
        const std::array<float, 3> g{static_cast<float>(gain[0]), static_cast<float>(gain[1]),
                                     static_cast<float>(gain[2])};
        const rect& b = img.bounds;
        rows::each(b, [&, g](int y) {
            float* p = img.at(b.x0, y);
            for (int x = 0; x < b.width(); ++x, p += img.channels)
            {
                p[0] *= g[0];
                p[1] *= g[1];
                p[2] *= g[2];
            }
        });
    }

    atmosphere make_atmosphere(double amp, double freq, double detail, double seed, double speed, double time)
    {
        return {amp, freq, detail, noise::seed_bits(seed), speed * (time + 1.0) * 0.1};
    }

    void apply(const atmosphere& a, const image& img, const frame& f)
    {
        if (a.amp == 0.0)
        {
            return;
        }
        const rect& b = img.bounds;
        each_row(a, b, f, [&](int y, const float* k) {
            float* v = img.at(b.x0, y);
            for (int x = 0; x < b.width(); ++x)
            {
                v[x * 4] *= k[x];
                v[(x * 4) + 1] *= k[x];
                v[(x * 4) + 2] *= k[x];
            }
        });
    }

    FFX_INLINE static f4 screened(const f4& a, const f4& b)
    {
        return simd::max(a + b - (a * b), simd::max(a, b));
    }
    FFX_INLINE static f4 overlaid(const f4& a, const f4& b)
    {
        f4 r;
        for (int c = 0; c < 4; ++c)
        {
            r[c] = color::overlay_super(a[c], b[c]);
        }
        return r;
    }

    // one glow over one base, all four channels
    template <combine MODE> FFX_INLINE static f4 blend(const f4& g, const f4& base, bool mult_overlay)
    {
        if constexpr (MODE == combine::mult)
        {
            return mult_overlay ? overlaid(g * base, base) : g * base;
        }
        else if constexpr (MODE == combine::add)
        {
            return g + base;
        }
        else if constexpr (MODE == combine::screen)
        {
            return screened(g, base);
        }
        else if constexpr (MODE == combine::difference)
        {
            const f4 d = g - base;
            return simd::with_alpha(simd::max(d, f4{} - d), g + base - (g * base));
        }
        else
        {
            return overlaid(g, base);
        }
    }

    FFX_INLINE static f4 lerp(const f4& a, const f4& b, float t)
    {
        return a + ((b - a) * t);
    }
    // the pixel at (x, y), transparent outside the image
    FFX_INLINE static f4 read(const image& img, int x, int y)
    {
        return img.bounds.contains(x, y) ? simd::load4(img.at(x, y)) : f4{};
    }

    template <combine MODE>
    static void composite_as(const render_args& args, const image& source, const image& glow,
                             const composite_settings& c)
    {
        const auto affect_alpha = static_cast<float>(c.affect_alpha);
        const auto light = static_cast<float>(c.light_bg);
        const auto scale_source = static_cast<float>(c.scale_source);
        const auto scale_background = static_cast<float>(c.scale_background);
        const float under = color::screen_super(static_cast<float>(c.glow_under_source), light);
        const image* bg = args.background;
        const rect& b = args.dst.bounds;
        rect inside = b.intersected(source.bounds).intersected(glow.bounds);
        if (bg != nullptr)
        {
            inside = inside.intersected(bg->bounds);
        }
        const auto pixel = [=](const f4& s, const f4& g3, const f4& behind) {
            const f4 back = simd::with_alpha(behind * scale_background, behind);
            // Light Background tints the glow by twice the background (or the source)
            const f4& tint = bg != nullptr ? behind : s;
            f4 g = g3 * (1.0f + (((2.0f * tint) - 1.0f) * light));
            g[3] = std::max(std::max(g[0], g[1]), g[2]) * affect_alpha;
            const f4 src = s * scale_source;
            const float through = 1.0f - src[3];
            f4 r{};
            if (under != 1.0f)
            {
                const f4 on = src + (back * through);
                r = lerp(blend<MODE>(g, on, c.mult_overlay), on + g, light);
            }
            if (under != 0.0f)
            {
                const f4 below = lerp(blend<MODE>(g, back, c.mult_overlay), back + g, light);
                r = lerp(r, src + (below * through), under);
            }
            return r;
        };
        rows::each(b, [&](int y) {
            const auto slow = [&](int x_begin, int x_end) {
                for (int x = x_begin; x < x_end; ++x)
                {
                    simd::store4(args.dst.at(x, y),
                                 pixel(read(source, x, y), read(glow, x, y), bg != nullptr ? read(*bg, x, y) : f4{}));
                }
            };
            if (inside.empty() || y < inside.y0 || y >= inside.y1)
            {
                slow(b.x0, b.x1);
                return;
            }
            slow(b.x0, inside.x0);
            slow(inside.x1, b.x1);
            float* d = args.dst.at(inside.x0, y);
            const float* s = source.at(inside.x0, y);
            const float* g = glow.at(inside.x0, y);
            const float* back = bg != nullptr ? bg->at(inside.x0, y) : nullptr;
            for (std::ptrdiff_t i = 0; i < static_cast<std::ptrdiff_t>(inside.width()) * 4; i += 4)
            {
                simd::store4(d + i, pixel(simd::load4(s + i), simd::load4(g + i),
                                          back != nullptr ? simd::load4(back + i) : f4{}));
            }
        });
    }

    void composite(const render_args& args, const image& source, const image& glow, const image& shown,
                   const composite_settings& c)
    {
        if (c.show)
        {
            const f4 opaque{0.0f, 0.0f, 0.0f, 1.0f};
            const rect& b = args.dst.bounds;
            rows::each(b, [&, opaque](int y) {
                for (int x = b.x0; x < b.x1; ++x)
                {
                    simd::store4(args.dst.at(x, y), simd::with_alpha(read(shown, x, y), opaque));
                }
            });
            return;
        }
        switch (c.mode)
        {
        case combine::mult:
            composite_as<combine::mult>(args, source, glow, c);
            break;
        case combine::add:
            composite_as<combine::add>(args, source, glow, c);
            break;
        case combine::screen:
            composite_as<combine::screen>(args, source, glow, c);
            break;
        case combine::difference:
            composite_as<combine::difference>(args, source, glow, c);
            break;
        case combine::overlay:
            composite_as<combine::overlay>(args, source, glow, c);
            break;
        }
    }
} // namespace functional_fx_suite::core::glow
