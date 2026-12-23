#include "core/bokeh.hpp"
#include "core/noise.hpp"
#include "core/parallel.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <numeric>
#include <vector>

namespace functional_fx_suite::core::bokeh
{
    // samples per kernel pixel along each axis, for smooth edges
    static constexpr int SUPERSAMPLE = 4;

    double edge(double a, int sides, double pointiness, double rotate)
    {
        if (sides < 3)
        {
            return 1.0;
        }
        const double sector = 2.0 * std::numbers::pi / sides;
        double s = std::fmod(a - rotate - (std::numbers::pi / 2.0), sector);
        s += s < 0.0 ? sector : 0.0;
        const double polygon = std::cos(sector / 2.0) / std::cos(s - (sector / 2.0));
        return 1.0 + (pointiness * (polygon - 1.0));
    }

    int reach(double radius, const lens& l)
    {
        // sides bent outward (pointiness below 0) reach past the unit circle
        return static_cast<int>(std::ceil((std::abs(radius) * (1.0 + std::max(0.0, -l.pointiness))) + 0.5));
    }

    buffer kernel(const lens& l)
    {
        const double rx = std::abs(l.radius_x);
        const double ry = std::abs(l.radius_y);
        if (std::max(rx, ry) < 0.5)
        {
            buffer one(rect{0, 0, 1, 1}, 1);
            *one.view().at(0, 0) = 1.0f;
            return one;
        }
        const int hx = reach(rx, l);
        const int hy = reach(ry, l);
        buffer out = buffer::uninitialized(rect{-hx, -hy, hx + 1, hy + 1}, 1);
        const image& k = out.view();

        const double turn = l.rotate * std::numbers::pi / 180.0;
        const std::uint32_t seed = noise::seed_bits(l.noise_seed);
        // a sample's distance from the centre as a fraction of the one to the lens' edge is its distance r over
        // 1 + pointiness * (polygon - 1), where r / polygon is how far it lies along the nearest side's normal
        const int sides = l.sides < 3 ? 0 : l.sides;
        std::vector<std::array<double, 2>> normals(static_cast<std::size_t>(sides));
        for (int i = 0; i < sides; ++i)
        {
            const double a = turn + (std::numbers::pi / 2.0) + ((i + 0.5) * 2.0 * std::numbers::pi / sides);
            const double inner = std::cos(std::numbers::pi / sides);
            normals[static_cast<std::size_t>(i)] = {std::cos(a) / inner, std::sin(a) / inner};
        }
        constexpr int SAMPLES = SUPERSAMPLE * SUPERSAMPLE;
        std::vector<double> row_totals(static_cast<std::size_t>((2 * hy) + 1));
        parallel::for_range(-hy, hy + 1, [&](int y_begin, int y_end) {
            std::array<double, SAMPLES> ex;
            std::array<double, SAMPLES> ey;
            std::array<double, SAMPLES> along;
            std::array<double, SAMPLES> weight;
            for (int y = y_begin; y < y_end; ++y)
            {
                double row_total = 0.0;
                for (int x = -hx; x <= hx; ++x)
                {
                    // normalized lens coordinates, y up
                    for (int i = 0; i < SAMPLES; ++i)
                    {
                        const int sx = i % SUPERSAMPLE;
                        const int sy = i / SUPERSAMPLE;
                        ex[i] = (x + ((sx + 0.5) / SUPERSAMPLE) - 0.5) / std::max(rx, 1e-9);
                        ey[i] = -(y + ((sy + 0.5) / SUPERSAMPLE) - 0.5) / std::max(ry, 1e-9);
                        along[i] = 0.0;
                    }
                    for (const auto& n : normals)
                    {
                        for (int i = 0; i < SAMPLES; ++i)
                        {
                            along[i] = std::max(along[i], (ex[i] * n[0]) + (ey[i] * n[1]));
                        }
                    }
                    double sum = 0.0;
                    for (int i = 0; i < SAMPLES; ++i)
                    {
                        const double r = std::sqrt((ex[i] * ex[i]) + (ey[i] * ey[i]));
                        const double polygon = sides > 0 ? r / std::max(along[i], 1e-300) : 1.0;
                        const double edge = 1.0 + (l.pointiness * (polygon - 1.0));
                        const double u = r / std::max(edge, 1e-9);
                        const double w = std::max(0.0, 1.0 + (l.bokeh * ((2.0 * u * u) - 1.0)));
                        weight[i] = u >= 1.0 ? 0.0 : w;
                        sum += weight[i];
                    }
                    if (l.noise_amp != 0.0 && sum > 0.0)
                    {
                        sum = 0.0;
                        for (int i = 0; i < SAMPLES; ++i)
                        {
                            if (weight[i] == 0.0)
                            {
                                continue;
                            }
                            const double n =
                                noise::fbm_2d(seed, ex[i] * l.noise_freq_x * 0.5, ey[i] * l.noise_freq_y * 0.5, 3);
                            sum += weight[i] * std::max(0.0, 1.0 + (l.noise_amp * ((2.0 * n) - 1.0)));
                        }
                    }
                    *k.at(x, y) = static_cast<float>(sum);
                    row_total += sum;
                }
                row_totals[static_cast<std::size_t>(y + hy)] = row_total;
            }
        });
        const double total = std::accumulate(row_totals.begin(), row_totals.end(), 0.0);
        if (total <= 0.0)
        {
            *k.at(0, 0) = 1.0f;
            return out;
        }
        const auto scale = static_cast<float>(1.0 / total);
        for (int y = -hy; y <= hy; ++y)
        {
            std::transform(k.at(-hx, y), k.at(hx + 1, y), k.at(-hx, y), [scale](float v) { return v * scale; });
        }
        return out;
    }
} // namespace functional_fx_suite::core::bokeh
