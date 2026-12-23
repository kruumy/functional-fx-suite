#pragma once

#include "core/buffer.hpp"
#include "core/fastmath.hpp"
#include "core/finite.hpp"
#include "core/frame.hpp"
#include "core/memory.hpp"
#include "core/mip.hpp"
#include "core/parallel.hpp"
#include "core/render_args.hpp"
#include "core/sample.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>
#include <vector>

namespace functional_fx_suite::core::warp
{
    using vec2 = std::array<double, 2>;

    // rotates by `turns`, counter-clockwise in y-up coordinates; make it once and apply it per pixel
    class rotation
    {
      public:
        explicit rotation(double turns)
            : cos_(std::cos(2.0 * std::numbers::pi * turns)), sin_(std::sin(2.0 * std::numbers::pi * turns))
        {
        }
        [[nodiscard]] FFX_INLINE vec2 operator()(const vec2& v) const
        {
            return {cos_ * v[0] - sin_ * v[1], sin_ * v[0] + cos_ * v[1]};
        }

      private:
        double cos_;
        double sin_;
    };

    // centre of pixel (x, y) in xy coordinates
    [[nodiscard]] inline vec2 to_xy(const frame& f, int x, int y)
    {
        return {f.to_nx(x + 0.5) * XY_PER_FRAME_UNIT, f.to_ny(y + 0.5) * XY_PER_FRAME_UNIT};
    }

    // continuous pixel position of a point in xy coordinates
    [[nodiscard]] inline vec2 to_px(const frame& f, const vec2& p)
    {
        return {f.to_px_x(p[0] / XY_PER_FRAME_UNIT), f.to_px_y(p[1] / XY_PER_FRAME_UNIT)};
    }

    // warp lookup: bilinear, or with filter on, trilinear on a box pyramid at the level a
    // footprint (source pixels per output pixel) asks for
    class source
    {
      public:
        source(const image& src, sample::wrap mode, bool filter);

        // whether at() looks at its footprint
        [[nodiscard]] bool filtered() const
        {
            return filter_;
        }
        [[nodiscard]] FFX_INLINE simd::f4 at(double x, double y, float footprint) const
        {
            if (!filter_ || footprint <= 1.0f)
            {
                return pyramid_.lookup4(x, y, 0, mode_);
            }
            const lod l = level_of(fastmath::log2(footprint));
            const simd::f4 a = pyramid_.lookup4(x, y, l.level, mode_);
            if (l.t <= 0.0f)
            {
                return a;
            }
            return a + ((pyramid_.lookup4(x, y, l.level + 1, mode_) - a) * l.t);
        }
        // at() for n positions, 4 floats each into out; `footprint` may be null when not filtered()
        FFX_INLINE void lookups(const float* x, const float* y, const float* footprint, int n, float* out) const
        {
            pyramid_.lookups(x, y, filter_ ? footprint : nullptr, n, out, mode_);
        }
        // sample::line_sum on a fractional pyramid level, whatever the filter
        [[nodiscard]] FFX_INLINE simd::f4 line_sum(const vec2& p, const vec2& step, int n, const float* w,
                                                   float level) const
        {
            const lod l = level_of(level);
            const simd::f4 a = pyramid_.line_sum(p[0], p[1], step[0], step[1], n, w, l.level, mode_);
            if (l.t <= 0.0f)
            {
                return a;
            }
            return a + ((pyramid_.line_sum(p[0], p[1], step[0], step[1], n, w, l.level + 1, mode_) - a) * l.t);
        }

      private:
        struct lod
        {
            int level;
            float t; // towards the next one, 0 on the last
        };
        [[nodiscard]] FFX_INLINE lod level_of(float level) const
        {
            level = std::clamp(level, 0.0f, static_cast<float>(pyramid_.levels() - 1));
            const int l = static_cast<int>(level);
            return {l, level - static_cast<float>(l)};
        }

        mip pyramid_;
        sample::wrap mode_;
        bool filter_;
    };

