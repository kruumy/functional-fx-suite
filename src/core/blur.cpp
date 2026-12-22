#include "core/blur.hpp"
#include "core/memory.hpp"
#include "core/parallel.hpp"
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

    // one box pass over n steps of LANES independent floats, zero outside [0, n)
    FFX_INLINE void box_pass(const float* src, float* dst, int n, int radius)
    {
        using simd::f8;
        alignas(32) static constexpr float ZERO[LANES]{};
        const f8 inv = simd::splat<8>(1.0f / static_cast<float>((2.0 * radius) + 1.0));
        f8 s0{};
        f8 s1{};
        f8 s2{};
        f8 s3{};
        const auto add = [&](const float* enter, const float* leave) {
            s0 += simd::load8(enter) - simd::load8(leave);
            s1 += simd::load8(enter + 8) - simd::load8(leave + 8);
            s2 += simd::load8(enter + 16) - simd::load8(leave + 16);
            s3 += simd::load8(enter + 24) - simd::load8(leave + 24);
        };
        for (int k = 0; k <= radius && k < n; ++k)
        {
            add(src + (static_cast<std::ptrdiff_t>(k) * LANES), ZERO);
        }
        const auto run = [&](int begin, int end, bool enters, bool leaves) {
            const float* enter = src + (static_cast<std::ptrdiff_t>(begin) + radius + 1) * LANES;
            const float* leave = src + (static_cast<std::ptrdiff_t>(begin) - radius) * LANES;
            float* d = dst + (static_cast<std::ptrdiff_t>(begin) * LANES);
            for (int i = begin; i < end; ++i, enter += LANES, leave += LANES, d += LANES)
            {
                simd::store8(d, s0 * inv);
                simd::store8(d + 8, s1 * inv);
                simd::store8(d + 16, s2 * inv);
                simd::store8(d + 24, s3 * inv);
                add(enters ? enter : ZERO, leaves ? leave : ZERO);
            }
        };
        // pixels stop entering at n - radius - 1 and start leaving at radius
        const int last_enter = std::max(0, n - radius - 1);
        const int first_leave = std::min(n, radius);
        const int a = std::min(last_enter, first_leave);
        const int b = std::max(last_enter, first_leave);
        run(0, a, true, false);
        if (last_enter > first_leave)
        {
            run(a, b, true, true);
        }
        else
        {
            run(a, b, false, false);
        }
        run(b, n, false, true);
    }

    // blurs `count` lines of n pixels, `line_step` floats apart, pixels `pixel_step` floats apart, `ch` channels each
    static void blur_lines(const float* src, std::ptrdiff_t src_line, std::ptrdiff_t src_pixel, float* dst,
                           std::ptrdiff_t dst_line, std::ptrdiff_t dst_pixel, int count, int n, int ch, radii r,
                           edge mode)
    {
        if (mode == edge::reflect)
        {
            // three boxes this much longer than the mirrored line leave under 1/4000 of its contrast; longer ones only
            // cost more
            std::ranges::for_each(r, [n](int& v) { v = static_cast<int>(std::min<long long>(v, 16LL * n)); });
        }
        // reflected edges: pad each line with mirrored pixels so the boxes never read past them
        const int pad = mode == edge::reflect ? r[0] + r[1] + r[2] : 0;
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
                box_pass(a.data(), b.data(), padded, r[0]);
                box_pass(b.data(), a.data(), padded, r[1]);
                box_pass(a.data(), b.data(), padded, r[2]);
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
                box_pass(one.data(), two.data(), n, r[0]);
                trim(two.data());
                box_pass(two.data(), one.data(), n, r[1]);
                trim(one.data());
                box_pass(one.data(), two.data(), n, r[2]);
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
        const float* s = src.at(b.x0, b.y0);
        std::ptrdiff_t s_stride = src.stride;
        std::ptrdiff_t s_pixel = src.channels;
        float* d = dst.at(b.x0, b.y0);
        if (rx[2] > 0)
        {
            blur_lines(s, s_stride, s_pixel, d, dst.stride, dst.channels, h, w, channels, rx, mode);
            s = d;
            s_stride = dst.stride;
            s_pixel = dst.channels;
        }
        if (ry[2] > 0)
        {
            blur_lines(s, s_pixel, s_stride, d, dst.channels, dst.stride, w, h, channels, ry, mode);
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
