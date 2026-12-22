#include "effects/digitize.hpp"
#include "core/blur.hpp"
#include "core/color.hpp"
#include "core/fastmath.hpp"
#include "core/mask.hpp"
#include "core/rows.hpp"
#include "core/sample.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

namespace functional_fx_suite::effects::digitize
{
    enum class p : std::uint8_t
    {
        view,
        pixelation,
        pixel_strength,
        pixel_frame_shift,
        block_size,
        block_rel_height,
        pixelation_end,
        wavy,
        wavy_strength,
        wavy_frame_shift,
        wavy_frequency,
        wavy_sharpness,
        wavy_angle,
        wavy_smooth,
        wavy_color,
        wavy_displace_x,
        wavy_displace_y,
        wavy_displace_smooth,
        wavy_end,
        horizontal,
        horizontal_strength,
        horizontal_frame_shift,
        horizontal_frequency,
        horizontal_sharpness,
        horizontal_angle,
        horizontal_smooth,
        horizontal_brightness,
        horizontal_offset,
        horizontal_end,
        matte_use,
        blur_matte,
        invert_matte,
        count
    };

    using core::param;

    static constexpr double UNBOUNDED = 1e6;
    static constexpr double MAX_SHIFT = 100;

    // three layers built from the clip `Frame Shift` frames away: pixel blocks laid over it, then wavy and horizontal
    // lines color-dodged on top. Sizes and displacements are in frame widths, frequencies in lines per frame width,
    // Smooth like other blur widths; Angle 0 draws horizontal lines
    static constexpr std::array<param, static_cast<std::size_t>(p::count)> PARAMS{
        param::choice(21, "view", "View", "Result|Pixelation|Wavy Lines|Horizontal Lines"),
        param::group(22, "pixelation", "Pixelation"),
        param::scalar(23, "pixel_strength", "Strength").value(0.5).range(0, 1),
        param::scalar(24, "pixel_frame_shift", "Frame Shift")
            .value(1)
            .range(-MAX_SHIFT, MAX_SHIFT)
            .slider(-10, 10)
            .digits(0),
        param::scalar(1, "block_size", "Block Size").value(0.0222).range(0.0005, UNBOUNDED).slider(0.002, 0.1),
        param::scalar(2, "block_rel_height", "Block Rel Height").value(0.41).range(0.01, UNBOUNDED).slider(0.1, 10),
        param::group_end(25, "pixelation_end"),
        param::group(26, "wavy", "Wavy Lines"),
        param::scalar(27, "wavy_strength", "Strength").value(0.5).range(0, 1),
        param::scalar(28, "wavy_frame_shift", "Frame Shift")
            .value(1)
            .range(-MAX_SHIFT, MAX_SHIFT)
            .slider(-10, 10)
            .digits(0),
        param::scalar(29, "wavy_frequency", "Frequency").value(242).range(0, UNBOUNDED).slider(0, 1024),
        param::scalar(30, "wavy_sharpness", "Sharpness").value(1.14).range(0.001, 2),
        param::scalar(31, "wavy_angle", "Angle").value(90).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::scalar(32, "wavy_smooth", "Smooth Source").value(0.06).range(0, 1000).slider(0, 1),
        param::color(14, "wavy_color", "Color").value({1.0, 0.25, 0.4}),
        param::scalar(33, "wavy_displace_x", "Horizontal Displacement")
            .value(0.032)
            .range(-UNBOUNDED, UNBOUNDED)
            .slider(-0.2, 0.2),
        param::scalar(34, "wavy_displace_y", "Vertical Displacement")
            .value(0.057)
            .range(-UNBOUNDED, UNBOUNDED)
            .slider(-0.2, 0.2),
        param::scalar(35, "wavy_displace_smooth", "Displacement Smooth").value(0.1).range(0, 1000).slider(0, 1),
        param::group_end(36, "wavy_end"),
        param::group(37, "horizontal", "Horizontal Lines"),
        param::scalar(38, "horizontal_strength", "Strength").value(0.5).range(0, 1),
        param::scalar(39, "horizontal_frame_shift", "Frame Shift")
            .value(1)
            .range(-MAX_SHIFT, MAX_SHIFT)
            .slider(-10, 10)
            .digits(0),
        param::scalar(40, "horizontal_frequency", "Frequency").value(300).range(0, UNBOUNDED).slider(0, 1024),
        param::scalar(41, "horizontal_sharpness", "Sharpness").value(1.4).range(0.001, 2),
        param::scalar(42, "horizontal_angle", "Angle").value(0).range(-UNBOUNDED, UNBOUNDED).slider(-180, 180),
        param::scalar(43, "horizontal_smooth", "Smooth Source").value(0.083).range(0, 1000).slider(0, 1),
        param::scalar(16, "horizontal_brightness", "Brightness").value(1.7).range(0, UNBOUNDED).slider(0, 10),
        param::scalar(44, "horizontal_offset", "Offset").value(-0.2).range(-1, 1),
        param::group_end(45, "horizontal_end"),
        param::choice(18, "matte_use", "Matte Use", "Luma|Alpha"),
        param::scalar(19, "blur_matte", "Blur Matte").value(0).range(0, 1000).slider(0, 2),
        param::toggle(20, "invert_matte", "Invert Matte"),
    };

