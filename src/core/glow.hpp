#pragma once

#include "core/blur.hpp"
#include "core/buffer.hpp"
#include "core/noise.hpp"
#include "core/parallel.hpp"
#include "core/render_args.hpp"
#include <algorithm>
#include <array>
#include <concepts>
#include <cstdint>

namespace functional_fx_suite::core::glow
{
    using rgb = std::array<double, 3>;

    // per-channel thresholds: Threshold plus Threshold Add Color
    [[nodiscard]] inline rgb thresholds(double threshold, const std::array<double, 3>& add)
    {
        return {threshold + add[0], threshold + add[1], threshold + add[2]};
    }

    // the range left above the lowest threshold, at least `min`
    [[nodiscard]] inline double headroom(const rgb& th, double min)
    {
        return std::max(min, 1.0 - std::ranges::min(th));
    }

    // the source a glow starts from, over the source bounds: mixed toward its alpha by `from_alpha`, rgb times the
    // matte (1 or 3 channels) when there is one
    [[nodiscard]] buffer source(const render_args& args, const image* matte, double from_alpha);

    // hotspots on rgb: keeps hue, v * sum(max(v - t, 0)) / sum(max(v, 0)); 3 or 4 channels
    void hotspots(const image& img, const rgb& th);

    // glow threshold on rgb: hotspots scaled by 1 / max(1/128, 1 - min threshold), never above the input
    void threshold(const image& img, const rgb& th);

    // one gaussian per rgb channel (pixel amounts), then times gain; alpha is left alone
    void blur_channels(const image& img, const rgb& amount_x, const rgb& amount_y, const rgb& gain, blur::edge mode);

    // atmosphere: 1 - amp * fractal noise that drifts with time
    struct atmosphere
    {
        double amp = 0;
        double freq = 1;
        double detail = 0.6;
        std::uint32_t seed = 0;
        double z = 0;

        // its values at n points (nx + i * step, ny)
        FFX_INLINE void row(noise::row_noise& cache, double nx, double step, double ny, float* out, int n) const
        {
            if (amp == 0.0)
            {
                std::fill_n(out, n, 1.0f);
                return;
            }
            constexpr int OCTAVES = 8;
            cache.fbm_3d(seed, nx * freq, step * freq, ny * freq, z, OCTAVES, detail, out, n);
            const auto k = static_cast<float>(amp);
            for (int i = 0; i < n; ++i)
            {
                out[i] = 1.0f - (k * out[i]);
            }
        }
    };

    [[nodiscard]] atmosphere make_atmosphere(double amp, double freq, double detail, double seed, double speed,
                                             double time);

    // runs fn(y, values) over every row of `area` in parallel, values being the atmosphere at its pixels
    template <std::invocable<int, const float*> Fn>
    void each_row(const atmosphere& a, const rect& area, const frame& f, Fn&& fn)
    {
        parallel::for_range(area.y0, area.y1, [&](int y_begin, int y_end) {
            noise::row_noise cache;
            const memory::scratch<float> values(static_cast<std::size_t>(std::max(area.width(), 0)));
            for (int y = y_begin; y < y_end; ++y)
            {
                a.row(cache, f.to_nx(area.x0 + 0.5), 1.0 / f.width, f.to_ny(y + 0.5), values.data(), area.width());
                FFX_INLINED fn(y, values.data());
            }
        });
    }

    // rgb times the atmosphere
    void apply(const atmosphere& a, const image& img, const frame& f);

    // order matches the "Combine" popup
    enum class combine : std::uint8_t
    {
        mult,
        add,
        screen,
        difference,
        overlay
    };

    struct composite_settings
    {
        double affect_alpha = 0;
        combine mode = combine::screen;
        double glow_under_source = 0;
        double light_bg = 0;
        double scale_background = 1;
        double scale_source = 1;
        bool show = false;
        bool mult_overlay = false; // UltraGlow's Mult: the product overlaid on the base
    };

    // glow composite into args.dst: the glow (rgb) over `source` and the optional background;
    // Show displays `shown` (rgb) instead
    void composite(const render_args& args, const image& source, const image& glow, const image& shown,
                   const composite_settings& c);
} // namespace functional_fx_suite::core::glow
