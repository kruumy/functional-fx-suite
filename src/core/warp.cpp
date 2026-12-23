#include "core/warp.hpp"
#include "core/color.hpp"
#include "core/edges.hpp"
#include <algorithm>

namespace functional_fx_suite::core::warp
{
    static constexpr int MAX_LEVELS = 16;

    source::source(const image& src, sample::wrap mode, bool filter)
        : pyramid_(src, MAX_LEVELS), mode_(mode), filter_(filter)
    {
    }

    void apply(const render_args& args, const image& field, const source& s)
    {
        apply_rows(args, field_rows{&field}, s);
    }

    buffer lens(const render_args& args, double blur, double scale)
    {
        const image& in = args.background != nullptr ? *args.background : args.src;
        buffer out(in.bounds, 1);
        const image& o = out.view();
        parallel::for_pixels(o.bounds, [&](int x, int y) {
            const float* p = in.at(x, y);
            *o.at(x, y) = color::luma(p[0], p[1], p[2]);
        });
        edges::prepare(o, blur, scale, args.geometry);
        return out;
    }

    vec2 lens_gradient(const image& lens, int x, int y)
    {
        const rect& b = lens.bounds;
        if (b.width() <= 0 || b.height() <= 0)
        {
            return {};
        }
        const auto [gx, gy] = edges::gradient(lens, std::clamp(x, b.x0, b.x1 - 1), std::clamp(y, b.y0, b.y1 - 1), 0);
        return {gx, gy};
    }

    buffer offsets(const render_args& args, const image& lens, const vec2& rel, const rotation& turn,
                   const image& matte)
    {
        const rect& d = args.dst.bounds;
        const rect area{d.x0, d.y0, d.x1 + 1, d.y1 + 1};
        buffer out = buffer::uninitialized(area, 2);
        // xy units to pixels, y down
        const double unit = args.geometry.width / XY_PER_FRAME_UNIT;
        const vec2 col0 = turn({rel[0] * unit, 0.0});
        const vec2 col1 = turn({0.0, rel[1] * unit});
        const std::array<float, 4> m{static_cast<float>(col0[0]), static_cast<float>(col1[0]),
                                     static_cast<float>(-col0[1]), static_cast<float>(-col1[1])};
        const rect& b = lens.bounds;
        // the columns with a neighbour on either side
        const int x0 = std::clamp(b.x0 + 1, area.x0, area.x1);
        const int x1 = b.empty() ? x0 : std::clamp(b.x1 - 1, x0, area.x1);
        parallel::for_range(area.y0, area.y1, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                float* o = out.view().row(y);
                const auto edge = [&](int x) {
                    const vec2 g = lens_gradient(lens, x, y);
                    const auto gx = static_cast<float>(g[0]);
                    const auto gy = static_cast<float>(g[1]);
                    o[2 * x] = (m[0] * gx) + (m[1] * gy);
                    o[(2 * x) + 1] = (m[2] * gx) + (m[3] * gy);
                };
                for (int x = area.x0; x < x0; ++x)
                {
                    edge(x);
                }
                if (x0 < x1)
                {
                    const int at = std::clamp(y, b.y0, b.y1 - 1);
                    const int above = std::max(at - 1, b.y0);
                    const int below = std::min(at + 1, b.y1 - 1);
                    const float* c = lens.row(at);
                    const float* up = lens.row(above);
                    const float* down = lens.row(below);
                    const float k = below - above == 1 ? 2.0f : 1.0f;
                    for (int x = x0; x < x1; ++x)
                    {
                        const float gx = c[x + 1] - c[x - 1];
                        const float gy = (up[x] - down[x]) * k;
                        o[2 * x] = (m[0] * gx) + (m[1] * gy);
                        o[(2 * x) + 1] = (m[2] * gx) + (m[3] * gy);
                    }
                }
                for (int x = x1; x < area.x1; ++x)
                {
                    edge(x);
                }
                if (matte.data != nullptr)
                {
                    for (int x = area.x0; x < area.x1; ++x)
                    {
                        const float k = warp::matte(matte, x, y);
                        o[2 * x] *= k;
                        o[(2 * x) + 1] *= k;
                    }
                }
            }
        });
        return out;
    }

    step_weights spectrum(int steps, std::span<const std::array<double, 3>, 3> colors, bool white_balance,
                          double brightness)
    {
        steps = std::max(steps, 2);
        // color1 at the first step, color2 halfway, color3 at the last
        const auto ramp = [steps](std::span<const std::array<double, 3>, 3> cs, int i, int c) {
            const double u = 2.0 * i / (steps - 1);
            const int k = u < 1.0 ? 0 : 1;
            return cs[k][c] + (cs[k + 1][c] - cs[k][c]) * (u - k);
        };
        // white balance divides by the colors' own totals; otherwise by those of red, green and blue, so the
        // default colors add up to white and custom ones keep their tint
        static constexpr std::array<std::array<double, 3>, 3> PRIMARIES{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        const std::span<const std::array<double, 3>, 3> norm = white_balance ? colors : std::span{PRIMARIES};
        step_weights w(static_cast<std::size_t>(steps));
        for (int c = 0; c < 3; ++c)
        {
            double total = 0.0;
            for (int i = 0; i < steps; ++i)
            {
                total += ramp(norm, i, c);
            }
            const double k = total != 0.0 ? brightness / total : 0.0;
            for (int i = 0; i < steps; ++i)
            {
                w[i][c] = static_cast<float>(ramp(colors, i, c) * k);
            }
        }
        std::ranges::for_each(w, [steps](std::array<float, 4>& i) { i[3] = 1.0f / static_cast<float>(steps); });
        return w;
    }
} // namespace functional_fx_suite::core::warp
