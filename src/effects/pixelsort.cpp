#include "effects/pixelsort.hpp"
#include "core/blur.hpp"
#include "core/color.hpp"
#include "core/mask.hpp"
#include "core/memory.hpp"
#include "core/noise.hpp"
#include "core/rows.hpp"
#include "core/sample.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <numeric>
#include <string_view>
#include <utility>
#include <vector>

namespace functional_fx_suite::effects::pixelsort
{
    enum class p : std::uint8_t
    {
        style,
        sort_angle,
        center,
        radial_start_angle,
        radial_degrees_sorted,
        radial_inner_radius,
        ray_length,
        vary_radius,
        start_angle,
        degrees_sorted,
        circle_center,
        vary_start,
        inner_radius,
        thickness,
        sort_type,
        group_by,
        threshold,
        threshold_high,
        sort_direction,
        edge_threshold,
        sort_transparent,
        reverse_sort_direction,
        reveal_mode,
        reveal,
        reveal_noise,
        randomly_restart_sort,
        soften_threshold_mask,
        seed,
        mix_with_source,
        show,
        matte_use,
        blur_matte,
        invert_matte,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;
    static constexpr int STYLE = static_cast<int>(p::style);
    static constexpr std::uint32_t LINEAR = 0b001;
    static constexpr std::uint32_t RADIAL = 0b010;
    static constexpr std::uint32_t CIRCULAR = 0b100;

    static constexpr std::string_view CHANNELS =
        "Monochrome|Average|Minimum|Maximum|Red|Green|Blue|Hue|Saturation|Brightness|Alpha|Lightness";

