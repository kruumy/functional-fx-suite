#include "core/flare.hpp"
#include "core/fastmath.hpp"
#include "core/finite.hpp"
#include "core/memory.hpp"
#include "core/noise.hpp"
#include "core/parallel.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>
#include <vector>

namespace functional_fx_suite::core::flare
{
    // our own lens designs; sizes in flare units (Scale Widths), positions along the hotspot-pivot axis
    static constexpr std::array BASIC_GLOW{
        element{.shape = kind::glow,
                .steer = role::hotspot,
                .size = 0.6,
                .color = {1, 0.85f, 0.65f},
                .brightness = 0.6f,
                .priority = true},
        element{.shape = kind::glow, .steer = role::hotspot, .size = 0.12, .brightness = 1, .priority = true},
    };

    static constexpr std::array PRIME{
        element{.shape = kind::glow,
                .steer = role::hotspot,
                .size = 0.5,
                .color = {1, 0.9f, 0.75f},
                .brightness = 0.5f,
                .priority = true},
        element{.shape = kind::glow, .steer = role::hotspot, .size = 0.08, .brightness = 1, .priority = true},
        element{.shape = kind::star,
                .steer = role::rays,
                .size = 0.45,
                .color = {1, 0.95f, 0.9f},
                .brightness = 0.5f,
                .rays = 6,
                .thickness = 0.012,
                .vary = 0.3,
                .priority = true},
        element{.shape = kind::ghost,
                .position = 0.55,
                .size = 0.05,
                .color = {0.6f, 0.9f, 0.7f},
                .brightness = 0.3f,
                .softness = 0.3},
        element{.shape = kind::ghost,
                .position = 0.25,
                .size = 0.09,
                .color = {0.7f, 0.6f, 1},
                .brightness = 0.2f,
                .rim = 0.4,
                .chroma = 0.05},
        element{.shape = kind::ghost, .position = -0.15, .size = 0.04, .color = {1, 0.7f, 0.5f}, .brightness = 0.375f},
        element{.shape = kind::ghost,
                .position = -0.45,
                .size = 0.14,
                .color = {0.5f, 0.8f, 1},
                .brightness = 0.15f,
                .rim = 0.6,
                .chroma = 0.08},
        element{.shape = kind::ghost, .position = -0.8, .size = 0.07, .color = {0.9f, 0.6f, 1}, .brightness = 0.25f},
        element{.shape = kind::ghost,
                .position = -1.1,
                .size = 0.22,
                .color = {0.6f, 1, 0.8f},
                .brightness = 0.1f,
                .rim = 0.8},
    };

    static constexpr std::array ZOOM{
        element{.shape = kind::glow,
                .steer = role::hotspot,
                .size = 0.4,
                .color = {1, 0.95f, 0.85f},
                .brightness = 0.5f,
                .priority = true},
        element{.shape = kind::glow, .steer = role::hotspot, .size = 0.06, .brightness = 1, .priority = true},
        element{.shape = kind::star,
                .steer = role::rays,
                .size = 0.3,
                .brightness = 0.35f,
                .rays = 8,
                .thickness = 0.015,
                .vary = 0.5,
                .priority = true},
        element{.shape = kind::ghost,
                .position = 0.8,
                .size = 0.03,
                .color = {1, 0.8f, 0.5f},
                .brightness = 0.5f,
                .sides = 6,
                .rotate = 15},
        element{.shape = kind::ghost,
                .position = 0.6,
                .size = 0.06,
                .color = {0.6f, 1, 0.6f},
                .brightness = 0.25f,
                .sides = 6,
                .rotate = 15},
        element{.shape = kind::ghost,
                .position = 0.35,
                .size = 0.12,
                .color = {0.5f, 0.7f, 1},
                .brightness = 0.175f,
                .sides = 6,
                .rotate = 15,
                .rim = 0.3},
        element{.shape = kind::ghost,
                .position = 0.1,
                .size = 0.05,
                .color = {1, 0.5f, 0.4f},
                .brightness = 0.3f,
                .sides = 6,
                .rotate = 15},
        element{.shape = kind::ghost,
                .position = -0.2,
                .size = 0.18,
                .color = {0.8f, 0.6f, 1},
                .brightness = 0.125f,
                .sides = 6,
                .rotate = 15,
                .rim = 0.5,
                .chroma = 0.04},
        element{.shape = kind::ghost,
                .position = -0.4,
                .size = 0.08,
                .color = {0.5f, 1, 0.9f},
                .brightness = 0.25f,
                .sides = 6,
                .rotate = 15},
        element{.shape = kind::ghost,
                .position = -0.65,
                .size = 0.25,
                .color = {1, 0.85f, 0.6f},
                .brightness = 0.1f,
                .sides = 6,
                .rotate = 15,
                .rim = 0.6},
        element{.shape = kind::ghost,
                .position = -0.9,
                .size = 0.1,
                .color = {0.6f, 0.6f, 1},
                .brightness = 0.2f,
                .sides = 6,
                .rotate = 15},
        element{.shape = kind::ghost,
                .position = -1.2,
                .size = 0.05,
                .color = {1, 0.6f, 0.8f},
                .brightness = 0.3f,
                .sides = 6,
                .rotate = 15},
    };

