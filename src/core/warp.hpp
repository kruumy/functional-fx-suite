#pragma once

#include "core/buffer.hpp"
#include "core/fastmath.hpp"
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
                    const vec2 p = to_px(args.geometry, fn(x, y, to_xy(args.geometry, x, y)));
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

    // the rows a warp reads its positions from: rows(y, scratch) returns the positions of the pixels of output row y and
    // the one after its last, 2 floats each, using the scratch row if it has to work them out. Here, those of field()
    struct field_rows
    {
        const image* field;

        FFX_INLINE const float* operator()(int y, float* /*scratch*/) const
        {
            return field->row(y) + (static_cast<std::ptrdiff_t>(field->bounds.x0) * 2);
        }
    };

    // the same for every pixel moved by `amount` times its value in a buffer from offsets()
    struct offset_rows
    {
        const image* offsets;
        float amount;

        FFX_INLINE const float* operator()(int y, float* scratch) const
        {
            const rect& b = offsets->bounds;
            const float* o = offsets->row(y) + (static_cast<std::ptrdiff_t>(b.x0) * 2);
            const auto cx = static_cast<float>(b.x0) + 0.5f;
            const auto cy = static_cast<float>(y) + 0.5f;
            const int n = b.width();
            for (int i = 0; i < n; ++i)
            {
                scratch[2 * i] = cx + static_cast<float>(i) + (amount * o[2 * i]);
                scratch[(2 * i) + 1] = cy + (amount * o[(2 * i) + 1]);
            }
            return scratch;
        }
    };

    // walks a warp's position rows downwards, keeping the one below each for footprints
    template <class Rows> class row_walk
    {
      public:
        // `width` output pixels per row; footprints only when `sized`
        row_walk(const Rows& rows, int width, bool sized)
            : rows_(&rows), width_(width), sized_(sized), store_((static_cast<std::size_t>(width) * 5) + 4)
        {
        }
        // moves to row y
        FFX_INLINE void go(int y)
        {
            const auto row = [&](int i) { return store_.data() + (i * 2 * (static_cast<std::ptrdiff_t>(width_) + 1)); };
            if (!sized_)
            {
                q_ = (*rows_)(y, row(0));
                return;
            }
            q_ = below_ != nullptr && below_y_ == y ? below_ : (*rows_)(y, row(side_ ^= 1));
            below_ = (*rows_)(y + 1, row(side_ ^= 1));
            below_y_ = y + 1;
            float* out = store_.data() + (4 * (static_cast<std::ptrdiff_t>(width_) + 1));
            for (int i = 0; i < width_; ++i)
            {
                const float ax = q_[(2 * i) + 2] - q_[2 * i];
                const float ay = q_[(2 * i) + 3] - q_[(2 * i) + 1];
                const float bx = below_[2 * i] - q_[2 * i];
                const float by = below_[(2 * i) + 1] - q_[(2 * i) + 1];
                out[i] = std::sqrt(std::max((ax * ax) + (ay * ay), (bx * bx) + (by * by)));
            }
            size_ = out;
        }
        // where output pixel i of the row reads from
        [[nodiscard]] FFX_INLINE const float* at(int i) const
        {
            return q_ + (static_cast<std::ptrdiff_t>(i) * 2);
        }
        // the longest step to a neighbouring output pixel, in source pixels; only when sized
        [[nodiscard]] FFX_INLINE float footprint(int i) const
        {
            return size_[i];
        }

      private:
        const Rows* rows_;
        int width_;
        bool sized_;
        memory::scratch<float> store_; // two rows of positions, then one of footprints
        int side_ = 0;
        const float* q_ = nullptr;
        const float* below_ = nullptr;
        int below_y_ = 0;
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
                float* d = dst.at(dst.bounds.x0, y);
                for (int i = 0; i < width; ++i, d += 4)
                {
                    const float* q = walk.at(i);
                    simd::store4(d, s.at(q[0], q[1], s.filtered() ? walk.footprint(i) : 0.0f));
                }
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
        auto level = static_cast<float>(res_level);
        double texels = length / static_cast<double>(1 << res_level);
        if (texels > MAX_TAPS - 1)
        {
            level += fastmath::log2(static_cast<float>(texels / (MAX_TAPS - 1)));
            texels = MAX_TAPS - 1;
        }
        const int taps = static_cast<int>(std::ceil(texels)) + 1;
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
            for (int y = y_begin; y < y_end; ++y)
            {
                walk0.go(y);
                walk1.go(y);
                float* d = dst.at(dst.bounds.x0, y);
                for (int i = 0; i < width; ++i, d += 4)
                {
                    const float* a = walk0.at(i);
                    const float* b = walk1.at(i);
                    const float dx = (b[0] - a[0]) * share;
                    const float dy = (b[1] - a[1]) * share;
                    const float size = s.filtered() ? walk0.footprint(i) : 0.0f;
                    const float grow = s.filtered() ? (walk1.footprint(i) - size) * share : 0.0f;
                    simd::f4 sum{};
                    for (int k = 0; k < n; ++k)
                    {
                        const auto f = static_cast<float>(k);
                        sum += s.at(a[0] + (dx * f), a[1] + (dy * f), size + (grow * f)) *
                               simd::load4(weights[static_cast<std::size_t>(k)].data());
                    }
                    simd::store4(d, sum);
                }
            }
        });
    }

    // the lens gradient's input: luma of the lens (the Background input, else
    // the source) after edges::prepare
    [[nodiscard]] buffer lens(const render_args& args, double blur, double scale);

    // gradient of lens() at (x, y) clamped into its bounds, y up
    [[nodiscard]] vec2 lens_gradient(const image& lens, int x, int y);

    // how far the distort effects move each output pixel (and one more column and row) at Amount 1, in pixels, 2 channels:
    // the lens gradient times `rel` per axis, turned, times the matte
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
