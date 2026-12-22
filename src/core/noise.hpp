#pragma once

#include "core/cpu.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace functional_fx_suite::core::noise
{
    [[nodiscard]] FFX_INLINE constexpr std::uint32_t hash(std::uint32_t x)
    {
        x ^= x >> 16;
        x *= 0x7feb352dU;
        x ^= x >> 15;
        x *= 0x846ca68bU;
        x ^= x >> 16;
        return x;
    }

    [[nodiscard]] FFX_INLINE constexpr std::uint32_t combine(std::uint32_t seed, std::uint32_t v)
    {
        return hash(seed ^ hash(v + 0x9e3779b9U));
    }

    // seeds are user floats; quantize so tiny float noise doesn't change the pattern
    [[nodiscard]] FFX_INLINE std::uint32_t seed_bits(double seed)
    {
        return hash(static_cast<std::uint32_t>(static_cast<std::int64_t>(std::floor(seed * 4096.0))));
    }

    // [0, 1)
    [[nodiscard]] FFX_INLINE constexpr double unit(std::uint32_t h)
    {
        return static_cast<double>(h >> 8) * (1.0 / 16777216.0);
    }

    // [-1, 1)
    [[nodiscard]] FFX_INLINE constexpr double signed_unit(std::uint32_t h)
    {
        return unit(h) * 2.0 - 1.0;
    }

    [[nodiscard]] FFX_INLINE constexpr double fade(double t)
    {
        return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
    }

    [[nodiscard]] FFX_INLINE std::uint32_t cell(double v)
    {
        return static_cast<std::uint32_t>(static_cast<std::int64_t>(v));
    }

    // the values at the corners of lattice cell (ix, iy): v00, v10, v01, v11
    using corners = std::array<double, 4>;

    [[nodiscard]] FFX_INLINE corners corners_of(std::uint32_t seed, double ix, double iy)
    {
        const std::uint32_t row0 = combine(seed, cell(iy));
        const std::uint32_t row1 = combine(seed, cell(iy) + 1);
        return {unit(combine(row0, cell(ix))), unit(combine(row0, cell(ix) + 1)), unit(combine(row1, cell(ix))),
                unit(combine(row1, cell(ix) + 1))};
    }

    [[nodiscard]] FFX_INLINE double blend(const corners& v, double ux, double uy)
    {
        const double a = v[0] + (v[1] - v[0]) * ux;
        const double b = v[2] + (v[3] - v[2]) * ux;
        return a + (b - a) * uy;
    }

    // smooth 2D value noise, [0, 1]
    [[nodiscard]] FFX_INLINE double value_2d(std::uint32_t seed, double x, double y)
    {
        const double ix = std::floor(x);
        const double iy = std::floor(y);
        return blend(corners_of(seed, ix, iy), fade(x - ix), fade(y - iy));
    }

    // smooth 3D value noise, [0, 1]
    [[nodiscard]] FFX_INLINE double value_3d(std::uint32_t seed, double x, double y, double z)
    {
        const double iz = std::floor(z);
        const double uz = fade(z - iz);
        const double a = value_2d(combine(seed, cell(iz)), x, y);
        const double b = value_2d(combine(seed, cell(iz) + 1), x, y);
        return a + (b - a) * uz;
    }

    // fractal sum of 2D value noise over octaves >= 1, amplitude halving per finer octave, [0, 1]
    [[nodiscard]] FFX_INLINE double fbm_2d(std::uint32_t seed, double x, double y, int octaves)
    {
        double sum = 0.0;
        double norm = 0.0;
        double amp = 1.0;
        for (int o = 0; o < octaves; ++o)
        {
            sum += amp * value_2d(seed + static_cast<std::uint32_t>(o), x, y);
            norm += amp;
            amp *= 0.5;
            x *= 2.0;
            y *= 2.0;
        }
        return sum / norm;
    }

    // fractal sum of value(octave, x, y, z) for 3D value noise; gain scales each finer octave, result [0, 1]
    template <class Value>
    [[nodiscard]] double fbm_3d_of(const Value& value, double x, double y, double z, int octaves, double gain)
    {
        double sum = 0.0;
        double norm = 0.0;
        double amp = 1.0;
        for (int o = 0; o < octaves; ++o)
        {
            sum += amp * value(o, x, y, z);
            norm += amp;
            amp *= gain;
            x *= 2.0;
            y *= 2.0;
            z *= 2.0;
        }
        return norm > 0.0 ? sum / norm : 0.0;
    }

    [[nodiscard]] FFX_INLINE double fbm_3d(std::uint32_t seed, double x, double y, double z, int octaves, double gain)
    {
        return fbm_3d_of([seed](int o, double ox, double oy,
                                double oz) { return value_3d(seed + static_cast<std::uint32_t>(o), ox, oy, oz); },
                         x, y, z, octaves, gain);
    }

    // samples per call of the functions below; longer rows go through in pieces
    inline constexpr int BATCH = 256;

    // cell() of a lattice coordinate without leaving the range of int
    [[nodiscard]] FFX_INLINE std::uint32_t wrapped_cell(double v)
    {
        constexpr double RANGE = 4294967296.0;
        return static_cast<std::uint32_t>(static_cast<std::int32_t>(v - (RANGE * std::floor((v / RANGE) + 0.5))));
    }

    [[nodiscard]] FFX_INLINE float fade_f(float t)
    {
        return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
    }

    [[nodiscard]] FFX_INLINE float unit_f(std::uint32_t h)
    {
        return static_cast<float>(static_cast<std::int32_t>(h >> 8)) * (1.0f / 16777216.0f);
    }

    // out[i] += amp * value noise at (x[i], y[i]) in the lattice layer of row_seed(cell)
    FFX_INLINE void add_layer(const std::uint32_t* seed, const std::uint32_t* cx, const std::uint32_t* cy,
                              const float* ux, const float* uy, const float* amp, float* out, int n)
    {
        for (int i = 0; i < n; ++i)
        {
            const std::uint32_t row0 = combine(seed[i], cy[i]);
            const std::uint32_t row1 = combine(seed[i], cy[i] + 1);
            const std::uint32_t col0 = hash(cx[i] + 0x9e3779b9U);
            const std::uint32_t col1 = hash(cx[i] + 1 + 0x9e3779b9U);
            const float v00 = unit_f(hash(row0 ^ col0));
            const float v10 = unit_f(hash(row0 ^ col1));
            const float v01 = unit_f(hash(row1 ^ col0));
            const float v11 = unit_f(hash(row1 ^ col1));
            const float a = v00 + (v10 - v00) * ux[i];
            const float b = v01 + (v11 - v01) * ux[i];
            out[i] += amp[i] * (a + (b - a) * uy[i]);
        }
    }

    // fbm_3d at n points; a null z stands for one constant z0
    FFX_INLINE void fbm_3d_many(std::uint32_t seed, const double* x, const double* y, const double* z, double z0,
                                int octaves, double gain, float* out, int n)
    {
        alignas(64) std::array<std::uint32_t, BATCH> cx;
        alignas(64) std::array<std::uint32_t, BATCH> cy;
        alignas(64) std::array<std::uint32_t, BATCH> near_seed;
        alignas(64) std::array<std::uint32_t, BATCH> far_seed;
        alignas(64) std::array<float, BATCH> ux;
        alignas(64) std::array<float, BATCH> uy;
        alignas(64) std::array<float, BATCH> near_amp;
        alignas(64) std::array<float, BATCH> far_amp;
        double norm = 0.0;
        double total = 1.0;
        for (int o = 0; o < octaves; ++o)
        {
            norm += total;
            total *= gain;
        }
        for (int begin = 0; begin < n; begin += BATCH)
        {
            const int m = std::min(BATCH, n - begin);
            float* to = out + begin;
            std::fill_n(to, m, 0.0f);
            double amp = norm > 0.0 ? 1.0 / norm : 0.0;
            double scale = 1.0;
            for (int o = 0; o < octaves; ++o)
            {
                const std::uint32_t s = seed + static_cast<std::uint32_t>(o);
                const auto a = static_cast<float>(amp);
                for (int i = 0; i < m; ++i)
                {
                    const double px = x[begin + i] * scale;
                    const double py = y[begin + i] * scale;
                    const double fx = std::floor(px);
                    const double fy = std::floor(py);
                    cx[i] = wrapped_cell(fx);
                    cy[i] = wrapped_cell(fy);
                    ux[i] = fade_f(static_cast<float>(px - fx));
                    uy[i] = fade_f(static_cast<float>(py - fy));
                }
                if (z != nullptr)
                {
                    for (int i = 0; i < m; ++i)
                    {
                        const double pz = z[begin + i] * scale;
                        const double fz = std::floor(pz);
                        const std::uint32_t c = wrapped_cell(fz);
                        const float uz = fade_f(static_cast<float>(pz - fz));
                        near_seed[i] = combine(s, c);
                        far_seed[i] = combine(s, c + 1);
                        near_amp[i] = a * (1.0f - uz);
                        far_amp[i] = a * uz;
                    }
                }
                else
                {
                    const double fz = std::floor(z0 * scale);
                    const float uz = fade_f(static_cast<float>((z0 * scale) - fz));
                    std::fill_n(near_seed.data(), m, combine(s, cell(fz)));
                    std::fill_n(far_seed.data(), m, combine(s, cell(fz) + 1));
                    std::fill_n(near_amp.data(), m, a * (1.0f - uz));
                    std::fill_n(far_amp.data(), m, a * uz);
                }
                add_layer(near_seed.data(), cx.data(), cy.data(), ux.data(), uy.data(), near_amp.data(), to, m);
                add_layer(far_seed.data(), cx.data(), cy.data(), ux.data(), uy.data(), far_amp.data(), to, m);
                amp *= gain;
                scale *= 2.0;
            }
        }
    }

    // noise along a row of samples whose y (and z) stay put: each lattice column's value is worked out once
    class row_noise
    {
      public:
        // out[i] = fbm_2d(seed, x + i * step, y, octaves)
        FFX_INLINE void fbm_2d(std::uint32_t seed, double x, double step, double y, int octaves, float* out, int n)
        {
            fbm(seed, x, step, y, octaves, 0.5, out, n,
                [](std::uint32_t s, double iy, double uy, double /*scale*/) {
                    return std::array<line, 4>{{{combine(s, cell(iy)), 1.0 - uy}, {combine(s, cell(iy) + 1), uy}}};
                });
        }
        // out[i] = fbm_3d(seed, x + i * step, y, z, octaves, gain)
        FFX_INLINE void fbm_3d(std::uint32_t seed, double x, double step, double y, double z, int octaves, double gain,
                               float* out, int n)
        {
            fbm(seed, x, step, y, octaves, gain, out, n, [z](std::uint32_t s, double iy, double uy, double scale) {
                const double iz = std::floor(z * scale);
                const double uz = fade((z * scale) - iz);
                const std::uint32_t near = combine(s, cell(iz));
                const std::uint32_t far = combine(s, cell(iz) + 1);
                return std::array<line, 4>{{{combine(near, cell(iy)), (1.0 - uy) * (1.0 - uz)},
                                            {combine(near, cell(iy) + 1), uy * (1.0 - uz)},
                                            {combine(far, cell(iy)), (1.0 - uy) * uz},
                                            {combine(far, cell(iy) + 1), uy * uz}}};
            });
        }

      private:
        // a lattice line along x and its share in the samples between lines
        struct line
        {
            std::uint32_t seed = 0;
            double weight = 0;
        };

        // the value at lattice column c
        FFX_INLINE static float column(const std::array<line, 4>& lines, std::uint32_t c)
        {
            float sum = 0.0f;
            const std::uint32_t h = hash(c + 0x9e3779b9U);
            for (const line& l : lines)
            {
                sum += static_cast<float>(l.weight) * unit_f(hash(l.seed ^ h));
            }
            return sum;
        }

        template <class Lines>
        FFX_INLINE void fbm(std::uint32_t seed, double x, double step, double y, int octaves, double gain, float* out,
                            int n, const Lines& lines_of)
        {
            double norm = 0.0;
            double total = 1.0;
            for (int o = 0; o < octaves; ++o)
            {
                norm += total;
                total *= gain;
            }
            std::fill_n(out, n, 0.0f);
            double amp = norm > 0.0 ? 1.0 / norm : 0.0;
            double scale = 1.0;
            for (int o = 0; o < octaves && n > 0; ++o)
            {
                const double iy = std::floor(y * scale);
                const auto lines = lines_of(seed + static_cast<std::uint32_t>(o), iy, fade((y * scale) - iy), scale);
                const double from = x * scale;
                const double by = step * scale;
                const auto a = static_cast<float>(amp);
                const double end = from + (by * (n - 1));
                const double base = std::floor(std::min(from, end));
                const double cells = std::floor(std::max(from, end)) - base;
                // a grid finer than the samples isn't worth a table
                if (cells < 2.0 * n)
                {
                    const int count = static_cast<int>(cells) + 3;
                    if (columns_.size() < static_cast<std::size_t>(count))
                    {
                        columns_.resize(static_cast<std::size_t>(count));
                    }
                    float* table = columns_.data();
                    const std::uint32_t first = cell(base);
                    for (int c = 0; c < count; ++c)
                    {
                        table[c] = a * column(lines, first + static_cast<std::uint32_t>(c));
                    }
                    for (int i = 0; i < n; ++i)
                    {
                        const double p = (from - base) + (by * i);
                        // rounding must not step off the table's start
                        const int c = std::max(static_cast<int>(p), 0);
                        const float u = fade_f(static_cast<float>(p - c));
                        out[i] += table[c] + (table[c + 1] - table[c]) * u;
                    }
                }
                else
                {
                    for (int i = 0; i < n; ++i)
                    {
                        const double p = from + (by * i);
                        const double f = std::floor(p);
                        const std::uint32_t c = cell(f);
                        const float v0 = column(lines, c);
                        out[i] += a * (v0 + (column(lines, c + 1) - v0) * fade_f(static_cast<float>(p - f)));
                    }
                }
                amp *= gain;
                scale *= 2.0;
            }
        }

        std::vector<float> columns_;
    };
} // namespace functional_fx_suite::core::noise