    enum class view : std::uint8_t
    {
        result,
        pixelation,
        wavy,
        horizontal
    };

    static constexpr std::array LAYERS{
        std::array{p::pixel_strength, p::pixel_frame_shift},
        std::array{p::wavy_strength, p::wavy_frame_shift},
        std::array{p::horizontal_strength, p::horizontal_frame_shift},
    };

    // a layer's frame shift, or 0 when the layer is off
    static int shift_of(const core::param_values& v, std::size_t layer)
    {
        return v.scalar(LAYERS[layer][0]) > 0.0 ? v.whole(LAYERS[layer][1]) : 0;
    }

    static std::vector<int> frame_offsets(const core::param_values& v, int /*frame*/)
    {
        std::vector<int> offsets;
        for (std::size_t i = 0; i < LAYERS.size(); ++i)
        {
            const int n = shift_of(v, i);
            if (n != 0 && std::ranges::find(offsets, n) == offsets.end())
            {
                offsets.push_back(n);
            }
        }
        return offsets;
    }

    // mean premultiplied color of each block of a grid centred on the frame
    struct blocks
    {
        double width = 1; // pixels
        double height = 1;
        double ox = 0;
        double oy = 0;
        int first_row = 0;
        int first_col = 0;
        int rows = 0;
        int cols = 0;
        std::vector<core::sample::pixel> means; // row-major

        [[nodiscard]] int row_of(int y) const
        {
            return static_cast<int>(std::floor((y + 0.5 - oy) / height)) - first_row;
        }
        [[nodiscard]] int col_of(int x) const
        {
            return static_cast<int>(std::floor((x + 0.5 - ox) / width)) - first_col;
        }
        [[nodiscard]] core::sample::pixel at(int x, int y) const
        {
            const int r = row_of(y);
            const int c = col_of(x);
            return r >= 0 && r < rows && c >= 0 && c < cols ? means[static_cast<std::size_t>(r) * cols + c]
                                                            : core::sample::pixel{};
        }
    };

    static blocks measure(const core::image& img, const core::frame& f, double size, double rel_height)
    {
        const core::rect& b = img.bounds;
        blocks out;
        out.width = std::max(1.0, f.to_px(size));
        out.height = std::max(1.0, out.width * rel_height);
        out.ox = f.cx;
        out.oy = f.cy;
        if (b.width() <= 0 || b.height() <= 0)
        {
            return out;
        }
        out.first_row = out.row_of(b.y0);
        out.first_col = out.col_of(b.x0);
        out.rows = out.row_of(b.y1 - 1) + 1;
        out.cols = out.col_of(b.x1 - 1) + 1;
        // the first pixel row of each block row, rows being monotonic in y
        std::vector<int> starts(static_cast<std::size_t>(out.rows) + 1, b.y1);
        for (int y = b.y1 - 1; y >= b.y0; --y)
        {
            starts[static_cast<std::size_t>(out.row_of(y))] = y;
        }
        for (int r = out.rows - 1; r >= 0; --r)
        {
            const auto i = static_cast<std::size_t>(r);
            starts[i] = std::min(starts[i], starts[i + 1]);
        }
        // the same for its columns
        std::vector<int> edges(static_cast<std::size_t>(out.cols) + 1, b.x1);
        for (int x = b.x1 - 1; x >= b.x0; --x)
        {
            edges[static_cast<std::size_t>(out.col_of(x))] = x;
        }
        for (int c = out.cols - 1; c >= 0; --c)
        {
            const auto i = static_cast<std::size_t>(c);
            edges[i] = std::min(edges[i], edges[i + 1]);
        }
        out.means.resize(static_cast<std::size_t>(out.rows) * out.cols);
        core::parallel::for_range(0, out.rows, [&](int begin, int end) {
            std::vector<std::array<double, 4>> sums(static_cast<std::size_t>(out.cols));
            for (int r = begin; r < end; ++r)
            {
                std::ranges::fill(sums, std::array<double, 4>{});
                const int y0 = starts[static_cast<std::size_t>(r)];
                const int y1 = starts[static_cast<std::size_t>(r) + 1];
                for (int y = y0; y < y1; ++y)
                {
                    for (std::size_t c = 0; c < sums.size(); ++c)
                    {
                        core::simd::f4 sum{};
                        for (int x = edges[c]; x < edges[c + 1]; ++x)
                        {
                            sum += core::simd::load4(img.at(x, y));
                        }
                        for (int k = 0; k < 4; ++k)
                        {
                            sums[c][k] += sum[k];
                        }
                    }
                }
                for (std::size_t c = 0; c < sums.size(); ++c)
                {
                    const double count = static_cast<double>(y1 - y0) * (edges[c + 1] - edges[c]);
                    auto& mean = out.means[(static_cast<std::size_t>(r) * out.cols) + c];
                    for (std::size_t k = 0; k < 4; ++k)
                    {
                        mean[k] = count > 0.0 ? static_cast<float>(sums[c][k] / count) : 0.0f;
                    }
                }
            }
        });
        return out;
    }