    static constexpr std::array ANAMORPHIC{
        element{.shape = kind::streak,
                .steer = role::rays,
                .size = 2.5,
                .color = {0.45f, 0.65f, 1},
                .brightness = 0.6f,
                .thickness = 0.004,
                .priority = true},
        element{.shape = kind::streak,
                .steer = role::rays,
                .size = 1,
                .color = {0.6f, 0.8f, 1},
                .brightness = 0.3f,
                .thickness = 0.012,
                .priority = true},
        element{.shape = kind::glow,
                .steer = role::hotspot,
                .size = 0.35,
                .color = {0.7f, 0.85f, 1},
                .brightness = 0.5f,
                .aspect = 0.6,
                .priority = true},
        element{.shape = kind::glow, .steer = role::hotspot, .size = 0.06, .brightness = 1, .priority = true},
        element{.shape = kind::ghost,
                .position = 0.4,
                .size = 0.08,
                .color = {0.4f, 0.6f, 1},
                .brightness = 0.25f,
                .aspect = 0.6},
        element{.shape = kind::ghost,
                .position = -0.3,
                .size = 0.14,
                .color = {0.5f, 0.7f, 1},
                .brightness = 0.15f,
                .aspect = 0.6,
                .rim = 0.5},
        element{.shape = kind::ghost,
                .position = -0.7,
                .size = 0.05,
                .color = {0.6f, 0.8f, 1},
                .brightness = 0.375f,
                .aspect = 0.6},
        element{.shape = kind::ghost,
                .position = -1.1,
                .size = 0.2,
                .color = {0.3f, 0.5f, 1},
                .brightness = 0.1f,
                .aspect = 0.6,
                .rim = 0.7},
    };

    static constexpr std::array SUN{
        element{.shape = kind::glow,
                .steer = role::hotspot,
                .size = 1,
                .color = {1, 0.8f, 0.55f},
                .brightness = 0.35f,
                .priority = true},
        element{.shape = kind::glow,
                .steer = role::hotspot,
                .size = 0.25,
                .color = {1, 0.95f, 0.8f},
                .brightness = 0.8f,
                .priority = true},
        element{.shape = kind::glow, .steer = role::hotspot, .size = 0.05, .brightness = 1.5f, .priority = true},
        element{.shape = kind::star,
                .steer = role::rays,
                .size = 0.8,
                .color = {1, 0.9f, 0.7f},
                .brightness = 0.6f,
                .rays = 12,
                .thickness = 0.01,
                .vary = 0.5,
                .priority = true},
        element{.shape = kind::star,
                .steer = role::rays,
                .size = 0.5,
                .color = {1, 0.95f, 0.85f},
                .brightness = 0.3f,
                .rotate = 5,
                .rays = 36,
                .thickness = 0.004,
                .vary = 0.8,
                .priority = true},
        element{.shape = kind::ghost, .position = -0.3, .size = 0.1, .color = {1, 0.7f, 0.4f}, .brightness = 0.15f},
        element{.shape = kind::ghost,
                .position = -0.7,
                .size = 0.2,
                .color = {0.8f, 0.9f, 0.5f},
                .brightness = 0.075f,
                .rim = 0.5},
    };

