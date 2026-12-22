#pragma once

#include "core/fastmath.hpp"
#include "core/frame.hpp"
#include "core/noise.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>
#include <vector>

namespace functional_fx_suite::core::damage
{
    struct roll
    {
        double value = 0;
        double slope = 0; // per unit of t
    };

    // a sawtooth from lo to hi with a random phase per period plus weighted noise, running only part of the
    // time. Callers pass threshold = 1.2 / (always + 0.2) - 1, so it is turned back into the fraction of
    // periods that run.
    [[nodiscard]] inline roll sawtooth_plus_noise(double seed, double t, int octaves, double lo, double hi,
                                                  double weight_noise, double weight_saw, double threshold, double freq,
                                                  double noise_freq)
    {
        const double always = threshold > -1.0 ? 1.2 / (threshold + 1.0) - 0.2 : 1.0;
        const double u = t * freq;
        const std::uint32_t period = noise::cell(std::floor(u));
        const std::uint32_t s = noise::seed_bits(seed);
        if (noise::unit(noise::combine(s, period)) >= always)
        {
            return {};
        }
        const double phase = noise::unit(noise::combine(s + 1, period));
        const double saw = u + phase - std::floor(u + phase);
        const double n = noise::fbm_2d(s + 2, t * noise_freq, 0.0, octaves) - 0.5;
        return {lo + (hi - lo) * (weight_saw * saw + weight_noise * n), (hi - lo) * weight_saw * freq};
    }

    // vignette: 1 inside, falling to 0 past radius + softness / 2 on an ellipse of
    // rel_height, eased by smooth curve 0.4 and dithered by `dither` (0..1 static) / 256; x, y in xy units
    [[nodiscard]] inline double vignette_keep(double x, double y, double radius, double rel_height, double softness,
                                              double dither)
    {
        const double a = radius - softness * 0.5;
        const double b = radius + softness * 0.5;
        const double lo = std::min(a, b);
        const double delta = std::max(0.001, std::max(a, b) - lo);
        const double linear = (std::hypot(x, y / rel_height) - lo) / delta;
        const double smooth = 0.5 + 0.5 * std::cos(2.0 * std::numbers::pi * (0.5 - 0.5 * std::clamp(linear, 0.0, 1.0)));
        const double eased = linear > 0.5 ? std::max(linear, smooth) : std::min(linear, smooth);
        constexpr double SMOOTH_CURVE = 0.4;
        const double g = linear + (eased - linear) * SMOOTH_CURVE;
        return std::clamp(1.0 - (g + (dither - 0.5) / 256.0), 0.0, 1.0);
    }

    // pixel indices counted from the frame centre, y up, so per-pixel noise doesn't depend on a host's pixel space
    [[nodiscard]] inline std::array<std::uint32_t, 2> frame_pixel(const frame& f, int x, int y)
    {
        return {static_cast<std::uint32_t>(x - static_cast<std::int64_t>(std::floor(f.cx))),
                static_cast<std::uint32_t>(static_cast<std::int64_t>(std::floor(f.cy)) - y)};
    }

    // a fresh uniform 0..1 per pixel and frame
    [[nodiscard]] inline double pixel_static(std::uint32_t frame_seed, const frame& f, int x, int y)
    {
        const auto [px, py] = frame_pixel(f, x, y);
        return noise::unit(noise::combine(noise::combine(frame_seed, px), py));
    }

    // vignette_keep dithered by pixel_static for a row of n pixels from (x0, y), whose first is at xy coordinate
    // (xx, yy) and each next one `step` further
    FFX_INLINE void vignette_row(std::uint32_t frame_seed, const frame& f, int x0, int y, double xx, double step,
                                 double yy, double radius, double rel_height, double softness, float* keep, int n)
    {
        const double a = radius - (softness * 0.5);
        const double b = radius + (softness * 0.5);
        const auto lo = static_cast<float>(std::min(a, b));
        const auto inv_delta = static_cast<float>(1.0 / std::max(0.001, std::max(a, b) - std::min(a, b)));
        const auto from = static_cast<float>(xx);
        const auto by = static_cast<float>(step);
        const auto ey = static_cast<float>(yy / rel_height);
        const auto [px, py] = frame_pixel(f, x0, y);
        for (int i = 0; i < n; ++i)
        {
            const float x = from + (by * static_cast<float>(i));
            const float linear = (fastmath::hypot(x, ey) - lo) * inv_delta;
            const float smooth =
                0.5f + (0.5f * fastmath::cos_turns(0.5f - (0.5f * std::clamp(linear, 0.0f, 1.0f))));
            const float eased = linear > 0.5f ? std::max(linear, smooth) : std::min(linear, smooth);
            constexpr float SMOOTH_CURVE = 0.4f;
            const float g = linear + ((eased - linear) * SMOOTH_CURVE);
            const float dither =
                noise::unit_f(noise::combine(noise::combine(frame_seed, px + static_cast<std::uint32_t>(i)), py));
            keep[i] = std::clamp(1.0f - (g + ((dither - 0.5f) / 256.0f)), 0.0f, 1.0f);
        }
    }

