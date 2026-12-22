#pragma once

#include "core/blur.hpp"
#include "core/buffer.hpp"
#include "core/color.hpp"
#include "core/fastmath.hpp"
#include "core/noise.hpp"
#include "core/render_args.hpp"
#include "core/rows.hpp"
#include <algorithm>
#include <array>
#include <concepts>

namespace functional_fx_suite::core::psyko
{
    // the color, phase and mixing params shared by f_psykoblobs and f_psykostripes
    struct settings
    {
        std::array<double, 3> freq;  // freq_colors x Freq Red / Green / Blue
        std::array<double, 3> phase; // phase_start + Phase Red / Green / Blue + phase_speed x seconds
        std::array<float, 3> tint;   // brightness x color
        float saturation;
        float scale_by_source;
        float scale_by_src_amp;
        float offset;
        float mix;
        double source_blur;
        double source_scale;
    };

    // the settings from the params f_psykoblobs and f_psykostripes both declare, `P` being the effect's param enum
    template <class P> [[nodiscard]] settings read_settings(const render_args& args)
    {
        const param_values& v = *args.params;
        const double ph = v.scalar(P::phase_start) + (v.scalar(P::phase_speed) * args.time);
        const double fc = v.scalar(P::freq_colors);
        const auto& color = v.vec(P::color);
        const auto brightness = v.scalar(P::brightness);
        return settings{
            .freq = {fc * v.scalar(P::freq_red), fc * v.scalar(P::freq_green), fc * v.scalar(P::freq_blue)},
            .phase = {ph + v.scalar(P::phase_red), ph + v.scalar(P::phase_green), ph + v.scalar(P::phase_blue)},
            .tint = {static_cast<float>(brightness * color[0]), static_cast<float>(brightness * color[1]),
                     static_cast<float>(brightness * color[2])},
            .saturation = v.scalar_f(P::saturation),
            .scale_by_source = v.scalar_f(P::scale_by_source),
            .scale_by_src_amp = v.scalar_f(P::scale_by_src_amp),
            .offset = v.scalar_f(P::offset),
            .mix = v.scalar_f(P::mix_with_source),
            .source_blur = v.scalar(P::source_blur),
            .source_scale = v.scalar(P::source_scale),
        };
    }

    // `pattern(cache, y, out, spare)` fills out with a row of the noise (Blobs) or the stripe ramp (Stripes) over the source, spare
    // being as many floats to work in:
    // pic = sat_scale(nsin(freq x (pattern + bw - phase)) x tint), times interp(1, min(1, bw x amp), scale_by_source),
    // plus offset, mixed with the source; bw is the source luma blurred by Source Blur, times Source Scale
    template <std::invocable<noise::row_noise&, int, double*, float*> Pattern>
    void render(const render_args& args, const settings& s, Pattern&& pattern)
    {
        const rect& b = args.src.bounds;
        const int w = b.width();
        const buffer bw = buffer::uninitialized(b, 1);
        const image& l = bw.view();
        rows::each(b, [&](int y) {
            const float* p = args.src.at(b.x0, y);
            float* d = l.at(b.x0, y);
            for (int x = 0; x < w; ++x)
            {
                d[x] = color::luma(p[x * 4], p[(x * 4) + 1], p[(x * 4) + 2]) * static_cast<float>(s.source_scale);
            }
        });
        const double amount = blur::amount_px(s.source_blur, args.geometry);
        // reflected so the frame border does not darken bw into a rim of extra bands
        blur::gaussian(l, amount, amount, blur::edge::reflect);

        const image& dst = args.dst;
        const rect in = rows::clear_outside(dst, b);
        parallel::for_range(in.y0, in.y1, [&](int y_begin, int y_end) {
            noise::row_noise cache;
            const memory::scratch<double> ramp(static_cast<std::size_t>(w));
            const memory::scratch<float> bands(static_cast<std::size_t>(w) * 3);
            for (int y = y_begin; y < y_end; ++y)
            {
                double* u = ramp.data();
                pattern(cache, y, u, bands.data());
                const float* v = l.at(b.x0, y);
                for (int c = 0; c < 3; ++c)
                {
                    float* o = bands.data() + (static_cast<std::ptrdiff_t>(c) * w);
                    for (int x = 0; x < w; ++x)
                    {
                        const float wave = fastmath::sin_turns(s.freq[c] * ((u[x] + v[x]) - s.phase[c]));
                        o[x] = (0.5f + (0.5f * wave)) * s.tint[c];
                    }
                }
                const float* band = bands.data() + (in.x0 - b.x0);
                const float* p = args.src.at(in.x0, y);
                const float* level = l.at(in.x0, y);
                float* d = dst.at(in.x0, y);
                for (int x = 0; x < in.width(); ++x)
                {
                    const float a = p[(x * 4) + 3];
                    const float inv = a > 0.0f ? 1.0f / a : 0.0f;
                    const color::rgb pic = color::sat_scale({band[x], band[x + w], band[x + (2 * w)]}, s.saturation);
                    const float k = color::lerp(1.0f, std::min(1.0f, level[x] * s.scale_by_src_amp), s.scale_by_source);
                    for (int c = 0; c < 3; ++c)
                    {
                        d[(x * 4) + c] = color::lerp((pic[c] * k) + s.offset, p[(x * 4) + c] * inv, s.mix) * a;
                    }
                    d[(x * 4) + 3] = a;
                }
            }
        });
    }
} // namespace functional_fx_suite::core::psyko