    static constexpr std::array HEX_GHOSTS{
        element{.shape = kind::glow,
                .steer = role::hotspot,
                .size = 0.3,
                .color = {1, 0.95f, 0.9f},
                .brightness = 0.4f,
                .priority = true},
        element{.shape = kind::glow, .steer = role::hotspot, .size = 0.05, .brightness = 1, .priority = true},
        element{.shape = kind::ghost,
                .position = 0.7,
                .size = 0.04,
                .color = {0.6f, 1, 0.7f},
                .brightness = 0.375f,
                .sides = 6,
                .softness = 0.1,
                .rim = 0.25,
                .chroma = 0.03},
        element{.shape = kind::ghost,
                .position = 0.45,
                .size = 0.07,
                .color = {0.5f, 0.8f, 1},
                .brightness = 0.25f,
                .sides = 6,
                .softness = 0.1,
                .rim = 0.25,
                .chroma = 0.03},
        element{.shape = kind::ghost,
                .position = 0.2,
                .size = 0.1,
                .color = {0.8f, 0.6f, 1},
                .brightness = 0.2f,
                .sides = 6,
                .softness = 0.1,
                .rim = 0.25,
                .chroma = 0.03},
        element{.shape = kind::ghost,
                .position = -0.05,
                .size = 0.06,
                .color = {1, 0.7f, 0.5f},
                .brightness = 0.3f,
                .sides = 6,
                .softness = 0.1,
                .rim = 0.25,
                .chroma = 0.03},
        element{.shape = kind::ghost,
                .position = -0.3,
                .size = 0.13,
                .color = {0.5f, 1, 0.9f},
                .brightness = 0.15f,
                .sides = 6,
                .softness = 0.1,
                .rim = 0.25,
                .chroma = 0.03},
        element{.shape = kind::ghost,
                .position = -0.55,
                .size = 0.09,
                .color = {1, 0.6f, 0.7f},
                .brightness = 0.225f,
                .sides = 6,
                .softness = 0.1,
                .rim = 0.25,
                .chroma = 0.03},
        element{.shape = kind::ghost,
                .position = -0.8,
                .size = 0.17,
                .color = {0.6f, 0.7f, 1},
                .brightness = 0.125f,
                .sides = 6,
                .softness = 0.1,
                .rim = 0.25,
                .chroma = 0.03},
        element{.shape = kind::ghost,
                .position = -1.1,
                .size = 0.11,
                .color = {1, 0.9f, 0.5f},
                .brightness = 0.2f,
                .sides = 6,
                .softness = 0.1,
                .rim = 0.25,
                .chroma = 0.03},
    };

    static constexpr std::array LENSES{
        lens{"Basic Glow", BASIC_GLOW}, lens{"Prime", PRIME}, lens{"Zoom", ZOOM},
        lens{"Anamorphic", ANAMORPHIC}, lens{"Sun", SUN},     lens{"Hex Ghosts", HEX_GHOSTS},
    };

    std::span<const lens> lenses()
    {
        return LENSES;
    }

    // one element resolved to pixels
    struct placed
    {
        const element* e = nullptr;
        double cx = 0; // pixels, y down
        double cy = 0;
        double rx = 0; // radius or length, pixels
        double ry = 0;
        double width = 0;  // star and streak half width, pixels
        double rotate = 0; // radians
        int rays = 0;
        double reach_x = 0;
        double reach_y = 0;
        color::rgb color{};
        std::vector<std::array<float, 2>> normals{}; // of a ghost's sides; none for circles
        std::vector<float> inv_lengths{};            // of a star's rays, pixels; one more for rounding
    };

    // the polygon sides' normals over their distance from the centre: the largest dot product with a point is its
    // distance as a fraction of the one to the edge
    static std::vector<std::array<float, 2>> side_normals(int sides, double rotate)
    {
        std::vector<std::array<float, 2>> out;
        for (int i = 0; sides >= 3 && i < sides; ++i)
        {
            const double a = rotate + (std::numbers::pi / 2.0) + ((i + 0.5) * 2.0 * std::numbers::pi / sides);
            const double inner = std::cos(std::numbers::pi / sides);
            out.push_back({static_cast<float>(std::cos(a) / inner), static_cast<float>(std::sin(a) / inner)});
        }
        return out;
    }