    // source pixel positions for every output pixel plus one more column and row (for footprints), 2 channels;
    // fn(x, y, xy) returns where output pixel (x, y), centred at xy, reads from, in xy coordinates
    template <class F> [[nodiscard]] buffer field(const render_args& args, const F& fn)
    {
        const rect& d = args.dst.bounds;
        buffer out(rect{d.x0, d.y0, d.x1 + 1, d.y1 + 1}, 2);
        const image& o = out.view();
        parallel::for_range(o.bounds.y0, o.bounds.y1, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                for (int x = o.bounds.x0; x < o.bounds.x1; ++x)
                {
                    vec2 at{};
                    FFX_INLINED at = fn(x, y, to_xy(args.geometry, x, y));
                    const vec2 p = to_px(args.geometry, at);
                    float* q = o.at(x, y);
                    q[0] = static_cast<float>(p[0]);
                    q[1] = static_cast<float>(p[1]);
                }
            }
        });
        return out;
    }

    [[nodiscard]] inline vec2 at(const image& field, int x, int y)
    {
        const float* q = field.at(x, y);
        return {q[0], q[1]};
    }

    // where the pixels of output row y, and the one after its last, read from: a source of positions for row_walk.
    // This one reads the positions stored by field()
    struct field_rows
    {
        const image* field;

        FFX_INLINE void operator()(int y, float* px, float* py) const
        {
            const float* q = field->row(y) + (static_cast<std::ptrdiff_t>(field->bounds.x0) * 2);
            const int n = field->bounds.width();
            for (int i = 0; i < n; ++i)
            {
                px[i] = q[2 * i];
                py[i] = q[(2 * i) + 1];
            }
        }
    };

    // and this one moves every pixel by `amount` times its value in a buffer from offsets()
    struct offset_rows
    {
        const image* offsets;
        float amount;

        FFX_INLINE void operator()(int y, float* px, float* py) const
        {
            const rect& b = offsets->bounds;
            const float* o = offsets->row(y) + (static_cast<std::ptrdiff_t>(b.x0) * 2);
            const auto cx = static_cast<float>(b.x0) + 0.5f;
            const auto cy = static_cast<float>(y) + 0.5f;
            const float k = amount;
            const int n = b.width();
            for (int i = 0; i < n; ++i)
            {
                px[i] = cx + static_cast<float>(i) + (k * o[2 * i]);
                py[i] = cy + (k * o[(2 * i) + 1]);
            }
        }
    };

    // walks a warp's position rows downwards, keeping the one below each for the footprints
    template <class Rows> class row_walk
    {
      public:
        // `width` output pixels per row; footprints only when `sized`
        row_walk(const Rows& rows, int width, bool sized)
            : rows_(&rows), width_(width), sized_(sized), store_((static_cast<std::size_t>(width) + 1) * 5)
        {
        }
        // moves to row y
        FFX_INLINE void go(int y)
        {
            const std::ptrdiff_t n = static_cast<std::ptrdiff_t>(width_) + 1;
            const auto load = [&](int side, int row) {
                float* p = store_.data() + (side * 2 * n);
                (*rows_)(row, p, p + n);
            };
            if (!sized_)
            {
                load(0, y);
                x_ = store_.data();
                y_ = x_ + n;
                return;
            }
            // the row below becomes the current one
            side_ ^= 1;
            if (!started_ || below_ != y)
            {
                load(side_, y);
            }
            load(side_ ^ 1, y + 1);
            started_ = true;
            below_ = y + 1;
            x_ = store_.data() + (side_ * 2 * n);
            y_ = x_ + n;
            const float* bx = store_.data() + ((side_ ^ 1) * 2 * n);
            const float* by = bx + n;
            float* size = store_.data() + (4 * n);
            for (int i = 0; i < width_; ++i)
            {
                const float ax = x_[i + 1] - x_[i];
                const float ay = y_[i + 1] - y_[i];
                const float dx = bx[i] - x_[i];
                const float dy = by[i] - y_[i];
                size[i] = std::sqrt(std::max((ax * ax) + (ay * ay), (dx * dx) + (dy * dy)));
            }
            size_ = size;
        }
        // where the row's output pixels read from
        [[nodiscard]] FFX_INLINE const float* x() const
        {
            return x_;
        }
        [[nodiscard]] FFX_INLINE const float* y() const
        {
            return y_;
        }
        // the longest step to a neighbouring output pixel, in source pixels; null unless sized
        [[nodiscard]] FFX_INLINE const float* footprints() const
        {
            return size_;
        }

      private:
        const Rows* rows_;
        int width_;
        bool sized_;
        memory::scratch<float> store_; // x and y of two rows, then the footprints
        int side_ = 0;
        bool started_ = false;
        int below_ = 0;
        const float* x_ = nullptr;
        const float* y_ = nullptr;
        const float* size_ = nullptr;
    };

    // dst = the source looked up through a warp's rows
    template <class Rows> void apply_rows(const render_args& args, const Rows& rows, const source& s)
    {
        const image& dst = args.dst;
        const int width = dst.bounds.width();
        parallel::for_range(dst.bounds.y0, dst.bounds.y1, [&](int y_begin, int y_end) {
            row_walk<Rows> walk(rows, width, s.filtered());
            for (int y = y_begin; y < y_end; ++y)
            {
                walk.go(y);
                s.lookups(walk.x(), walk.y(), walk.footprints(), width, dst.at(dst.bounds.x0, y));
            }
        });
    }

    // dst = the source looked up through a field from field()
    void apply(const render_args& args, const image& field, const source& s);

    // blur warp at one pixel: weighted mean of lookups from p0 to p1 (pixels), weight going linearly
    // from e0 to e1, on pyramid level `res_level` or coarser when the path is long
    [[nodiscard]] FFX_INLINE simd::f4 line(const source& s, const vec2& p0, const vec2& p1, float e0, float e1,
                                           int res_level)
    {
        // one texel per tap; past MAX_TAPS a coarser level keeps the taps a texel apart
        constexpr int MAX_TAPS = 64;
        const vec2 d{p1[0] - p0[0], p1[1] - p0[1]};
        const double length = std::sqrt((d[0] * d[0]) + (d[1] * d[1]));
        // paths may come from pixels, which may hold anything
        if (!finite(length))
        {
            return simd::f4{};
        }
        auto level = static_cast<float>(res_level);
        double texels = length / static_cast<double>(1 << res_level);
        if (texels > MAX_TAPS - 1)
        {
            level += fastmath::log2(static_cast<float>(texels / (MAX_TAPS - 1)));
            texels = MAX_TAPS - 1;
        }
        const int taps = std::clamp(static_cast<int>(std::ceil(texels)) + 1, 1, MAX_TAPS);
        std::array<float, MAX_TAPS> w;
        if (taps == 1)
        {
            w[0] = 1.0f;
            const simd::f4 one = s.line_sum({p0[0] + (d[0] * 0.5), p0[1] + (d[1] * 0.5)}, d, 1, w.data(), level);
            return e0 + e1 != 0.0f ? one : simd::f4{};
        }
        const float inv = 1.0f / static_cast<float>(taps - 1);
        // the weights' sum is taps times their mean
        const float total = 0.5f * (e0 + e1) * static_cast<float>(taps);
        const float scale = total != 0.0f ? 1.0f / total : 0.0f;
        for (int i = 0; i < taps; ++i)
        {
            w[static_cast<std::size_t>(i)] = (e0 + ((e1 - e0) * (static_cast<float>(i) * inv))) * scale;
        }
        const double step = 1.0 / (taps - 1);
        return s.line_sum(p0, {d[0] * step, d[1] * step}, taps, w.data(), level);
    }

    // per step rgb weights, and an equal share for alpha
    using step_weights = std::vector<std::array<float, 4>>;

    // per-step weights of the chroma warp: a spectrum through three colors, scaled so each channel of
    // white sums to `brightness` (for the given colors with white balance, else for red, green and blue)
    [[nodiscard]] step_weights spectrum(int steps, std::span<const std::array<double, 3>, 3> colors, bool white_balance,
                                        double brightness);

    // chroma warp: every output pixel is `weights` applied to lookups spread evenly between where two warps point it
    template <class Rows>
    void chroma(const render_args& args, const Rows& from, const Rows& to, const source& s, const step_weights& weights)
    {
        const image& dst = args.dst;
        const int width = dst.bounds.width();
        const int n = static_cast<int>(weights.size());
        const float share = 1.0f / static_cast<float>(n - 1);
        parallel::for_range(dst.bounds.y0, dst.bounds.y1, [&](int y_begin, int y_end) {
            row_walk<Rows> walk0(from, width, s.filtered());
            row_walk<Rows> walk1(to, width, s.filtered());
            const memory::scratch<float> row(static_cast<std::size_t>(width) * 4);
            const memory::scratch<float> at(static_cast<std::size_t>(width) * 3);
            float* px = at.data();
            float* py = px + width;
            float* size = py + width;
            for (int y = y_begin; y < y_end; ++y)
            {
                walk0.go(y);
                walk1.go(y);
                float* d = dst.at(dst.bounds.x0, y);
                std::fill_n(d, static_cast<std::ptrdiff_t>(width) * 4, 0.0f);
                for (int k = 0; k < n; ++k)
                {
                    const float f = static_cast<float>(k) * share;
                    const auto between = [&](const float* a, const float* b, float* o) {
                        for (int i = 0; i < width; ++i)
                        {
                            o[i] = a[i] + ((b[i] - a[i]) * f);
                        }
                    };
                    between(walk0.x(), walk1.x(), px);
                    between(walk0.y(), walk1.y(), py);
                    if (s.filtered())
                    {
                        between(walk0.footprints(), walk1.footprints(), size);
                    }
                    s.lookups(px, py, size, width, row.data());
                    const simd::f4 w = simd::load4(weights[static_cast<std::size_t>(k)].data());
                    for (std::ptrdiff_t i = 0; i < static_cast<std::ptrdiff_t>(width) * 4; i += 4)
                    {
                        simd::store4(d + i, simd::load4(d + i) + (simd::load4(row.data() + i) * w));
                    }
                }
            }
        });
    }

    // the lens gradient's input: luma of the lens (the Background input, else
    // the source) after edges::prepare
    [[nodiscard]] buffer lens(const render_args& args, double blur, double scale);

    // gradient of lens() at (x, y) clamped into its bounds, y up
    [[nodiscard]] vec2 lens_gradient(const image& lens, int x, int y);

    // how far the distort effects move each output pixel (and one more column and row) at Amount 1, in pixels, 2
    // channels: the lens gradient times `rel` per axis, turned, times the matte
    [[nodiscard]] buffer offsets(const render_args& args, const image& lens, const vec2& rel, const rotation& turn,
                                 const image& matte);

    // 1-channel matte value at (x, y) of a buffer from mask::build, 1 when there is none
    [[nodiscard]] inline float matte(const image& m, int x, int y)
    {
        if (m.data == nullptr)
        {
            return 1.0f;
        }
        return m.bounds.contains(x, y) ? *m.at(x, y) : 0.0f;
    }
} // namespace functional_fx_suite::core::warp
