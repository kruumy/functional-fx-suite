#include "core/blur.hpp"
#include "core/buffer.hpp"
#include "core/memory.hpp"
#include "core/parallel.hpp"
#include "core/resize.hpp"
#include "core/rows.hpp"
#include "core/sample.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace functional_fx_suite::core::blur
{
    radii split(int total)
    {
        total = std::max(0, total);
        const int first = total / 3;
        const int second = (total - first) / 2;
        return {first, second, total - first - second};
    }

    // gaussian: total reach amount * 4/3, split as evenly as possible over three boxes
    static radii box_radii(double amount)
    {
        constexpr double GAUSS_SCALE = 4.0 / 3.0;
        // capped at INT_MAX before rounding, so a huge blur maxes out instead of overflowing
        const double total =
            std::clamp(amount * GAUSS_SCALE, 0.0, static_cast<double>(std::numeric_limits<int>::max()));
        return split(static_cast<int>(std::lround(total)));
    }

    int reach(double amount)
    {
        const radii r = box_radii(amount);
        return r[0] + r[1] + r[2];
    }

    // lines are blurred this many floats side by side, whichever way they run through the image: four AVX registers of
    // running sums, and few enough that both copies of a line block stay in the L2 cache
    static constexpr int LANES = 32;

    // three box passes; past its radius each box has one more pixel on either side that counts for `part` of the others
    struct boxes
    {
        radii radius{};
        float part = 0;
    };

    // one box pass over n steps of LANES independent floats, zero outside [0, n)
    template <bool PARTIAL> FFX_INLINE void box_pass(const float* src, float* dst, int n, int radius, float part)
    {
        using simd::f8;
        alignas(32) static constexpr float ZERO[LANES]{};
        const f8 inv = simd::splat8(1.0f / static_cast<float>((2.0 * radius) + 1.0 + (2.0 * part)));
        simd::array<f8, 4> sum{};
        const auto at = [&](int i) { return src + (static_cast<std::ptrdiff_t>(i) * LANES); };
        for (int k = 0; k <= radius && k < n; ++k)
        {
            for (int v = 0; v < 4; ++v)
            {
                sum[v] += simd::load8(at(k) + (v * 8));
            }
        }
        for (int i = 0; i < n; ++i, dst += LANES)
        {
            const float* enter = i < n - radius - 1 ? at(i + radius + 1) : ZERO;
            const float* leave = i >= radius ? at(i - radius) : ZERO;
            const float* before = i > radius ? at(i - radius - 1) : ZERO;
            for (int v = 0; v < 4; ++v)
            {
                const f8 in = simd::load8(enter + (v * 8));
                if constexpr (PARTIAL)
                {
                    simd::store8(dst + (v * 8), (sum[v] + ((in + simd::load8(before + (v * 8))) * part)) * inv);
                }
                else
                {
                    simd::store8(dst + (v * 8), sum[v] * inv);
                }
                sum[v] += in - simd::load8(leave + (v * 8));
            }
        }
    }

    // blurs `count` lines of n pixels, `line_step` floats apart, pixels `pixel_step` floats apart, `ch` channels each;
    // `keep_last` leaves the last of four as dst has it
    static void blur_lines(const float* src, std::ptrdiff_t src_line, std::ptrdiff_t src_pixel, float* dst,
                           std::ptrdiff_t dst_line, std::ptrdiff_t dst_pixel, int count, int n, int ch, const boxes& by,
                           edge mode, bool keep_last)
    {
        radii r = by.radius;
        if (mode == edge::reflect)
        {
            // three boxes this much longer than the mirrored line leave under 1/4000 of its contrast; longer ones only
            // cost more
            std::ranges::for_each(r, [n](int& v) { v = static_cast<int>(std::min<long long>(v, 16LL * n)); });
        }
        // reflected edges: pad each line with mirrored pixels so the boxes never read past them
        const int parts = by.part > 0.0f ? 3 : 0;
        const int pad = mode == edge::reflect ? r[0] + r[1] + r[2] + parts : 0;
        const int padded = n + (2 * pad);
        const int per_block = LANES / ch;
        const int used = per_block * ch;
        // lines whose channels are side by side in memory, the columns of an image, go in and out in one copy
        const bool packed = src_line == ch && dst_line == ch;
        parallel::for_range(0, (count + per_block - 1) / per_block, [&](int begin, int end) {
            const std::size_t size = static_cast<std::size_t>(padded) * LANES;
            const memory::scratch<float> a(size);
            const memory::scratch<float> b(size);
            for (int block = begin; block < end; ++block)
            {
                const int first = block * per_block;
                const int lines = std::min(per_block, count - first);
                const float* s_block = src + (first * src_line);
                for (int k = 0; k < padded; ++k)
                {
                    int i = k - pad;
                    if (i < 0 || i >= n)
                    {
                        static_cast<void>(sample::resolve(i, 0, n, sample::wrap::reflect));
                    }
                    const float* s = s_block + (i * src_pixel);
                    float* d = a.data() + (static_cast<std::ptrdiff_t>(k) * LANES);
                    if (packed && lines * ch == LANES)
                    {
                        std::copy_n(s, LANES, d);
                        continue;
                    }
                    if (ch == 4)
                    {
                        for (int l = 0; l < lines; ++l)
                        {
                            simd::store4(d + (l * 4), simd::load4(s + (l * src_line)));
                        }
                    }
                    else if (ch == 1)
                    {
                        for (int l = 0; l < lines; ++l)
                        {
                            d[l] = s[l * src_line];
                        }
                    }
                    else
                    {
                        for (int l = 0; l < lines; ++l)
                        {
                            for (int c = 0; c < ch; ++c)
                            {
                                d[(l * ch) + c] = s[(l * src_line) + c];
                            }
                        }
                    }
                    // the lanes left over are computed too, so keep junk (slow denormals, NaN) out of them
                    if (lines * ch < LANES)
                    {
                        std::fill(d + (static_cast<std::ptrdiff_t>(lines) * ch), d + LANES, 0.0f);
                    }
                }
                if (parts > 0)
                {
                    box_pass<true>(a.data(), b.data(), padded, r[0], by.part);
                    box_pass<true>(b.data(), a.data(), padded, r[1], by.part);
                    box_pass<true>(a.data(), b.data(), padded, r[2], by.part);
                }
                else
                {
                    box_pass<false>(a.data(), b.data(), padded, r[0], 0.0f);
                    box_pass<false>(b.data(), a.data(), padded, r[1], 0.0f);
                    box_pass<false>(a.data(), b.data(), padded, r[2], 0.0f);
                }
                float* d_block = dst + (first * dst_line);
                const float* out = b.data() + (static_cast<std::ptrdiff_t>(pad) * LANES);
                for (int i = 0; i < n; ++i, out += LANES)
                {
                    float* d = d_block + (i * dst_pixel);
                    if (keep_last)
                    {
                        for (int l = 0; l < lines; ++l)
                        {
                            float* o = d + (l * dst_line);
                            simd::store4(o, simd::with_alpha(simd::load4(out + (l * 4)), simd::load4(o)));
                        }
                    }
                    else if (packed && lines == per_block)
                    {
                        std::copy_n(out, used, d);
                    }
                    else if (ch == 4)
                    {
                        for (int l = 0; l < lines; ++l)
                        {
                            simd::store4(d + (l * dst_line), simd::load4(out + (l * 4)));
                        }
                    }
                    else if (ch == 1)
                    {
                        for (int l = 0; l < lines; ++l)
                        {
                            d[l * dst_line] = out[l];
                        }
                    }
                    else
                    {
                        for (int l = 0; l < lines; ++l)
                        {
                            for (int c = 0; c < ch; ++c)
                            {
                                d[(l * dst_line) + c] = out[(l * ch) + c];
                            }
                        }
                    }
                }
            }
        });
    }

    void streak(const image& src, const image& dst, int dx, int dy, int total, float weight)
    {
        const rect& b = src.bounds;
        const int w = b.width();
        const int h = b.height();
        const radii r = split(total);
        // steps run down the rows, or along x for a horizontal streak; `slant` is how far a line moves sideways per
        // step
        const bool across = dy == 0;
        const int slant = across ? 0 : dx * dy;
        const int n = across ? w : h;
        const int width = across ? h : w;
        // line l is at l + slant * k at step k; those starting outside the image cross it further down
        const int first_line = slant > 0 ? 1 - n : 0;
        const int lines = width + (std::abs(slant) * (n - 1));
        const std::ptrdiff_t src_step = across ? 1 : src.stride;
        const std::ptrdiff_t dst_step = across ? 1 : dst.stride;
        const std::ptrdiff_t src_line = across ? src.stride : 1;
        const std::ptrdiff_t dst_line = across ? dst.stride : 1;
        const float* s = src.at(b.x0, b.y0);
        float* d = dst.at(b.x0, b.y0);
        const auto blocks = (lines + LANES - 1) / LANES;
        const auto pass = [&](int begin, int end) {
            const memory::scratch<float> one(static_cast<std::size_t>(n) * LANES);
            const memory::scratch<float> two(static_cast<std::size_t>(n) * LANES);
            for (int block = begin; block < end; ++block)
            {
                const int line = first_line + (block * LANES);
                // the lanes inside the image at step k
                const auto from = [&](int k) { return std::clamp(-(line + (slant * k)), 0, LANES); };
                const auto to = [&](int k) { return std::clamp(width - (line + (slant * k)), 0, LANES); };
                for (int k = 0; k < n; ++k)
                {
                    float* o = one.data() + (static_cast<std::ptrdiff_t>(k) * LANES);
                    const float* in = s + (k * src_step) + ((line + (slant * k)) * src_line);
                    const int l0 = from(k);
                    const int l1 = to(k);
                    if (l1 - l0 < LANES)
                    {
                        std::fill_n(o, LANES, 0.0f);
                    }
                    for (int l = l0; l < l1; ++l)
                    {
                        o[l] = in[l * src_line];
                    }
                }
                // each box sees zero past the ends of a line, not what the one before spread there
                const auto trim = [&](float* rows) {
                    for (int k = 0; slant != 0 && k < n; ++k)
                    {
                        float* o = rows + (static_cast<std::ptrdiff_t>(k) * LANES);
                        std::fill(o, o + from(k), 0.0f);
                        std::fill(o + to(k), o + LANES, 0.0f);
                    }
                };
                box_pass<false>(one.data(), two.data(), n, r[0], 0.0f);
                trim(two.data());
                box_pass<false>(two.data(), one.data(), n, r[1], 0.0f);
                trim(one.data());
                box_pass<false>(one.data(), two.data(), n, r[2], 0.0f);
                for (int k = 0; k < n; ++k)
                {
                    const float* o = two.data() + (static_cast<std::ptrdiff_t>(k) * LANES);
                    float* out = d + (k * dst_step) + ((line + (slant * k)) * dst_line);
                    const int l1 = to(k);
                    for (int l = from(k); l < l1; ++l)
                    {
                        out[l * dst_line] += weight * o[l];
                    }
                }
            }
        };
        // every pixel is on one line only, so the blocks can add into dst side by side
        parallel::for_range(0, blocks, pass);
    }

    static double variance(const radii& r)
    {
        double sum = 0.0;
        for (const int k : r)
        {
            sum += k * (k + 1.0) / 3.0;
        }
        return sum;
    }

    double variance(double amount)
    {
        return variance(box_radii(amount));
    }

    // three equal boxes of this variance together
    static boxes boxes_of(double variance)
    {
        const double each = std::max(variance, 0.0) / 3.0;
        const double whole = std::floor((std::sqrt((12.0 * each) + 1.0) - 1.0) / 2.0);
        const double next = whole + 1.0;
        boxes b;
        b.radius.fill(static_cast<int>(whole));
        b.part = static_cast<float>(((2.0 * whole) + 1.0) * ((whole * next) - (3.0 * each)) /
                                    (6.0 * (each - (next * next))));
        return b;
    }

    // blurs dst's bounds of src into dst, first the rows, then the columns
    static void blur_both(const image& src, const image& dst, const boxes& bx, const boxes& by, edge mode, int channels,
                          bool keep_last = false)
    {
        const rect& b = dst.bounds;
        const int w = b.width();
        const int h = b.height();
        const float* s = src.at(b.x0, b.y0);
        std::ptrdiff_t s_stride = src.stride;
        std::ptrdiff_t s_pixel = src.channels;
        float* d = dst.at(b.x0, b.y0);
        const auto blurs = [](const boxes& k) { return k.radius[2] > 0 || k.part > 0.0f; };
        if (blurs(bx))
        {
            blur_lines(s, s_stride, s_pixel, d, dst.stride, dst.channels, h, w, channels, bx, mode, keep_last);
            s = d;
            s_stride = dst.stride;
            s_pixel = dst.channels;
        }
        if (blurs(by))
        {
            blur_lines(s, s_pixel, s_stride, d, dst.channels, dst.stride, w, h, channels, by, mode, keep_last);
            s = d;
        }
        if (s != d)
        {
            channels -= keep_last ? 1 : 0;
            rows::each(rect{0, 0, w, h}, [&](int y) {
                for (int x = 0; x < w; ++x)
                {
                    std::copy_n(s + (y * s_stride) + (x * s_pixel), channels,
                                d + (y * dst.stride) + (static_cast<std::ptrdiff_t>(x) * dst.channels));
                }
            });
        }
    }

    void gaussian_on_cells(const image& cells, double amount_x, double amount_y, const resize::axis& x,
                           const resize::axis& y, bool averaged, edge mode)
    {
        // averaging into cells blurs a little too, which the boxes leave out
        const auto boxes_on = [averaged](const resize::axis& a, double amount) {
            const radii r = box_radii(amount);
            const double left = variance(r) - (averaged ? a.spread() : 0.0);
            return a.resizes() ? boxes_of(left / (a.size() * a.size())) : boxes{.radius = r};
        };
        blur_both(cells, cells, boxes_on(x, amount_x), boxes_on(y, amount_y), mode, cells.channels);
    }

    // what a wide blur leaves is so smooth that a curve through values a fraction of its standard deviation apart meets
    // the real ones
    static int cells_for(int pixels, const radii& r)
    {
        constexpr double CELLS_PER_DEVIATION = 12.0;
        constexpr int FEWEST = 8;
        const double wide = std::floor(std::sqrt(variance(r)) / CELLS_PER_DEVIATION);
        return wide >= 2.0 ? std::clamp(static_cast<int>(std::ceil(pixels / wide)), std::min(FEWEST, pixels), pixels)
                           : pixels;
    }

    void gaussian(const image& src, const image& dst, double amount_x, double amount_y, edge mode, int channels)
    {
        const rect& b = dst.bounds;
        if (b.empty() || channels < 1 || channels > 4)
        {
            return;
        }
        // the colors of RGBA images go through with their alpha, as four floats are quicker to move than three
        const bool keep_alpha = channels == 3 && src.channels == 4 && dst.channels == 4;
        channels = keep_alpha ? 4 : channels;
        const radii rx = box_radii(amount_x);
        const radii ry = box_radii(amount_y);
        const int cells_x = cells_for(b.width(), rx);
        const int cells_y = cells_for(b.height(), ry);
        if (cells_x == b.width() && cells_y == b.height())
        {
            blur_both(src, dst, {.radius = rx}, {.radius = ry}, mode, channels, keep_alpha);
            return;
        }
        // a wide blur runs on fewer, wider cells
        const resize::axis ax(b.width(), cells_x, mode == edge::reflect);
        const resize::axis ay(b.height(), cells_y, mode == edge::reflect);
        const buffer small = buffer::uninitialized(rect{0, 0, cells_x, cells_y}, channels);
        resize::shrink(src, b, small.view(), ax, ay);
        gaussian_on_cells(small.view(), amount_x, amount_y, ax, ay, true, mode);
        resize::stretch(small.view(), dst, ax, ay, keep_alpha ? 3 : channels);
    }

    void gaussian(const image& img, double amount_x, double amount_y, edge mode)
    {
        gaussian(img, img, amount_x, amount_y, mode, img.channels);
    }
} // namespace functional_fx_suite::core::blur