    // the three styles (popup order Linear, Radial, Circular) share every parameter after the geometry;
    // angles are in degrees, counter-clockwise from the +x axis; radii are in xy units (half frame widths);
    // runs are the pixels whose Group By value lies in the threshold range, split where it jumps by Edge Threshold
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::choice(1, "style", "Style", "Linear|Radial|Circular"),
        param::scalar(2, "sort_angle", "Sort Angle")
            .value(0)
            .range(-UNBOUNDED, UNBOUNDED)
            .slider(-180, 180)
            .enabled_when(STYLE, LINEAR),
        param::point(3, "center", "Center").value({0, 0, 0}).enabled_when(STYLE, RADIAL),
        param::scalar(4, "radial_start_angle", "Start Angle")
            .value(0)
            .range(-UNBOUNDED, UNBOUNDED)
            .slider(-180, 180)
            .enabled_when(STYLE, RADIAL),
        param::scalar(5, "radial_degrees_sorted", "Degrees Sorted")
            .value(360)
            .range(0, 360)
            .enabled_when(STYLE, RADIAL),
        param::scalar(6, "radial_inner_radius", "Inner Radius")
            .value(0.1)
            .range(-UNBOUNDED, UNBOUNDED)
            .slider(0, 2)
            .enabled_when(STYLE, RADIAL),
        param::scalar(7, "ray_length", "Ray Length")
            .value(0.8)
            .range(0, UNBOUNDED)
            .slider(0, 2)
            .enabled_when(STYLE, RADIAL),
        param::scalar(8, "vary_radius", "Vary Radius").value(0.1).range(0, 1).enabled_when(STYLE, RADIAL),
        param::scalar(9, "start_angle", "Start Angle")
            .value(0)
            .range(-UNBOUNDED, UNBOUNDED)
            .slider(-180, 180)
            .enabled_when(STYLE, CIRCULAR),
        param::scalar(10, "degrees_sorted", "Degrees Sorted").value(270).range(0, 360).enabled_when(STYLE, CIRCULAR),
        param::point(11, "circle_center", "Circle Center").value({0, 0, 0}).enabled_when(STYLE, CIRCULAR),
        param::scalar(12, "vary_start", "Vary Start").value(0.15).range(0, 1).enabled_when(STYLE, CIRCULAR),
        param::scalar(13, "inner_radius", "Inner Radius")
            .value(0)
            .range(-UNBOUNDED, UNBOUNDED)
            .slider(0, 2)
            .enabled_when(STYLE, CIRCULAR),
        param::scalar(14, "thickness", "Thickness")
            .value(1.1)
            .range(0, UNBOUNDED)
            .slider(0, 2.2)
            .enabled_when(STYLE, CIRCULAR),
        param::choice(18, "sort_type", "Sort Type", CHANNELS),
        param::choice(27, "group_by", "Group By",
                      "Sort Type|Monochrome|Average|Minimum|Maximum|Red|Green|Blue|Hue|Saturation|Brightness|Alpha|"
                      "Lightness"),
        param::scalar(15, "threshold", "Threshold Low").value(0.3).range(-UNBOUNDED, UNBOUNDED).slider(0, 1),
        param::scalar(28, "threshold_high", "Threshold High")
            .value(UNBOUNDED)
            .range(-UNBOUNDED, UNBOUNDED)
            .slider(0, 1),
        // order kept from the old Sort Below|Sort Above popup so saved projects keep their meaning
        param::choice(16, "sort_direction", "Sort Direction", "Sort Outside Range|Sort Inside Range").value(1),
        param::scalar(29, "edge_threshold", "Edge Threshold").value(1).range(0, UNBOUNDED).slider(0, 1),
        param::toggle(30, "sort_transparent", "Sort Transparent"),
        param::toggle(17, "reverse_sort_direction", "Reverse Sort Direction"),
        param::choice(31, "reveal_mode", "Reveal Mode", "Re-Order|Flow Dark|Flow Bright"),
        param::scalar(32, "reveal", "Reveal").value(1).range(0, 1),
        param::scalar(33, "reveal_noise", "Reveal Noise").value(0).range(0, 1),
        param::scalar(19, "randomly_restart_sort", "Randomly Restart Sort").value(100).range(0, 1000),
        param::scalar(20, "soften_threshold_mask", "Soften Threshold Mask").value(0.1).range(0, UNBOUNDED).slider(0, 1),
        param::scalar(21, "seed", "Seed").value(0.273).range(-UNBOUNDED, UNBOUNDED).slider(0, 1),
        param::scalar(22, "mix_with_source", "Mix With Source").value(0).range(-UNBOUNDED, 1).slider(0, 1),
        param::choice(23, "show", "Show", "Result|Raw Sort Values|Threshold Mask|Random Restart Noise|Combined Mask"),
        param::choice(24, "matte_use", "Matte Use", "Luma|Alpha"),
        param::scalar(25, "blur_matte", "Blur Matte").value(0.05).range(0, 1000).slider(0, 2),
        param::toggle(26, "invert_matte", "Invert Matte"),
    };

    enum class style : std::uint8_t
    {
        linear,
        radial,
        circular
    };

    enum class reveal : std::uint8_t
    {
        reorder,
        flow_dark,
        flow_bright
    };

    enum class show : std::uint8_t
    {
        result,
        sort_values,
        threshold_mask,
        restart_noise,
        combined_mask
    };

