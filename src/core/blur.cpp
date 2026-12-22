#include "core/blur.hpp"
#include "core/memory.hpp"
#include "core/parallel.hpp"
#include "core/sample.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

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
        std::array<f8, 4> sum{};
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

    // blurs `count` lines of n pixels, `line_step` floats apart, pixels `pixel_step` floats apart, `ch` channels each
    static void blur_lines(const float* src, std::ptrdiff_t src_line, std::ptrdiff_t src_pixel, float* dst,
                           std::ptrdiff_t dst_line, std::ptrdiff_t dst_pixel, int count, int n, int ch,
                           const boxes& by, edge mode)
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
                    if (packed && lines == per_block)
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
        // steps run down the rows, or along x for a horizontal streak; `slant` is how far a line moves sideways per step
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

    // the shares of four values one apart, the second at 0, in a smooth curve through them (Catmull-Rom) at t in [0, 1]
    static std::array<double, 4> curve_shares(double t)
    {
        return {0.5 * t * ((2.0 - t) * t - 1.0), 0.5 * ((t * t * ((3.0 * t) - 5.0)) + 2.0),
                0.5 * t * (((4.0 - (3.0 * t)) * t) + 1.0), 0.5 * t * t * (t - 1.0)};
    }

    // the same for the cubic through all four, which also reaches past the outer ones
    static std::array<double, 4> cubic_shares(double t)
    {
        return {-t * (t - 1.0) * (t - 2.0) / 6.0, (t + 1.0) * (t - 1.0) * (t - 2.0) / 2.0,
                -(t + 1.0) * t * (t - 2.0) / 2.0, (t + 1.0) * t * (t - 1.0) / 6.0};
    }

    // one axis of a blur that runs on fewer, wider cells: what a wide blur leaves is so smooth that a curve through
    // values a fraction of its standard deviation apart meets the real ones
    struct axis
    {
        int pixels = 0;
        int cells = 0;
        std::vector<int> first;    // pixel of each cell, and one past the last cell's last
        std::vector<float> weight; // of the pixels of each cell, `stride` per cell, summing to 1
        int stride = 1;
        std::vector<int> from; // the first of the four cells each pixel's curve goes through, and their shares
        std::vector<std::array<float, 4>> shares;
        boxes by;

        axis(int n, const radii& r, edge mode) : pixels(n), cells(n)
        {
            constexpr double CELLS_PER_DEVIATION = 12.0;
            const double full = variance(r);
            const double wide = std::floor(std::sqrt(full) / CELLS_PER_DEVIATION);
            if (wide >= 2.0)
            {
                // cells that end where the image does, so its edges mean the same to them
                constexpr int FEWEST = 8;
                cells = std::clamp(static_cast<int>(std::ceil(n / wide)), std::min(FEWEST, n), n);
            }
            if (cells == n)
            {
                by.radius = r;
                return;
            }
            const double size = static_cast<double>(n) / cells;
            stride = static_cast<int>(size) + 2;
            first.resize(static_cast<std::size_t>(cells));
            weight.assign(static_cast<std::size_t>(cells) * stride, 0.0f);
            // averaging into cells blurs a little too, which the boxes leave out
            double extra = 0.0;
            for (int c = 0; c < cells; ++c)
            {
                const double begin = c * size;
                const double end = begin + size;
                const int p0 = std::min(static_cast<int>(begin), n - 1);
                first[static_cast<std::size_t>(c)] = p0;
                for (int k = 0; k < stride && p0 + k < n; ++k)
                {
                    const double part = std::max(0.0, std::min(end, p0 + k + 1.0) - std::max(begin, p0 + k + 0.0)) / size;
                    weight[(static_cast<std::size_t>(c) * stride) + k] = static_cast<float>(part);
                    const double away = p0 + k + 0.5 - (begin + (size / 2.0));
                    extra += part * away * away / cells;
                }
            }
            from.resize(static_cast<std::size_t>(n));
            shares.resize(static_cast<std::size_t>(n));
            for (int p = 0; p < n; ++p)
            {
                const double at = ((p + 0.5) / size) - 0.5;
                const int c = static_cast<int>(std::floor(at)) - 1;
                const int start = std::clamp(c, 0, cells - 4);
                std::array<double, 4> share{};
                if (start == c)
                {
                    share = curve_shares(at - c - 1);
                }
                else if (mode == edge::reflect)
                {
                    const std::array<double, 4> all = curve_shares(at - c - 1);
                    for (int k = 0; k < 4; ++k)
                    {
                        int cell = c + k;
                        static_cast<void>(sample::resolve(cell, 0, cells, sample::wrap::reflect));
                        share[static_cast<std::size_t>(cell - start)] += all[k];
                    }
                }
                else
                {
                    share = cubic_shares(at - start - 1);
                }
                from[static_cast<std::size_t>(p)] = start;
                std::ranges::transform(share, shares[static_cast<std::size_t>(p)].begin(),
                                       [](double v) { return static_cast<float>(v); });
            }
            const double each = std::max((full - extra) / (size * size), 0.0) / 3.0;
            const double whole = std::floor((std::sqrt((12.0 * each) + 1.0) - 1.0) / 2.0);
            const double next = whole + 1.0;
            by.radius.fill(static_cast<int>(whole));
            by.part =
                static_cast<float>(((2.0 * whole) + 1.0) * ((whole * next) - (3.0 * each)) / (6.0 * (each - (next * next))));
        }
        [[nodiscard]] bool coarse() const
        {
            return cells < pixels;
        }
        [[nodiscard]] bool blurs() const
        {
            return by.radius[2] > 0 || by.part > 0.0f;
        }
    };

    // the pixels of a row averaged into cells, CH channels each
    template <int CH> FFX_INLINE void shrink_row(const axis& a, const float* src, float* dst)
    {
        for (int c = 0; c < a.cells; ++c)
        {
            const float* s = src + (static_cast<std::ptrdiff_t>(a.first[static_cast<std::size_t>(c)]) * CH);
            const float* w = a.weight.data() + (static_cast<std::ptrdiff_t>(c) * a.stride);
            const int n = std::min(a.stride, a.pixels - a.first[static_cast<std::size_t>(c)]);
            std::array<float, CH> sum{};
            for (int k = 0; k < n; ++k)
            {
                for (int ch = 0; ch < CH; ++ch)
                {
                    sum[ch] += s[(k * CH) + ch] * w[k];
                }
            }
            std::copy_n(sum.data(), CH, dst + (static_cast<std::ptrdiff_t>(c) * CH));
        }
    }

    // and back: a curve through the cells
    template <int CH> FFX_INLINE void stretch_row(const axis& a, const float* src, float* dst, int step)
    {
        const int* from = a.from.data();
        const std::array<float, 4>* shares = a.shares.data();
        for (int x = 0; x < a.pixels; ++x, dst += step)
        {
            const float* s = src + (static_cast<std::ptrdiff_t>(from[x]) * CH);
            const std::array<float, 4>& w = shares[x];
            if constexpr (CH == 4)
            {
                simd::store4(dst, (simd::load4(s) * w[0]) + (simd::load4(s + 4) * w[1]) + (simd::load4(s + 8) * w[2]) +
                                      (simd::load4(s + 12) * w[3]));
            }
            else
            {
                for (int ch = 0; ch < CH; ++ch)
                {
                    dst[ch] = (s[ch] * w[0]) + (s[CH + ch] * w[1]) + (s[(2 * CH) + ch] * w[2]) +
                              (s[(3 * CH) + ch] * w[3]);
                }
            }
        }
    }

    template <int CH>
    static void gaussian_coarse(const image& src, const image& dst, const axis& ax, const axis& ay, edge mode)
    {
        const rect& b = dst.bounds;
        const int row = ax.cells * CH;
        const memory::scratch<float> small(static_cast<std::size_t>(row) * ay.cells);
        parallel::for_range(0, ay.cells, [&](int begin, int end) {
            const std::ptrdiff_t width = static_cast<std::ptrdiff_t>(ax.pixels) * CH;
            const memory::scratch<float> mean(static_cast<std::size_t>(width));
            for (int c = begin; c < end; ++c)
            {
                float* to = small.data() + (static_cast<std::ptrdiff_t>(c) * row);
                float* m = ax.coarse() ? mean.data() : to;
                std::fill_n(m, width, 0.0f);
                const int first = ay.coarse() ? ay.first[static_cast<std::size_t>(c)] : c;
                for (int k = 0; k < ay.stride && first + k < ay.pixels; ++k)
                {
                    const float w =
                        ay.coarse() ? ay.weight[(static_cast<std::size_t>(c) * ay.stride) + k] : 1.0f;
                    const float* s = src.at(b.x0, b.y0 + first + k);
                    if (src.channels == CH)
                    {
                        for (std::ptrdiff_t i = 0; i < width; ++i)
                        {
                            m[i] += s[i] * w;
                        }
                        continue;
                    }
                    for (int x = 0; x < ax.pixels; ++x, s += src.channels)
                    {
                        for (int ch = 0; ch < CH; ++ch)
                        {
                            m[(x * CH) + ch] += s[ch] * w;
                        }
                    }
                }
                if (ax.coarse())
                {
                    shrink_row<CH>(ax, m, to);
                }
            }
        });
        float* s = small.data();
        if (ax.blurs())
        {
            blur_lines(s, row, CH, s, row, CH, ay.cells, ax.cells, CH, ax.by, mode);
        }
        if (ay.blurs())
        {
            blur_lines(s, CH, row, s, CH, row, ax.cells, ay.cells, CH, ay.by, mode);
        }
        parallel::for_range(0, ay.pixels, [&](int begin, int end) {
            const memory::scratch<float> line(static_cast<std::size_t>(row));
            for (int y = begin; y < end; ++y)
            {
                const float* from = s + (static_cast<std::ptrdiff_t>(y) * row);
                if (ay.coarse())
                {
                    const float* a = s + (static_cast<std::ptrdiff_t>(ay.from[static_cast<std::size_t>(y)]) * row);
                    const std::array<float, 4>& w = ay.shares[static_cast<std::size_t>(y)];
                    for (int i = 0; i < row; ++i)
                    {
                        line[i] = (a[i] * w[0]) + (a[i + row] * w[1]) + (a[i + (2 * row)] * w[2]) +
                                  (a[i + (3 * row)] * w[3]);
                    }
                    from = line.data();
                }
                float* d = dst.at(b.x0, b.y0 + y);
                if (ax.coarse())
                {
                    stretch_row<CH>(ax, from, d, dst.channels);
                    continue;
                }
                for (int x = 0; x < ax.pixels; ++x)
                {
                    std::copy_n(from + (static_cast<std::ptrdiff_t>(x) * CH), CH,
                                d + (static_cast<std::ptrdiff_t>(x) * dst.channels));
                }
            }
        });
    }

    void gaussian(const image& src, const image& dst, double amount_x, double amount_y, edge mode, int channels)
    {
        const rect& b = dst.bounds;
        if (b.empty() || channels < 1 || channels > 4)
        {
            return;
        }
        const radii rx = box_radii(amount_x);
        const radii ry = box_radii(amount_y);
        const int w = b.width();
        const int h = b.height();
        const axis ax(w, rx, mode);
        const axis ay(h, ry, mode);
        if (ax.coarse() || ay.coarse())
        {
            constexpr std::array BY_CHANNELS{gaussian_coarse<1>, gaussian_coarse<2>, gaussian_coarse<3>,
                                             gaussian_coarse<4>};
            BY_CHANNELS[static_cast<std::size_t>(channels) - 1](src, dst, ax, ay, mode);
            return;
        }
        const float* s = src.at(b.x0, b.y0);
        std::ptrdiff_t s_stride = src.stride;
        std::ptrdiff_t s_pixel = src.channels;
        float* d = dst.at(b.x0, b.y0);
        if (rx[2] > 0)
        {
            blur_lines(s, s_stride, s_pixel, d, dst.stride, dst.channels, h, w, channels, ax.by, mode);
            s = d;
            s_stride = dst.stride;
            s_pixel = dst.channels;
        }
        if (ry[2] > 0)
        {
            blur_lines(s, s_pixel, s_stride, d, dst.channels, dst.stride, w, h, channels, ay.by, mode);
            s = d;
        }
        if (s != d)
        {
            parallel::for_range(0, h, [&](int y_begin, int y_end) {
                for (int y = y_begin; y < y_end; ++y)
                {
                    for (int x = 0; x < w; ++x)
                    {
                        std::copy_n(s + (y * s_stride) + (x * s_pixel), channels,
                                    d + (y * dst.stride) + (static_cast<std::ptrdiff_t>(x) * dst.channels));
                    }
                }
            });
        }
    }

    void gaussian(const image& img, double amount_x, double amount_y, edge mode)
    {
        gaussian(img, img, amount_x, amount_y, mode, img.channels);
    }
} // namespace functional_fx_suite::core::blur
