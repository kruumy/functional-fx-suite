#include "core/fft.hpp"
#include "core/parallel.hpp"
#include "core/sample.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace functional_fx_suite::core::fft
{
    static constexpr int LANES = 8;

    int good_size(int n)
    {
        for (int m = std::max(n, 1);; ++m)
        {
            int r = m;
            for (const int p : {5, 3, 2})
            {
                while (r % p == 0)
                {
                    r /= p;
                }
            }
            if (r == 1)
            {
                return m;
            }
        }
    }

    plan::plan(int n) : n_(n)
    {
        int left = n;
        for (const int p : {4, 2, 3, 5})
        {
            while (left % p == 0)
            {
                const int m = left / p;
                for (int k = 0; k < m; ++k)
                {
                    for (int j = 1; j < p; ++j)
                    {
                        const double a = -2.0 * std::numbers::pi * j * k / left;
                        twiddles_.emplace_back(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
                    }
                }
                radices_.push_back(p);
                left = m;
            }
        }
    }

    FFX_INLINE static lanes add(const lanes& a, const lanes& b)
    {
        return {a.re + b.re, a.im + b.im};
    }
    FFX_INLINE static lanes sub(const lanes& a, const lanes& b)
    {
        return {a.re - b.re, a.im - b.im};
    }
    FFX_INLINE static lanes scaled(const lanes& a, float k)
    {
        return {a.re * k, a.im * k};
    }
    FFX_INLINE static lanes mul(const lanes& a, const lanes& b)
    {
        return {(a.re * b.re) - (a.im * b.im), (a.re * b.im) + (a.im * b.re)};
    }
    // times -i, or i in the inverse transform
    template <bool INVERSE> FFX_INLINE static lanes turned(const lanes& a)
    {
        if constexpr (INVERSE)
        {
            return {simd::f8{} - a.im, a.re};
        }
        else
        {
            return {a.im, simd::f8{} - a.re};
        }
    }

    // the radix-P transform of x, in place
    template <int P, bool INVERSE> FFX_INLINE static void butterfly(simd::array<lanes, P>& x)
    {
        if constexpr (P == 2)
        {
            const lanes a = x[0];
            x[0] = add(a, x[1]);
            x[1] = sub(a, x[1]);
        }
        else if constexpr (P == 3)
        {
            constexpr float SIN = 0.866025404f; // of 120 degrees
            const lanes sum = add(x[1], x[2]);
            const lanes diff = scaled(turned<INVERSE>(sub(x[1], x[2])), SIN);
            const lanes mid = add(x[0], scaled(sum, -0.5f));
            x[0] = add(x[0], sum);
            x[1] = add(mid, diff);
            x[2] = sub(mid, diff);
        }
        else if constexpr (P == 4)
        {
            const lanes a = add(x[0], x[2]);
            const lanes b = sub(x[0], x[2]);
            const lanes c = add(x[1], x[3]);
            const lanes d = turned<INVERSE>(sub(x[1], x[3]));
            x[0] = add(a, c);
            x[1] = add(b, d);
            x[2] = sub(a, c);
            x[3] = sub(b, d);
        }
        else
        {
            constexpr float COS_1 = 0.309016994f; // of 72 and 144 degrees
            constexpr float COS_2 = -0.809016994f;
            constexpr float SIN_1 = 0.951056516f;
            constexpr float SIN_2 = 0.587785252f;
            const lanes a = add(x[1], x[4]);
            const lanes b = add(x[2], x[3]);
            const lanes c = turned<INVERSE>(sub(x[1], x[4]));
            const lanes d = turned<INVERSE>(sub(x[2], x[3]));
            const lanes near = add(x[0], add(scaled(a, COS_1), scaled(b, COS_2)));
            const lanes far = add(x[0], add(scaled(a, COS_2), scaled(b, COS_1)));
            const lanes near_turn = add(scaled(c, SIN_1), scaled(d, SIN_2));
            const lanes far_turn = sub(scaled(c, SIN_2), scaled(d, SIN_1));
            x[0] = add(x[0], add(a, b));
            x[1] = add(near, near_turn);
            x[2] = add(far, far_turn);
            x[3] = sub(far, far_turn);
            x[4] = sub(near, near_turn);
        }
    }

    // one Stockham pass: `s` interleaved transforms of P * m elements each become P * s of m elements
    template <int P, bool INVERSE>
    FFX_INLINE static void pass(const lanes* in, lanes* out, int m, int s, const complex* twiddles)
    {
        for (int k = 0; k < m; ++k)
        {
            simd::array<lanes, P> w;
            for (int j = 1; j < P; ++j)
            {
                const complex t = twiddles[(k * (P - 1)) + j - 1];
                w[j] = {simd::splat8(t.real()), simd::splat8(INVERSE ? -t.imag() : t.imag())};
            }
            const lanes* from = in + (static_cast<std::ptrdiff_t>(k) * s);
            lanes* to = out + (static_cast<std::ptrdiff_t>(k) * s * P);
            const std::ptrdiff_t step = static_cast<std::ptrdiff_t>(m) * s;
            for (int q = 0; q < s; ++q)
            {
                simd::array<lanes, P> x;
                for (int j = 0; j < P; ++j)
                {
                    x[j] = from[q + (j * step)];
                }
                butterfly<P, INVERSE>(x);
                to[q] = x[0];
                for (int j = 1; j < P; ++j)
                {
                    to[q + (j * s)] = mul(x[j], w[j]);
                }
            }
        }
    }

    template <bool INVERSE> FFX_INLINE lanes* plan::run(lanes* data, lanes* work) const
    {
        const complex* t = twiddles_.data();
        int s = 1;
        for (const int p : radices_)
        {
            const int m = n_ / (s * p);
            switch (p)
            {
            case 2:
                pass<2, INVERSE>(data, work, m, s, t);
                break;
            case 3:
                pass<3, INVERSE>(data, work, m, s, t);
                break;
            case 4:
                pass<4, INVERSE>(data, work, m, s, t);
                break;
            default:
                pass<5, INVERSE>(data, work, m, s, t);
                break;
            }
            t += static_cast<std::ptrdiff_t>(m) * (p - 1);
            s *= p;
            std::swap(data, work);
        }
        return data;
    }

    void plan::run(std::span<const complex> in, std::span<complex> out, bool inverse) const
    {
        const auto n = static_cast<std::size_t>(n_);
        const memory::scratch<lanes> work(2 * n);
        cpu::wide([&] {
            lanes* data = work.data();
            for (std::size_t i = 0; i < n; ++i)
            {
                data[i] = {simd::splat8(in[i].real()), simd::splat8(in[i].imag())};
            }
            const lanes* r = inverse ? run<true>(data, data + n) : run<false>(data, data + n);
            for (std::size_t i = 0; i < n; ++i)
            {
                out[i] = {r[i].re[0], r[i].im[0]};
            }
        });
    }

    // the frequency in lane l of block b, or its opposite one
    FFX_INLINE static int frequency(int b, int l, bool opposite, int n)
    {
        const int k = (b * LANES) + l;
        return opposite ? (n - k + n) % n : k % n;
    }

    // Grids after their row pass are kept as blocks of 8 rows by one frequency after the other, which the row
    // transforms leave them in. The column transforms want 8 frequencies by one row after the other; these swap between
    // the two.
    FFX_INLINE static void gather(const lanes* grid, int w, int rows, int b, bool opposite, lanes* column)
    {
        for (int y = 0; y < rows; y += LANES)
        {
            const lanes* block = grid + (static_cast<std::ptrdiff_t>(y / LANES) * w);
            simd::array<simd::f8, LANES> re;
            simd::array<simd::f8, LANES> im;
            for (int l = 0; l < LANES; ++l)
            {
                const lanes& v = block[frequency(b, l, opposite, w)];
                re[l] = v.re;
                im[l] = v.im;
            }
            simd::transpose8(re);
            simd::transpose8(im);
            for (int i = 0; i < std::min(LANES, rows - y); ++i)
            {
                column[y + i] = {re[i], im[i]};
            }
        }
    }
    // `blocks` of 8 frequencies are scattered in all, each on a thread of its own. The last one reaches past the middle
    // into the opposite ones, or past the end of a short row, and only the first writer below may write those.
    FFX_INLINE static void scatter(const lanes* column, lanes* grid, int w, int y_begin, int y_end, int b, int blocks,
                                   bool opposite)
    {
        const auto writes = [&](int l) {
            const int k = (b * LANES) + l;
            return k < w && (!opposite || frequency(b, l, true, w) >= blocks * LANES);
        };
        for (int y = y_begin; y < y_end; y += LANES)
        {
            lanes* block = grid + (static_cast<std::ptrdiff_t>(y / LANES) * w);
            simd::array<simd::f8, LANES> re{};
            simd::array<simd::f8, LANES> im{};
            for (int i = 0; i < std::min(LANES, y_end - y); ++i)
            {
                re[i] = column[y + i].re;
                im[i] = column[y + i].im;
            }
            simd::transpose8(re);
            simd::transpose8(im);
            for (int l = 0; l < LANES; ++l)
            {
                if (writes(l))
                {
                    block[frequency(b, l, opposite, w)] = {re[l], im[l]};
                }
            }
        }
    }

    static int blocks(int n)
    {
        return (n + LANES - 1) / LANES;
    }

    // Two channels ride in one complex grid: kernels are real, so they stay apart. Padding by the kernel's reach keeps
    // the circular wrap out of the pixels we keep.
    convolver::convolver(const image& img, int reach_x, int reach_y, edge mode)
        : bounds_(img.bounds), channels_(img.channels), reach_x_(reach_x), reach_y_(reach_y),
          rows_(good_size(std::max(img.bounds.width(), 0) + (2 * reach_x))),
          cols_(good_size(std::max(img.bounds.height(), 0) + (2 * reach_y))), row_blocks_(blocks(cols_.size())),
          col_blocks_(blocks((rows_.size() / 2) + 1)),
          spectrum_(static_cast<std::size_t>((channels_ + 1) / 2) * col_blocks_ * 2 * cols_.size())
    {
        if (!bounds_.empty())
        {
            load(img, mode);
        }
    }

    void convolver::load(const image& img, edge mode)
    {
        const int w = bounds_.width();
        const int h = bounds_.height();
        const int gw = rows_.size();
        const int gh = cols_.size();
        // the image position read at padded position i of a line of n pixels, or -1 for transparent
        const auto source = [mode](int i, int n) {
            switch (mode)
            {
            case edge::transparent:
                return i >= 0 && i < n ? i : -1;
            case edge::repeat:
                return std::clamp(i, 0, n - 1);
            case edge::reflect:
                return sample::resolve(i, 0, n, sample::wrap::reflect) ? i : -1;
            }
            return -1;
        };
        const memory::scratch<lanes> grid(static_cast<std::size_t>(row_blocks_) * gw);
        for (int c = 0; c < channels_; c += 2)
        {
            const bool pair = c + 1 < channels_;
            parallel::for_range(0, row_blocks_, [&](int begin, int end) {
                const memory::scratch<lanes> work(static_cast<std::size_t>(gw) * 2);
                lanes* line = work.data();
                for (int block = begin; block < end; ++block)
                {
                    std::array<const float*, LANES> row{};
                    for (int l = 0; l < LANES; ++l)
                    {
                        const int y = (block * LANES) + l;
                        const int from = y < h + (2 * reach_y_) ? source(y - reach_y_, h) : -1;
                        row[l] = from < 0 ? nullptr : img.at(bounds_.x0, bounds_.y0 + from) + c;
                    }
                    for (int x = 0; x < gw; ++x)
                    {
                        const int from = x < w + (2 * reach_x_) ? source(x - reach_x_, w) : -1;
                        std::array<float, LANES> re{};
                        std::array<float, LANES> im{};
                        if (from >= 0)
                        {
                            for (int l = 0; l < LANES; ++l)
                            {
                                const float* s = row[l];
                                if (s != nullptr)
                                {
                                    s += static_cast<std::ptrdiff_t>(from) * channels_;
                                    re[l] = s[0];
                                    im[l] = pair ? s[1] : 0.0f;
                                }
                            }
                        }
                        line[x] = {simd::load8(re.data()), simd::load8(im.data())};
                    }
                    const lanes* r = rows_.run<false>(line, line + gw);
                    std::copy_n(r, gw, grid.data() + (static_cast<std::ptrdiff_t>(block) * gw));
                }
            });
            parallel::for_range(0, col_blocks_, [&](int begin, int end) {
                const memory::scratch<lanes> work(static_cast<std::size_t>(gh) * 2);
                for (int b = begin; b < end; ++b)
                {
                    for (int side = 0; side < 2; ++side)
                    {
                        gather(grid.data(), gw, gh, b, side == 1, work.data());
                        const lanes* r = cols_.run<false>(work.data(), work.data() + gh);
                        const std::size_t at = (((static_cast<std::size_t>(c / 2) * col_blocks_) + b) * 2) + side;
                        std::copy_n(r, gh, spectrum_.data() + (at * gh));
                    }
                }
            });
        }
    }

    void convolver::run(const image& kernel, const image& out, int y_begin, int y_end) const
    {
        const int w = bounds_.width();
        const int gw = rows_.size();
        const int gh = cols_.size();
        const int kw = kernel.bounds.width();
        const int kh = kernel.bounds.height();
        if (w <= 0 || y_begin >= y_end)
        {
            return;
        }
        // the kernel's rows, its middle pixel at 0; the inverse transform's scale rides along
        const float norm = 1.0f / (static_cast<float>(gw) * static_cast<float>(gh));
        const memory::scratch<lanes> kernel_rows(static_cast<std::size_t>(blocks(kh)) * gw);
        parallel::for_range(0, blocks(kh), [&](int begin, int end) {
            const memory::scratch<lanes> work(static_cast<std::size_t>(gw) * 2);
            for (int block = begin; block < end; ++block)
            {
                std::fill_n(work.data(), gw, lanes{});
                for (int l = 0; l < std::min(LANES, kh - (block * LANES)); ++l)
                {
                    const float* k = kernel.at(kernel.bounds.x0, kernel.bounds.y0 + (block * LANES) + l);
                    for (int x = 0; x < kw; ++x)
                    {
                        work[static_cast<std::size_t>((x - (kw / 2) + gw) % gw)].re[l] = k[x] * norm;
                    }
                }
                const lanes* r = rows_.run<false>(work.data(), work.data() + gw);
                std::copy_n(r, gw, kernel_rows.data() + (static_cast<std::ptrdiff_t>(block) * gw));
            }
        });

        // the padded rows to compute
        const int first = y_begin - bounds_.y0 + reach_y_;
        const int last = y_end - bounds_.y0 + reach_y_;
        const int first_block = first / LANES;
        const memory::scratch<lanes> grid(static_cast<std::size_t>(row_blocks_) * gw);
        for (int c = 0; c < channels_; c += 2)
        {
            const bool pair = c + 1 < channels_;
            parallel::for_range(0, col_blocks_, [&](int begin, int end) {
                const auto n = static_cast<std::size_t>(gh);
                const memory::scratch<lanes> work(n * 4);
                lanes* column = work.data();
                lanes* line = work.data() + (2 * n);
                for (int b = begin; b < end; ++b)
                {
                    // its rows above the middle one wrap round to the end
                    gather(kernel_rows.data(), gw, kh, b, false, line);
                    std::copy_n(line + (kh / 2), kh - (kh / 2), column);
                    std::fill(column + (kh - (kh / 2)), column + (n - (kh / 2)), lanes{});
                    std::copy_n(line, kh / 2, column + (n - (kh / 2)));
                    const lanes* k = cols_.run<false>(column, column + n);
                    for (int side = 0; side < 2; ++side)
                    {
                        const std::size_t at = (((static_cast<std::size_t>(c / 2) * col_blocks_) + b) * 2) + side;
                        const lanes* s = spectrum_.data() + (at * n);
                        if (side == 0)
                        {
                            for (int y = 0; y < gh; ++y)
                            {
                                line[y] = mul(s[y], k[y]);
                            }
                        }
                        else
                        {
                            // a real kernel's spectrum at the opposite frequency is the conjugate
                            for (int y = 0; y < gh; ++y)
                            {
                                const lanes& o = k[y == 0 ? 0 : gh - y];
                                line[y] = mul(s[y], {o.re, simd::f8{} - o.im});
                            }
                        }
                        const lanes* r = cols_.run<true>(line, line + n);
                        scatter(r, grid.data(), gw, first_block * LANES, last, b, col_blocks_, side == 1);
                    }
                }
            });
            parallel::for_range(first_block, blocks(last), [&](int begin, int end) {
                const memory::scratch<lanes> work(static_cast<std::size_t>(gw));
                for (int block = begin; block < end; ++block)
                {
                    const lanes* r =
                        rows_.run<true>(grid.data() + (static_cast<std::ptrdiff_t>(block) * gw), work.data()) +
                        reach_x_;
                    for (int l = 0; l < LANES; ++l)
                    {
                        const int y = (block * LANES) + l;
                        if (y < first || y >= last)
                        {
                            continue;
                        }
                        float* d = out.at(bounds_.x0, bounds_.y0 + y - reach_y_) + c;
                        for (int x = 0; x < w; ++x)
                        {
                            d[0] = r[x].re[l];
                            if (pair)
                            {
                                d[1] = r[x].im[l];
                            }
                            d += channels_;
                        }
                    }
                }
            });
        }
    }

    void convolve(const image& img, const image& kernel, edge mode)
    {
        const convolver c(img, kernel.bounds.width() / 2, kernel.bounds.height() / 2, mode);
        c.run(kernel, img, img.bounds.y0, img.bounds.y1);
    }
} // namespace functional_fx_suite::core::fft