    // floored, so the result takes the sign of m
    [[nodiscard]] inline double floored_mod(double a, double m)
    {
        return m != 0.0 ? a - std::floor(a / m) * m : 0.0;
    }

    // dropout arguments; lengths in xy units, scale in lines per xy unit
    struct dropout_spec
    {
        double amount = 0;
        double scale = 1;
        double line_rel_height = 1;
        double gap_min = 0;
        double gap_max = 0;
        double len_min = 0;
        double len_max = 0;
        double y_freq = 0; // 0 takes every line
        double y_threshold = 0;
        int y_octaves = 1;
        double y_lo = -1;
        double y_hi = 1;
        std::uint32_t dash_seed = 0;
        std::uint32_t line_seed = 0;
    };

    using dashes = std::vector<std::pair<double, double>>;

    // tape dropouts: on scan lines picked by a noise along y (or by the caller, with y_freq 0),
    // dashes of random length separated by random gaps run from the left edge; returns this row's dashes in x
    [[nodiscard]] inline dashes dropout_row(const dropout_spec& s, double y)
    {
        dashes out;
        if (s.amount == 0.0 || y < s.y_lo || y > s.y_hi || s.scale <= 0.0)
        {
            return out;
        }
        const double ly = y * s.scale;
        const double line = std::floor(ly);
        if (ly - line >= s.line_rel_height)
        {
            return out;
        }
        if (s.y_freq > 0.0 &&
            noise::fbm_2d(s.line_seed, 0.0, line / s.scale * s.y_freq, std::max(1, s.y_octaves)) <= s.y_threshold)
        {
            return out;
        }
        constexpr double MIN_STEP = 0.002;
        constexpr int MAX_DASHES = 2048;
        const std::uint32_t h = noise::combine(s.dash_seed, noise::cell(line));
        double pos = -1.0 - noise::unit(h) * s.gap_max;
        for (int i = 0; i < MAX_DASHES && pos < 1.0; ++i)
        {
            const std::uint32_t hi = noise::combine(h, static_cast<std::uint32_t>(i));
            const double gap = s.gap_min + (s.gap_max - s.gap_min) * noise::unit(hi);
            const double len = s.len_min + (s.len_max - s.len_min) * noise::unit(noise::hash(hi));
            const double start = pos + std::max(gap, 0.0);
            const double end = start + std::max(len, 0.0);
            if (end > start)
            {
                out.emplace_back(start, end);
            }
            pos = std::max(end, pos + MIN_STEP);
        }
        return out;
    }

    // adds `amount` to the pixels inside dashes, for n of them from xy coordinate x0 on, `step` apart
    inline void add_dashes(const dashes& d, double amount, double x0, double step, float* out, int n)
    {
        const auto first_from = [&](double x) {
            return static_cast<int>(std::clamp(std::ceil((x - x0) / step), 0.0, static_cast<double>(n)));
        };
        int done = 0; // dashes run left to right and may overlap
        for (const auto& [start, end] : d)
        {
            const int from = std::max(first_from(start), done);
            const int to = first_from(end);
            for (int i = from; i < to; ++i)
            {
                out[i] += static_cast<float>(amount);
            }
            done = std::max(done, to);
        }
    }

    // how far along its dash x is, 0 at the start to 1 at the end; -1 outside every dash
    [[nodiscard]] inline double dash_fraction(const dashes& d, double x)
    {
        const auto it = std::ranges::find_if(d, [x](const auto& r) { return x >= r.first && x < r.second; });
        return it != d.end() ? (x - it->first) / (it->second - it->first) : -1.0;
    }
} // namespace functional_fx_suite::core::damage