    // a line pattern in 0..1 across the frame; Sharpness below 1 squares the waves off, above 1 lifts them toward white
    struct lines
    {
        double dx = 0; // cycles per pixel along each axis
        double dy = 0;
        double cx = 0;
        double cy = 0;
        double sharpness = 1;

        lines(const core::frame& f, double frequency, double angle_deg, double sharp)
            : cx(f.cx), cy(f.cy), sharpness(sharp)
        {
            // angle 0 is horizontal lines, so the wave runs along y; pixel y is down
            const double a = angle_deg * std::numbers::pi / 180.0;
            dx = std::sin(a) * frequency / f.width;
            dy = -std::cos(a) * frequency / f.width;
        }

        // out[i] = the pattern at (x[i], y[i])
        FFX_INLINE void row(const double* x, const double* y, float* out, int n) const
        {
            const auto sharp = static_cast<float>(sharpness);
            for (int i = 0; i < n; ++i)
            {
                out[i] = core::fastmath::cos_turns(((x[i] - cx) * dx) + ((y[i] - cy) * dy));
            }
            for (int i = 0; sharp < 1.0f && i < n; ++i)
            {
                const float shaped = core::fastmath::pow(std::abs(out[i]), sharp);
                // 0 to the power of 0 is 1
                const float solid = sharp == 0.0f ? 1.0f : shaped;
                out[i] = out[i] < 0.0f ? -solid : solid;
            }
            for (int i = 0; i < n; ++i)
            {
                const float lifted = sharp < 1.0f ? out[i] : out[i] + ((1.0f - out[i]) * (sharp - 1.0f));
                out[i] = 0.5f + (0.5f * lifted);
            }
        }
    };

    static core::buffer smoothed(const core::image& img, double amount)
    {
        core::buffer out = core::buffer::uninitialized(img.bounds, 4);
        core::blur::gaussian(img, out.view(), amount, amount, core::blur::edge::reflect, 4);
        return out;
    }

    FFX_INLINE static core::simd::f4 straight(const core::simd::f4& s)
    {
        const float a = s[3];
        return a > 0.0f ? core::simd::with_alpha(s * (1.0f / a), s) : core::simd::f4{};
    }