    // the element's 0..1 profile per channel for n pixels from (x, dy) relative to its centre, y up; `v` holds n values
    // per channel, and only ghosts differ between them
    FFX_INLINE static void profile_row(const placed& p, float x, float dy, float* v, int n)
    {
        const element& e = *p.e;
        const auto inv_rx = static_cast<float>(1.0 / p.rx);
        const auto inv_width = static_cast<float>(1.0 / p.width);
        const float ey = dy * static_cast<float>(1.0 / p.ry);
        switch (e.shape)
        {
        case kind::glow:
            for (int i = 0; i < n; ++i)
            {
                const float ex = (x + static_cast<float>(i)) * inv_rx;
                const float f = std::max(0.0f, 1.0f - fastmath::hypot(ex, ey));
                v[i] = f * f;
            }
            break;
        case kind::ghost: {
            float* u = v + (static_cast<std::ptrdiff_t>(n) * 2);
            if (p.normals.empty())
            {
                for (int i = 0; i < n; ++i)
                {
                    u[i] = fastmath::hypot((x + static_cast<float>(i)) * inv_rx, ey);
                }
            }
            else
            {
                std::fill_n(u, n, 0.0f);
                for (const auto& side : p.normals)
                {
                    for (int i = 0; i < n; ++i)
                    {
                        u[i] = std::max(u[i], ((x + static_cast<float>(i)) * inv_rx * side[0]) + (ey * side[1]));
                    }
                }
            }
            const auto rim = static_cast<float>(e.rim);
            const auto inv_soft = static_cast<float>(1.0 / std::max(e.softness, 1e-6));
            for (int c = 0; c < 3; ++c)
            {
                const auto scale = static_cast<float>(1.0 / (1.0 + (e.chroma * (1 - c))));
                float* o = v + (static_cast<std::ptrdiff_t>(n) * c);
                for (int i = 0; i < n; ++i)
                {
                    const float r = u[i] * scale;
                    const float inside = std::clamp((1.0f - r) * inv_soft, 0.0f, 1.0f);
                    o[i] = inside * std::max(0.0f, 1.0f + (rim * ((2.0f * r * r) - 1.0f)));
                }
            }
            break;
        }
        case kind::star: {
            const auto rays = static_cast<float>(p.rays);
            // whole turns are left out: with many rays they would use up the precision of the ray's number
            const double turns = p.rotate / (2.0 * std::numbers::pi);
            const auto turn = static_cast<float>(turns - std::floor(turns));
            const float* inv_length = p.inv_lengths.data();
            for (int i = 0; i < n; ++i)
            {
                const float dx = x + static_cast<float>(i);
                const float r = fastmath::hypot(dx, dy);
                const float a = (fastmath::atan2_turns(dy, dx) - turn) * rays;
                const float j = std::floor(a + 0.5f);
                // turns off the nearest ray, at most half of one with a single ray
                const float delta = (a - j) / rays;
                // past 2^24 rays rounding can still land beside the table
                const int ray = std::clamp(static_cast<int>(j - (rays * std::floor(j / rays))), 0, p.rays);
                const float along = std::max(0.0f, 1.0f - (r * inv_length[ray]));
                const float across = std::max(0.0f, 1.0f - (std::abs(fastmath::sin_reduced(delta)) * r * inv_width));
                const float value = along * along * across;
                v[i] = std::abs(delta) >= 0.25f ? 0.0f : value;
            }
            break;
        }
        case kind::streak: {
            const auto cs = static_cast<float>(std::cos(p.rotate));
            const auto sn = static_cast<float>(std::sin(p.rotate));
            for (int i = 0; i < n; ++i)
            {
                const float dx = x + static_cast<float>(i);
                const float along = (dx * cs) + (dy * sn);
                const float across = (dy * cs) - (dx * sn);
                const float f = std::max(0.0f, 1.0f - (std::abs(along) * inv_rx));
                const float g = std::max(0.0f, 1.0f - (std::abs(across) * inv_width));
                v[i] = f * f * f * g * g;
            }
            break;
        }
        }
    }