    template <int TYPE> FFX_INLINE static float sort_value(const float* c)
    {
        const float hi = std::max(std::max(c[0], c[1]), c[2]);
        const float lo = std::min(std::min(c[0], c[1]), c[2]);
        if constexpr (TYPE == 1)
        {
            return (c[0] + c[1] + c[2]) / 3.0f;
        }
        else if constexpr (TYPE == 2)
        {
            return lo;
        }
        else if constexpr (TYPE == 3 || TYPE == 9)
        {
            return hi;
        }
        else if constexpr (TYPE >= 4 && TYPE <= 6)
        {
            return c[TYPE - 4];
        }
        else if constexpr (TYPE == 7)
        {
            const float range = hi - lo;
            const float inv = range > 0.0f ? 1.0f / range : 0.0f;
            const float h = hi == c[0]   ? (c[1] - c[2]) * inv
                            : hi == c[1] ? 2.0f + (c[2] - c[0]) * inv
                                         : 4.0f + (c[0] - c[1]) * inv;
            const float hue = (h < 0.0f ? h + 6.0f : h) / 6.0f;
            return range > 0.0f ? hue : 0.0f;
        }
        else if constexpr (TYPE == 8)
        {
            return hi > 0.0f ? (hi - lo) / hi : 0.0f;
        }
        else if constexpr (TYPE == 10)
        {
            return c[3];
        }
        else if constexpr (TYPE == 11)
        {
            return (hi + lo) * 0.5f;
        }
        else
        {
            return core::color::luma(c[0], c[1], c[2]);
        }
    }

    // out[i] = the value of pixel i of a row
    template <int TYPE = 11> FFX_INLINE static void sort_values(const float* rgba, int type, float* out, int n)
    {
        if constexpr (TYPE > 0)
        {
            if (type != TYPE)
            {
                sort_values<TYPE - 1>(rgba, type, out, n);
                return;
            }
        }
        for (int i = 0; i < n; ++i)
        {
            out[i] = sort_value<TYPE>(rgba + (static_cast<std::ptrdiff_t>(i) * 4));
        }
    }

    // the pixels that the style's geometry lets be sorted, line after line and in order along each; pixels are indices
    // in reading order
    struct placement
    {
        std::vector<int> start; // of each line in `order`, and the end of the last
        std::vector<int> order;
    };

    // pixel lines along the sort direction that cover every pixel exactly once (y down in pixels)
    static placement place_lines(int w, int h, double angle)
    {
        const double dx = std::cos(angle);
        const double dy = -std::sin(angle);
        const bool shallow = std::abs(dx) >= std::abs(dy);
        const double slope = shallow ? dy / dx : dx / dy;
        const bool forward = shallow ? dx >= 0.0 : dy >= 0.0;
        const int major = shallow ? w : h;
        const int minor = shallow ? h : w;
        const int reach = static_cast<int>(std::lround(std::abs(slope) * major)) + 1;
        const int lines = minor + (2 * reach);
        // how far lines have strayed sideways at each step
        std::vector<int> drift(static_cast<std::size_t>(major));
        for (int a = 0; a < major; ++a)
        {
            drift[static_cast<std::size_t>(a)] = static_cast<int>(std::lround(a * slope));
        }
        // the steps at which line l is inside the image, as drift only ever grows or only ever shrinks
        const auto inside = [&](int l) {
            const int from = l - reach;
            const auto before = [&](int d) { return slope >= 0.0 ? from + d < 0 : from + d >= minor; };
            const auto within = [&](int d) { return slope >= 0.0 ? from + d < minor : from + d >= 0; };
            const auto first = std::partition_point(drift.begin(), drift.end(), before);
            return std::array{static_cast<int>(first - drift.begin()),
                              static_cast<int>(std::partition_point(first, drift.end(), within) - drift.begin())};
        };
        placement out;
        out.start.assign(static_cast<std::size_t>(lines) + 1, 0);
        for (int l = 0; l < lines; ++l)
        {
            const auto [a0, a1] = inside(l);
            out.start[static_cast<std::size_t>(l) + 1] = out.start[static_cast<std::size_t>(l)] + (a1 - a0);
        }
        out.order.resize(static_cast<std::size_t>(out.start.back()));
        core::parallel::for_range(0, lines, [&](int l_begin, int l_end) {
            for (int l = l_begin; l < l_end; ++l)
            {
                const auto [a0, a1] = inside(l);
                int* o = out.order.data() + out.start[static_cast<std::size_t>(l)];
                for (int k = 0; k < a1 - a0; ++k)
                {
                    const int a = forward ? a0 + k : a1 - 1 - k;
                    const int m = l - reach + drift[static_cast<std::size_t>(a)];
                    o[k] = shallow ? (m * w) + a : (a * w) + m;
                }
            }
        });
        return out;
    }