    static void render(const core::render_args& args)
    {
        const core::param_values& v = *args.params;
        const core::frame& f = args.geometry;
        const auto shown = static_cast<view>(v.choice(p::view));

        // each layer's frame, fetched once per distinct shift; the current one when the host has none
        std::array<core::buffer, 3> fetched;
        std::array<core::image, 3> frames;
        for (std::size_t i = 0; i < LAYERS.size(); ++i)
        {
            const int n = shift_of(v, i);
            std::size_t first = 0;
            while (shift_of(v, first) != n)
            {
                ++first;
            }
            if (n != 0 && first == i)
            {
                fetched[i] = args.frame_at(n);
            }
            const core::image* img = fetched[first].view_if_set();
            frames[i] = img != nullptr ? *img : args.src;
        }
        const std::array<float, 3> strength{v.scalar_f(p::pixel_strength), v.scalar_f(p::wavy_strength),
                                            v.scalar_f(p::horizontal_strength)};
        const auto amount = [&](p width) { return core::blur::amount_px(v.scalar(width), f); };

        const blocks pix = strength[0] > 0.0f
                               ? measure(frames[0], f, v.scalar(p::block_size), v.scalar(p::block_rel_height))
                               : blocks{};

        core::buffer wavy;
        core::buffer displace;
        if (strength[1] > 0.0f)
        {
            wavy = smoothed(frames[1], amount(p::wavy_smooth));
            displace = core::buffer::uninitialized(frames[1].bounds, 1);
            const core::image& d = displace.view();
            core::rows::each(d.bounds, [&](int y) {
                const float* s = frames[1].at(d.bounds.x0, y);
                float* l = d.at(d.bounds.x0, y);
                for (int x = 0; x < d.bounds.width(); ++x)
                {
                    l[x] = core::color::luma(s[x * 4], s[(x * 4) + 1], s[(x * 4) + 2]);
                }
            });
            core::blur::gaussian(d, amount(p::wavy_displace_smooth), amount(p::wavy_displace_smooth),
                                 core::blur::edge::reflect);
        }
        const lines wavy_lines(f, v.scalar(p::wavy_frequency), v.scalar(p::wavy_angle), v.scalar(p::wavy_sharpness));
        const double shift_x = f.to_px(v.scalar(p::wavy_displace_x));
        const double shift_y = f.to_px(v.scalar(p::wavy_displace_y));
        const auto& tint = v.vec(p::wavy_color);
        const core::color::rgb color{static_cast<float>(tint[0]), static_cast<float>(tint[1]),
                                     static_cast<float>(tint[2])};
        const float color_luma = core::color::luma(color[0], color[1], color[2]);

        const core::buffer horizontal =
            strength[2] > 0.0f ? smoothed(frames[2], amount(p::horizontal_smooth)) : core::buffer{};
        const lines horizontal_lines(f, v.scalar(p::horizontal_frequency), v.scalar(p::horizontal_angle),
                                     v.scalar(p::horizontal_sharpness));
        const float brightness = v.scalar_f(p::horizontal_brightness);
        const float offset = v.scalar_f(p::horizontal_offset);

        const core::image& dst = args.dst;
        const int w = dst.bounds.width();
        // each pixel's block, or -1 off the grid
        std::vector<int> column(static_cast<std::size_t>(std::max(w, 0)));
        for (int x = 0; x < w; ++x)
        {
            const int c = pix.col_of(dst.bounds.x0 + x);
            column[static_cast<std::size_t>(x)] = c >= 0 && c < pix.cols ? c : -1;
        }
        core::parallel::for_range(dst.bounds.y0, dst.bounds.y1, [&](int y_begin, int y_end) {
            using core::simd::f4;
            const core::memory::scratch<double> at(static_cast<std::size_t>(w) * 2);
            const core::memory::scratch<float> work(static_cast<std::size_t>(w) * 14);
            double* px = at.data();
            double* py = px + w;
            float* line = work.data();
            float* bend = line + w;
            // each layer as premultiplied color, already scaled by its strength
            float* p_layer = bend + w;
            float* w_layer = p_layer + (static_cast<std::ptrdiff_t>(w) * 4);
            float* h_layer = w_layer + (static_cast<std::ptrdiff_t>(w) * 4);
            const f4 paint = color_luma > 0.0f
                                 ? f4{color[0] / color_luma, color[1] / color_luma, color[2] / color_luma, 0.0f}
                                 : f4{};
            for (int y = y_begin; y < y_end; ++y)
            {
                const double cy = y + 0.5;
                const int block_row = pix.row_of(y);
                const bool on_grid = block_row >= 0 && block_row < pix.rows;
                for (int x = 0; x < w; ++x)
                {
                    const int c = column[static_cast<std::size_t>(x)];
                    const f4 mean =
                        on_grid && c >= 0
                            ? core::simd::load4(pix.means[(static_cast<std::size_t>(block_row) * pix.cols) + c].data())
                            : f4{};
                    core::simd::store4(p_layer + (static_cast<std::ptrdiff_t>(x) * 4), mean * strength[0]);
                }
                std::fill_n(w_layer, static_cast<std::ptrdiff_t>(w) * 8, 0.0f);
                if (const core::image* waves = wavy.view_if_set(); waves != nullptr)
                {
                    // the lines and the smoothed frame both bent by the frame's smoothed luma
                    const core::rect known = displace.view().bounds.intersected(dst.bounds);
                    std::fill_n(bend, w, 0.0f);
                    if (!known.empty() && y >= known.y0 && y < known.y1)
                    {
                        const float* lum = displace.view().at(known.x0, y);
                        float* n = bend + (known.x0 - dst.bounds.x0);
                        for (int x = 0; x < known.width(); ++x)
                        {
                            n[x] = lum[x] - 0.5f;
                        }
                    }
                    for (int x = 0; x < w; ++x)
                    {
                        px[x] = dst.bounds.x0 + x + 0.5 + (bend[x] * shift_x);
                        py[x] = cy - (bend[x] * shift_y);
                    }
                    wavy_lines.row(px, py, line, w);
                    for (int x = 0; x < w; ++x)
                    {
                        const f4 s =
                            straight(core::sample::bilinear4(*waves, px[x], py[x], core::sample::wrap::reflect));
                        // the frame's brightness in lines, recolored to Color at the same luma
                        const float l = core::color::luma(s[0], s[1], s[2]) * line[x];
                        const float a = s[3] * strength[1];
                        const f4 alpha{0.0f, 0.0f, 0.0f, a};
                        core::simd::store4(w_layer + (static_cast<std::ptrdiff_t>(x) * 4), (paint * (l * a)) + alpha);
                    }
                }
                const core::image* h = horizontal.view_if_set();
                const core::rect lined = h != nullptr ? h->bounds.intersected(dst.bounds) : core::rect{};
                if (!lined.empty() && y >= lined.y0 && y < lined.y1)
                {
                    const int n = lined.width();
                    for (int x = 0; x < n; ++x)
                    {
                        px[x] = lined.x0 + x + 0.5;
                        py[x] = cy;
                    }
                    horizontal_lines.row(px, py, line, n);
                    const float* s = h->at(lined.x0, y);
                    float* o = h_layer + (static_cast<std::ptrdiff_t>(lined.x0 - dst.bounds.x0) * 4);
                    for (int x = 0; x < n; ++x)
                    {
                        const f4 c = core::simd::load4(s + (static_cast<std::ptrdiff_t>(x) * 4));
                        // straight times alpha: nothing where there is no alpha
                        const float k = c[3] > 0.0f ? strength[2] : 0.0f;
                        const float lit = std::clamp(((1.0f - line[x]) * brightness) + offset, 0.0f, 1.0f);
                        core::simd::store4(o + (static_cast<std::ptrdiff_t>(x) * 4),
                                           core::simd::with_alpha(c * (lit * k), c * k));
                    }
                }
                float* d = dst.at(dst.bounds.x0, y);
                if (shown != view::result)
                {
                    std::copy_n(shown == view::pixelation ? p_layer
                                : shown == view::wavy     ? w_layer
                                                          : h_layer,
                                static_cast<std::ptrdiff_t>(w) * 4, d);
                    continue;
                }
                for (int x = 0; x < w; ++x)
                {
                    const std::ptrdiff_t i = static_cast<std::ptrdiff_t>(x) * 4;
                    const int sx = dst.bounds.x0 + x;
                    const f4 under = args.src.bounds.contains(sx, y) ? core::simd::load4(args.src.at(sx, y)) : f4{};
                    const f4 over = core::simd::load4(p_layer + i);
                    f4 c = over + (under * (1.0f - over[3]));
                    // the lines dodge the color under them by their alpha, keeping its alpha
                    const float a = c[3];
                    const f4 one = f4{} + 1.0f;
                    for (const float* layer : {w_layer + i, h_layer + i})
                    {
                        const float la = layer[3];
                        if (la <= 0.0f || a <= 0.0f)
                        {
                            continue;
                        }
                        // color dodge on straight color; never darkens, saturates at 1 unless already brighter
                        const f4 base = core::simd::max(c * (1.0f / a), f4{});
                        const f4 blend = core::simd::load4(layer) * (1.0f / la);
                        constexpr float LEAST = 1e-20f;
                        const f4 room = core::simd::max(one - blend, f4{} + LEAST);
                        const f4 dodged = core::simd::max(base, core::simd::min(base / room, one)) * a;
                        const f4 full = core::simd::max(base, one) * a;
                        for (int k = 0; k < 3; ++k)
                        {
                            c[k] = core::color::lerp(c[k], blend[k] >= 1.0f ? full[k] : dodged[k], la);
                        }
                    }
                    core::simd::store4(d + i, c);
                }
            }
        });

        core::mask::apply(args, core::mask::luma_or_alpha(v.choice(p::matte_use)), v.scalar(p::blur_matte),
                          v.toggle(p::invert_matte));
    }

    const core::effect& get()
    {
        static constexpr core::effect EFFECT{
            .match_name = "f_digitize",
            .name = "f_digitize",
            .category = "Functional Stylize",
            .description =
                "Breaks the clip into a digital ghost of a nearby frame: pixel blocks with tinted wavy lines "
                "and fine horizontal lines dodged over them.",
            .params = PARAMS,
            .mask_input = "Matte",
            .background_input = "",
            .time_varying = false,
            .reads_outside = true,
            .render = render,
            .frame_offsets = frame_offsets,
        };
        return EFFECT;
    }
} // namespace functional_fx_suite::effects::digitize
