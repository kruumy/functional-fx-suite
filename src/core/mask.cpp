#include "core/mask.hpp"
#include "core/blur.hpp"
#include "core/color.hpp"
#include "core/rows.hpp"
#include <algorithm>

namespace functional_fx_suite::core::mask
{
    buffer build(const render_args& args, source mode, double blur_width, bool invert)
    {
        buffer out;
        if (args.mask == nullptr)
        {
            return out;
        }
        const int channels = mode == source::color ? 3 : 1;
        const double amount = blur::amount_px(blur_width, args.geometry);
        // margin so pixels near the edge of the area blur against their real neighbours
        const int margin = blur::reach(amount);
        const rect& s = args.src.bounds;
        out = buffer::uninitialized(s.grown(margin), channels);
        const image& m = out.view();
        const image& in = *args.mask;
        const rect& b = m.bounds;
        const rect known = b.intersected(in.bounds);
        const float none = invert ? 1.0f : 0.0f;
        const float sign = invert ? -1.0f : 1.0f;
        rows::each(b, [&](int y) {
            float* d = m.at(b.x0, y);
            if (known.empty() || y < known.y0 || y >= known.y1)
            {
                std::fill_n(d, static_cast<std::ptrdiff_t>(b.width()) * channels, none);
                return;
            }
            std::fill(d, m.at(known.x0, y), none);
            std::fill(m.at(known.x1, y), d + (static_cast<std::ptrdiff_t>(b.width()) * channels), none);
            d = m.at(known.x0, y);
            const float* p = in.at(known.x0, y);
            const int n = known.width();
            switch (mode)
            {
            case source::luma:
                for (int x = 0; x < n; ++x)
                {
                    d[x] = none + (sign * color::luma(p[x * 4], p[(x * 4) + 1], p[(x * 4) + 2]));
                }
                break;
            case source::alpha:
                for (int x = 0; x < n; ++x)
                {
                    d[x] = none + (sign * p[(x * 4) + 3]);
                }
                break;
            case source::color:
                for (int x = 0; x < n; ++x)
                {
                    for (int c = 0; c < 3; ++c)
                    {
                        d[(x * 3) + c] = none + (sign * p[(x * 4) + c]);
                    }
                }
                break;
            }
        });
        blur::gaussian(m, amount, amount);
        return out;
    }

    void dissolve(const render_args& args, const image& mask)
    {
        const image& dst = args.dst;
        const rect& b = dst.bounds;
        // the part with both a source and a mask, usually all of it
        const rect both = b.intersected(args.src.bounds).intersected(mask.bounds);
        rows::each(b, [&](int y) {
            const auto slow = [&](int x_begin, int x_end) {
                for (int x = x_begin; x < x_end; ++x)
                {
                    const float m = mask.bounds.contains(x, y) ? *mask.at(x, y) : 0.0f;
                    const float* s = args.src.bounds.contains(x, y) ? args.src.at(x, y) : nullptr;
                    float* d = dst.at(x, y);
                    for (int c = 0; c < 4; ++c)
                    {
                        d[c] = color::lerp(s != nullptr ? s[c] : 0.0f, d[c], m);
                    }
                }
            };
            if (both.empty() || y < both.y0 || y >= both.y1)
            {
                slow(b.x0, b.x1);
                return;
            }
            slow(b.x0, both.x0);
            slow(both.x1, b.x1);
            const float* m = mask.at(both.x0, y);
            const float* s = args.src.at(both.x0, y);
            float* d = dst.at(both.x0, y);
            for (int x = 0; x < both.width(); ++x)
            {
                for (int c = 0; c < 4; ++c)
                {
                    d[(x * 4) + c] = color::lerp(s[(x * 4) + c], d[(x * 4) + c], m[x]);
                }
            }
        });
    }

    void apply(const render_args& args, source mode, double blur_width, bool invert)
    {
        if (const buffer m = build(args, mode, blur_width, invert); m.view().data != nullptr)
        {
            dissolve(args, m.view());
        }
    }
} // namespace functional_fx_suite::core::mask
