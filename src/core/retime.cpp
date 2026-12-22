#include "core/retime.hpp"
#include "core/rows.hpp"
#include "core/simd.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace functional_fx_suite::core::retime
{
    int block_start(int frame, int length, int start)
    {
        // a plain floor, also at exact negative multiples
        return start + (static_cast<int>(std::floor(static_cast<double>(frame - start) / length)) * length);
    }

    void render(const render_args& args, int offset, mask::source mask_use, double blur_mask, bool invert_mask)
    {
        const buffer fetched = offset != 0 ? args.frame_at(offset) : buffer{};
        const image& from = offset != 0 ? fetched.view() : args.src;
        const image& dst = args.dst;
        const rect in = rows::clear_outside(dst, from.data != nullptr ? from.bounds : rect{});
        rows::each(in, [&](int y) {
            std::copy_n(from.at(in.x0, y), static_cast<std::size_t>(in.width()) * 4, dst.at(in.x0, y));
        });

        mask::apply(args, mask_use, blur_mask, invert_mask);
    }

    int span::first() const
    {
        return static_cast<int>(interp ? std::floor(lo) : std::round(lo));
    }

    int span::last() const
    {
        return static_cast<int>(interp ? std::ceil(hi) : std::round(hi));
    }

    std::vector<int> span::offsets() const
    {
        std::vector<int> out;
        for (int n = first(); n <= last(); ++n)
        {
            if (n != 0)
            {
                out.push_back(n);
            }
        }
        return out;
    }

    // clamps a row of shifts, so rounding can't step outside the frames the host was asked for, and rounds them unless
    // the span interpolates. NaN would index anywhere; reading the exponents as integers catches it (and infinities) in
    // fast-math builds too, which assume neither exists.
    static void settle(const span& s, float* shifts, int n)
    {
        const auto lo = static_cast<float>(s.lo);
        const auto hi = static_cast<float>(s.hi);
        const bool interp = s.interp;
        std::uint32_t fallback = 0;
        std::memcpy(&fallback, &lo, sizeof(fallback));
        for (int i = 0; i < n; ++i)
        {
            std::uint32_t bits = 0;
            std::memcpy(&bits, shifts + i, sizeof(bits));
            constexpr std::uint32_t EXPONENT = 0x7f800000U;
            bits = (bits & EXPONENT) == EXPONENT ? fallback : bits;
            float t = 0.0f;
            std::memcpy(&t, &bits, sizeof(t));
            t = std::clamp(t, lo, hi);
            // half away from zero, as std::round
            const float whole = t < 0.0f ? -std::floor(0.5f - t) : std::floor(t + 0.5f);
            shifts[i] = interp ? t : whole;
        }
    }

    void render_shifts(const render_args& args, const span& s, const std::function<void(int y, float* out)>& shifts)
    {
        const image& dst = args.dst;
        const rect& b = dst.bounds;
        if (b.empty())
        {
            return;
        }
        const int w = b.width();
        const buffer at = buffer::uninitialized(b, 1);
        const int first = s.first();
        const auto frames = static_cast<std::size_t>(s.last() - first + 1);
        // the frames each row reads
        std::vector<char> reads(frames * static_cast<std::size_t>(b.height()));
        parallel::for_range(b.y0, b.y1, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                float* t = at.view().at(b.x0, y);
                shifts(y, t);
                settle(s, t, w);
                char* used = reads.data() + (static_cast<std::size_t>(y - b.y0) * frames);
                for (int x = 0; x < w; ++x)
                {
                    const auto k = static_cast<int>(std::floor(t[x]));
                    used[k - first] = 1;
                    if (t[x] > static_cast<float>(k))
                    {
                        used[k + 1 - first] = 1;
                    }
                }
                std::fill_n(dst.at(b.x0, y), static_cast<std::ptrdiff_t>(w) * 4, 0.0f);
            }
        });
        for (std::size_t k = 0; k < frames; ++k)
        {
            const auto wanted = [&](int y) {
                return reads[(static_cast<std::size_t>(y - b.y0) * frames) + k] != 0;
            };
            int y0 = b.y0;
            int y1 = b.y1;
            for (; y0 < y1 && !wanted(y0); ++y0)
            {
            }
            for (; y1 > y0 && !wanted(y1 - 1); --y1)
            {
            }
            if (y0 == y1)
            {
                continue;
            }
            const int n = first + static_cast<int>(k);
            const buffer fetched = n == 0 ? buffer{} : args.frame_at(n);
            const image& img = n == 0 ? args.src : fetched.view();
            if (img.data == nullptr)
            {
                continue;
            }
            const rect in = rect{b.x0, y0, b.x1, y1}.intersected(img.bounds);
            rows::each(in, [&](int y) {
                if (!wanted(y))
                {
                    return;
                }
                const float* t = at.view().at(in.x0, y);
                const float* p = img.at(in.x0, y);
                float* d = dst.at(in.x0, y);
                const auto frame = static_cast<float>(n);
                // most stretches of a row read a few of the frames only
                constexpr int BLOCK = 32;
                for (int x0 = 0; x0 < in.width(); x0 += BLOCK)
                {
                    const int x1 = std::min(x0 + BLOCK, in.width());
                    float nearest = 1.0f;
                    for (int x = x0; x < x1; ++x)
                    {
                        nearest = std::min(nearest, std::abs(t[x] - frame));
                    }
                    if (nearest >= 1.0f)
                    {
                        continue;
                    }
                    for (int x = x0; x < x1; ++x)
                    {
                        // the two frames around a shift share it; a whole one is a single frame
                        const float share = std::max(0.0f, 1.0f - std::abs(t[x] - frame));
                        const std::ptrdiff_t i = static_cast<std::ptrdiff_t>(x) * 4;
                        simd::store4(d + i, simd::load4(d + i) + (simd::load4(p + i) * share));
                    }
                }
            });
        }
    }
} // namespace functional_fx_suite::core::retime