    // rays from a centre, or rings around it
    static placement place_round(const core::render_args& args, const core::param_values& v, bool radial)
    {
        const core::rect& b = args.src.bounds;
        const core::frame& f = args.geometry;
        const int w = b.width();
        const std::uint32_t seed = core::noise::seed_bits(v.scalar(p::seed));
        const auto& c = radial ? v.vec(p::center) : v.vec(p::circle_center);
        const double cx = f.to_px_x(c[0]);
        const double cy = f.to_px_y(c[1]);
        // radii are in xy units
        const double px_per_xy = f.to_px(1.0 / core::XY_PER_FRAME_UNIT);
        const double inner = (radial ? v.scalar(p::radial_inner_radius) : v.scalar(p::inner_radius)) * px_per_xy;
        const double span = (radial ? v.scalar(p::ray_length) : v.scalar(p::thickness)) * px_per_xy;
        const double start = (radial ? v.scalar(p::radial_start_angle) : v.scalar(p::start_angle)) / 360.0;
        const double degrees = (radial ? v.scalar(p::radial_degrees_sorted) : v.scalar(p::degrees_sorted)) / 360.0;
        const double far = std::hypot(std::max(cx - b.x0, b.x1 - cx), std::max(cy - b.y0, b.y1 - cy));
        // rays: one per pixel of circumference at the farthest corner; rings: one per pixel of radius
        const int rays = std::max(8, static_cast<int>(std::ceil(2.0 * std::numbers::pi * far)));
        const int lines = radial ? rays : static_cast<int>(std::ceil(far)) + 1;
        const double vary = radial ? v.scalar(p::vary_radius) : v.scalar(p::vary_start);
        // each line's random number: a ray ends at that fraction of the full length, a ring starts its arc there
        std::vector<double> random(static_cast<std::size_t>(lines));
        for (int l = 0; l < lines; ++l)
        {
            random[static_cast<std::size_t>(l)] =
                core::noise::unit(core::noise::combine(seed, static_cast<std::uint32_t>(l)));
        }
        const std::size_t count = b.empty() ? 0 : static_cast<std::size_t>(w) * b.height();
        const core::memory::scratch<int> line(count);
        const core::memory::scratch<float> along(count);
        core::parallel::for_range(0, b.height(), [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                for (int x = 0; x < w; ++x)
                {
                    const double ox = b.x0 + x + 0.5 - cx;
                    const double oy = cy - (b.y0 + y + 0.5);
                    const double r = std::sqrt((ox * ox) + (oy * oy));
                    const std::size_t i = (static_cast<std::size_t>(y) * w) + x;
                    line[i] = -1;
                    if (r < inner || r > inner + std::max(span, span * (1.0 - vary)))
                    {
                        continue;
                    }
                    double turn = std::atan2(oy, ox) / (2.0 * std::numbers::pi) - start;
                    turn -= std::floor(turn);
                    if (radial)
                    {
                        const int ray = std::min(rays - 1, static_cast<int>(turn * rays));
                        const double end = inner + span * (1.0 - vary * random[static_cast<std::size_t>(ray)]);
                        if (turn <= degrees && r <= end)
                        {
                            line[i] = ray;
                            along[i] = static_cast<float>(r);
                        }
                        continue;
                    }
                    const int ring = static_cast<int>(r);
                    double t = turn - vary * random[static_cast<std::size_t>(ring)];
                    t -= std::floor(t);
                    if (t <= degrees && r <= inner + span)
                    {
                        line[i] = ring;
                        along[i] = static_cast<float>(t);
                    }
                }
            }
        });
        placement out;
        out.start.assign(static_cast<std::size_t>(lines) + 1, 0);
        for (std::size_t i = 0; i < count; ++i)
        {
            if (line[i] >= 0)
            {
                ++out.start[static_cast<std::size_t>(line[i]) + 1];
            }
        }
        std::partial_sum(out.start.begin(), out.start.end(), out.start.begin());
        out.order.resize(static_cast<std::size_t>(out.start.back()));
        std::vector<int> fill(out.start.begin(), out.start.end() - 1);
        for (std::size_t i = 0; i < count; ++i)
        {
            if (line[i] >= 0)
            {
                out.order[static_cast<std::size_t>(fill[static_cast<std::size_t>(line[i])]++)] = static_cast<int>(i);
            }
        }
        core::parallel::for_range(0, lines, [&](int l_begin, int l_end) {
            for (int l = l_begin; l < l_end; ++l)
            {
                std::sort(out.order.begin() + out.start[static_cast<std::size_t>(l)],
                          out.order.begin() + out.start[static_cast<std::size_t>(l) + 1], [&](int a, int c) {
                              return along[static_cast<std::size_t>(a)] < along[static_cast<std::size_t>(c)];
                          });
            }
        });
        return out;
    }

    static placement place(const core::render_args& args, const core::param_values& v)
    {
        const auto mode = static_cast<style>(v.choice(p::style));
        if (mode == style::linear)
        {
            return place_lines(std::max(args.src.bounds.width(), 0), std::max(args.src.bounds.height(), 0),
                               v.scalar(p::sort_angle) * std::numbers::pi / 180.0);
        }
        return place_round(args, v, mode == style::radial);
    }

    // sorts `pixels` by `keys`, smallest or largest first, keeping the order of equal ones
    class key_sorter
    {
      public:
        void sort(const std::vector<float>& keys, std::vector<int>& pixels, bool reverse)
        {
            const std::size_t n = keys.size();
            items_.resize(n);
            for (std::size_t i = 0; i < n; ++i)
            {
                // floats order like their bits once negative ones are flipped; -0 equals 0
                constexpr std::uint32_t SIGN = 0x80000000U;
                auto bits = std::bit_cast<std::uint32_t>(keys[i]);
                bits = bits == SIGN ? 0U : bits;
                bits = (bits & SIGN) != 0 ? ~bits : bits | SIGN;
                bits = reverse ? ~bits : bits;
                items_[i] = (static_cast<std::uint64_t>(bits) << 32) | static_cast<std::uint32_t>(i);
            }
            constexpr std::size_t FEW = 200;
            if (n < FEW)
            {
                // the position in the low bits keeps equal keys in order
                std::ranges::sort(items_);
            }
            else
            {
                by_digits();
            }
            sorted_.resize(n);
            for (std::size_t i = 0; i < n; ++i)
            {
                sorted_[i] = pixels[static_cast<std::uint32_t>(items_[i])];
            }
            pixels.swap(sorted_);
        }

      private:
        // least significant digit first, on the key's 32 bits
        void by_digits()
        {
            constexpr int DIGITS = 4;
            constexpr int BITS = 8;
            constexpr std::size_t SIZE = std::size_t{1} << BITS;
            std::array<std::array<std::uint32_t, SIZE>, DIGITS> counts{};
            for (const std::uint64_t item : items_)
            {
                for (int d = 0; d < DIGITS; ++d)
                {
                    ++counts[d][(item >> (32 + (d * BITS))) % SIZE];
                }
            }
            spare_.resize(items_.size());
            for (int d = 0; d < DIGITS; ++d)
            {
                auto& count = counts[d];
                if (std::ranges::find(count, items_.size()) != count.end())
                {
                    continue; // all the same digit
                }
                std::uint32_t at = 0;
                for (std::uint32_t& c : count)
                {
                    at += std::exchange(c, at);
                }
                for (const std::uint64_t item : items_)
                {
                    spare_[count[(item >> (32 + (d * BITS))) % SIZE]++] = item;
                }
                items_.swap(spare_);
            }
        }

        std::vector<std::uint64_t> items_;
        std::vector<std::uint64_t> spare_;
        std::vector<int> sorted_;
    };

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::image& src = args.src;
        const core::rect& b = src.bounds;
        const core::frame& f = args.geometry;
        const int w = b.width();
        const int type = v.choice(p::sort_type);
        const int group_type = v.choice(p::group_by) - 1;
        const float low = v.scalar_f(p::threshold);
        const float high = v.scalar_f(p::threshold_high);
        const bool inside = v.choice(p::sort_direction) == 1;
        const bool sort_transparent = v.toggle(p::sort_transparent);
        const std::uint32_t seed = core::noise::seed_bits(v.scalar(p::seed));

        // sort values, group values and the soft threshold mask, all from the premultiplied pixels
        const core::buffer values = core::buffer::uninitialized(b, 1);
        const core::buffer own_groups = group_type < 0 ? core::buffer{} : core::buffer::uninitialized(b, 1);
        const core::buffer& groups = group_type < 0 ? values : own_groups;
        const core::buffer soft = core::buffer::uninitialized(b, 1);
        const double freq = v.scalar(p::randomly_restart_sort);
        // what the runs sort by: the values, but pixels where a noise is low take the extreme one, which splits the
        // sorted runs into chunks
        const core::buffer own_keys = freq > 0.0 ? core::buffer::uninitialized(b, 1) : core::buffer{};
        const core::image& keys = freq > 0.0 ? own_keys.view() : values.view();
        core::parallel::for_range(b.y0, b.y1, [&](int y_begin, int y_end) {
            core::noise::row_noise cache;
            const core::memory::scratch<float> noise(static_cast<std::size_t>(std::max(w, 0)));
            for (int y = y_begin; y < y_end; ++y)
            {
                const float* c = src.at(b.x0, y);
                float* s = values.view().at(b.x0, y);
                sort_values(c, type, s, w);
                if (group_type >= 0)
                {
                    sort_values(c, group_type, groups.view().at(b.x0, y), w);
                }
                const float* g = groups.view().at(b.x0, y);
                float* m = soft.view().at(b.x0, y);
                for (int x = 0; x < w; ++x)
                {
                    const bool in_range = g[x] >= low && g[x] <= high;
                    const bool visible = sort_transparent || c[(x * 4) + 3] > 0.0f;
                    m[x] = (in_range == inside) && visible ? 1.0f : 0.0f;
                }
                if (freq > 0.0)
                {
                    constexpr float CHUNK_LEVEL = 0.1f;
                    const double scale = core::XY_PER_FRAME_UNIT * freq;
                    cache.fbm_3d(seed, f.to_nx(b.x0 + 0.5) * scale, scale / f.width, f.to_ny(y + 0.5) * scale, 0.0, 2,
                                 0.5, noise.data(), w);
                    float* k = keys.at(b.x0, y);
                    const float extreme = inside ? 0.0f : 1.0f;
                    for (int x = 0; x < w; ++x)
                    {
                        k[x] = noise[static_cast<std::size_t>(x)] < CHUNK_LEVEL ? extreme : s[x];
                    }
                }
            }
        });
        const double soften = core::blur::amount_px(v.scalar(p::soften_threshold_mask), f);
        core::blur::gaussian(soft.view(), soften, soften, core::blur::edge::reflect);

        // restart dots: single pixels at the noise lattice points whose value is high, each one breaks a run
        core::buffer dots(b, 1);
        if (freq > 0.0)
        {
            constexpr double DOT_LEVEL = 0.8;
            const double scale = core::XY_PER_FRAME_UNIT * freq;
            const auto x0 = static_cast<std::int64_t>(std::floor(f.to_nx(b.x0) * scale));
            const auto x1 = static_cast<std::int64_t>(std::ceil(f.to_nx(b.x1) * scale));
            const auto y0 = static_cast<std::int64_t>(std::floor(f.to_ny(b.y1) * scale));
            const auto y1 = static_cast<std::int64_t>(std::ceil(f.to_ny(b.y0) * scale));
            for (std::int64_t iy = y0; iy <= y1; ++iy)
            {
                for (std::int64_t ix = x0; ix <= x1; ++ix)
                {
                    const auto fx = static_cast<double>(ix);
                    const auto fy = static_cast<double>(iy);
                    if (core::noise::value_2d(seed + 1, fx, fy) <= DOT_LEVEL)
                    {
                        continue;
                    }
                    if (float* d = core::sample::nearest(dots.view(), f.to_px_x(fx / scale), f.to_px_y(fy / scale));
                        d != nullptr)
                    {
                        *d = 1.0f;
                    }
                }
            }
        }

        const auto mode = core::mask::luma_or_alpha(v.choice(p::matte_use));
        const core::buffer matte = core::mask::build(args, mode, v.scalar(p::blur_matte), v.toggle(p::invert_matte));
        const core::buffer combined = core::buffer::uninitialized(b, 1);
        core::rows::each(b, [&](int y) {
            // a matte from mask::build covers the source
            const float* m = matte.view().data != nullptr ? matte.view().at(b.x0, y) : nullptr;
            const float* s = soft.view().at(b.x0, y);
            const float* d = dots.view().at(b.x0, y);
            float* o = combined.view().at(b.x0, y);
            for (int x = 0; x < w; ++x)
            {
                o[x] = (m != nullptr ? m[x] : 1.0f) * s[x] * (1.0f - d[x]);
            }
        });

        // sort each run of included pixels along its line by value; the soft mask then blends it in
        const placement pl = place(args, v);
        const int lines = static_cast<int>(pl.start.size()) - 1;
        const bool reverse = v.toggle(p::reverse_sort_direction);
        const core::buffer sorted = core::buffer::copy_of(src);
        const core::image& out = sorted.view();
        const auto key = [&](int i) { return keys.data[i]; };
        const auto group = [&](int i) { return groups.view().data[i]; };
        const float edge = v.scalar_f(p::edge_threshold);

        // Reveal: Re-Order moves every pixel part of the way from its place to its sorted place; Flow Dark and
        // Flow Bright sort only the darkest or brightest share (by the key's place in the run, plus noise) and keep
        // the others in order behind or ahead of them
        const auto reveal_mode = static_cast<reveal>(v.choice(p::reveal_mode));
        const double revealed = v.scalar(p::reveal);
        const double reveal_noise = v.scalar(p::reveal_noise);
        const bool full = revealed >= 1.0 && reveal_noise <= 0.0;
        // (group, value) pairs ordered lexicographically
        using rank = std::array<double, 2>;
        const auto arrange = [&](const std::vector<int>& run, std::vector<int>& by_value, std::vector<float>& run_keys,
                                 key_sorter& sorter, std::vector<rank>& ranks, std::vector<std::size_t>& order_in_run) {
            by_value = run;
            if (full)
            {
                run_keys.resize(run.size());
                std::ranges::transform(run, run_keys.begin(), key);
                sorter.sort(run_keys, by_value, reverse);
                return;
            }
            const std::size_t n = run.size();
            ranks.resize(n);
            float lo = std::numeric_limits<float>::max();
            float hi = std::numeric_limits<float>::lowest();
            for (const int i : run)
            {
                lo = std::min(lo, key(i));
                hi = std::max(hi, key(i));
            }
            for (std::size_t k = 0; k < n; ++k)
            {
                const double t = static_cast<double>(k) / static_cast<double>(n - 1);
                double kn = hi > lo ? (key(run[k]) - lo) / (hi - lo) : 0.0;
                kn = reverse ? 1.0 - kn : kn;
                kn =
                    std::lerp(kn, core::noise::unit(core::noise::combine(seed + 2, static_cast<std::uint32_t>(run[k]))),
                              reveal_noise);
                switch (reveal_mode)
                {
                case reveal::reorder:
                    ranks[k] = {0.0, std::lerp(t, kn, revealed)};
                    break;
                case reveal::flow_dark:
                    ranks[k] = kn < revealed ? rank{0.0, kn} : rank{1.0, t};
                    break;
                case reveal::flow_bright:
                    ranks[k] = kn > 1.0 - revealed ? rank{1.0, kn} : rank{0.0, t};
                    break;
                }
            }
            order_in_run.resize(n);
            std::iota(order_in_run.begin(), order_in_run.end(), std::size_t{0});
            std::ranges::stable_sort(order_in_run, [&](std::size_t a, std::size_t c) { return ranks[a] < ranks[c]; });
            for (std::size_t k = 0; k < n; ++k)
            {
                by_value[k] = run[order_in_run[k]];
            }
        };

        core::parallel::for_range(0, lines, [&](int l_begin, int l_end) {
            std::vector<int> run;
            std::vector<int> by_value;
            std::vector<float> run_keys;
            key_sorter sorter;
            std::vector<rank> ranks;
            std::vector<std::size_t> order_in_run;
            const float* included = combined.view().data;
            for (int l = l_begin; l < l_end; ++l)
            {
                const auto last = pl.order.begin() + pl.start[static_cast<std::size_t>(l) + 1];
                for (auto it = pl.order.begin() + pl.start[static_cast<std::size_t>(l)]; it != last;)
                {
                    run.clear();
                    for (; it != last; ++it)
                    {
                        if (included[*it] < 0.5f)
                        {
                            ++it;
                            break;
                        }
                        // a jump in the group value starts a new run at this pixel
                        if (!run.empty() && std::abs(group(*it) - group(run.back())) > edge)
                        {
                            break;
                        }
                        run.push_back(*it);
                    }
                    if (run.size() < 2)
                    {
                        continue;
                    }
                    arrange(run, by_value, run_keys, sorter, ranks, order_in_run);
                    for (std::size_t k = 0; k < run.size(); ++k)
                    {
                        const int from = by_value[k];
                        const float* s = src.data + ((from / w) * src.stride) +
                                         (static_cast<std::ptrdiff_t>(from % w) * 4);
                        core::simd::store4(out.data + (static_cast<std::ptrdiff_t>(run[k]) * 4), core::simd::load4(s));
                    }
                }
            }
        });

        const auto what = static_cast<show>(v.choice(p::show));
        const float mix = v.scalar_f(p::mix_with_source);
        const core::image& dst = args.dst;
        const core::rect in = core::rows::clear_outside(dst, b);
        const std::array<const core::buffer*, 4> views{&values, &soft, &dots, &combined};
        const core::image& shown = what == show::result ? combined.view() : views[static_cast<std::size_t>(what) - 1]->view();
        core::rows::each(in, [&](int y) {
            using core::simd::f4;
            const float* s = src.at(in.x0, y);
            const float* r = out.at(in.x0, y);
            const float* g = shown.at(in.x0, y);
            float* d = dst.at(in.x0, y);
            for (int x = 0; x < in.width(); ++x)
            {
                const std::ptrdiff_t i = static_cast<std::ptrdiff_t>(x) * 4;
                const f4 own = core::simd::load4(s + i);
                const f4 result = what == show::result
                                      ? own + ((core::simd::load4(r + i) - own) * std::clamp(g[x], 0.0f, 1.0f))
                                      : f4{g[x], g[x], g[x], 1.0f};
                core::simd::store4(d + i, result + ((own - result) * mix));
            }
        });
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_pixelsort",
            .name = "f_pixelsort",
            .category = "Functional Stylize",
            .description = "Sorts runs of pixels by brightness or color along lines, rays or rings.",
            .params = PARAMS,
            .mask_input = "Matte",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::pixelsort