    void draw(const image& dst, const lens& l, const settings& s)
    {
        std::vector<placed> items;
        std::uint32_t index = 0;
        for (const element& e : l.elements)
        {
            ++index;
            if (s.priority_only && !e.priority)
            {
                continue;
            }
            placed p{.e = &e};
            p.cx = s.pivot_x + (e.position * (s.hotspot_x - s.pivot_x));
            p.cy = s.pivot_y + (e.position * (s.hotspot_y - s.pivot_y));
            if (!finite(p.cx) || !finite(p.cy))
            {
                continue;
            }
            double size = e.size * s.unit * s.width_scale;
            const color::rgb* steer = &s.other_color;
            p.rotate = e.rotate * std::numbers::pi / 180.0;
            if (e.steer == role::hotspot)
            {
                steer = &s.hotspot_color;
            }
            else if (e.steer == role::rays)
            {
                steer = &s.rays_color;
                size *= s.rays_length;
                p.rotate += s.rays_rotate * std::numbers::pi / 180.0;
            }
            else
            {
                size *= s.other_width;
            }
            p.rx = std::max(std::abs(size), 1e-6);
            p.ry = std::max(std::abs(size * e.aspect * s.rel_height), 1e-6);
            // thin rays keep at least a pixel so they do not vanish
            p.width = std::max(0.75, e.thickness * p.rx * s.rays_thickness);
            p.rays = std::max(1, static_cast<int>(std::lround(e.rays * s.rays_num_scale)));
            if (e.shape == kind::ghost)
            {
                p.normals = side_normals(e.sides, p.rotate);
            }
            for (int ray = 0; e.shape == kind::star && ray <= p.rays; ++ray)
            {
                const auto which = static_cast<std::uint32_t>(ray % p.rays);
                const double length = p.rx * (1.0 - (e.vary * noise::unit(noise::combine(noise::hash(index), which))));
                p.inv_lengths.push_back(static_cast<float>(1.0 / std::max(length, 1e-6)));
            }
            const double spread = (1.0 + std::abs(e.chroma)) * (1.0 + e.softness);
            const bool line = e.shape == kind::star || e.shape == kind::streak;
            p.reach_x = line ? p.rx + p.width : p.rx * spread;
            p.reach_y = line ? p.rx + p.width : p.ry * spread;
            const color::rgb tint = color::sat_scale(e.color, s.saturation);
            for (int c = 0; c < 3; ++c)
            {
                const auto i = static_cast<std::size_t>(c);
                p.color[i] = tint[i] * (*steer)[i] * e.brightness;
            }
            items.push_back(std::move(p));
        }

        const rect& b = dst.bounds;
        const auto gamma = static_cast<float>(s.gamma);
        parallel::for_range(b.y0, b.y1, [&](int y_begin, int y_end) {
            const memory::scratch<float> work(static_cast<std::size_t>(b.width()) * 4);
            noise::row_noise cache;
            for (int y = y_begin; y < y_end; ++y)
            {
                const double py = y + 0.5;
                for (const placed& p : items)
                {
                    if (std::abs(py - p.cy) > p.reach_y)
                    {
                        continue;
                    }
                    // an element can reach further than an int holds
                    const auto column = [&b](double x) {
                        return static_cast<int>(std::clamp(x, static_cast<double>(b.x0), static_cast<double>(b.x1)));
                    };
                    const int x0 = column(std::floor(p.cx - p.reach_x));
                    const int x1 = column(std::ceil(p.cx + p.reach_x) + 1.0);
                    const int n = x1 - x0;
                    if (n <= 0)
                    {
                        continue;
                    }
                    float* v = work.data();
                    float* k = v + (static_cast<std::ptrdiff_t>(n) * 3);
                    profile_row(p, static_cast<float>(x0 + 0.5 - p.cx), static_cast<float>(p.cy - py), v, n);
                    const int distinct = p.e->shape == kind::ghost ? 3 : 1;
                    if (gamma != 1.0f)
                    {
                        for (int i = 0; i < n * distinct; ++i)
                        {
                            v[i] = fastmath::pow(v[i], gamma);
                        }
                    }
                    if (p.e->steer == role::rays && s.atmosphere != nullptr)
                    {
                        const frame& g = s.geometry;
                        s.atmosphere->row(cache, g.to_nx(x0 + 0.5), 1.0 / g.width, g.to_ny(py), k, n);
                        for (int c = 0; c < distinct; ++c)
                        {
                            for (int i = 0; i < n; ++i)
                            {
                                v[(c * n) + i] *= k[i];
                            }
                        }
                    }
                    const float* green = distinct == 3 ? v + n : v;
                    const float* blue = distinct == 3 ? green + n : v;
                    float* d = dst.at(x0, y);
                    for (int i = 0; i < n; ++i)
                    {
                        d[i * 3] += p.color[0] * v[i];
                        d[(i * 3) + 1] += p.color[1] * green[i];
                        d[(i * 3) + 2] += p.color[2] * blue[i];
                    }
                }
            }
        });
    }
} // namespace functional_fx_suite::core::flare
