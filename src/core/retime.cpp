#include "core/retime.hpp"
#include "core/finite.hpp"
#include "core/parallel.hpp"
#include <algorithm>
#include <cmath>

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
        parallel::for_pixels(dst.bounds, [&](int x, int y) {
            float* d = dst.at(x, y);
            if (from.data != nullptr && from.bounds.contains(x, y))
            {
                std::copy_n(from.at(x, y), 4, d);
            }
            else
            {
                std::fill_n(d, 4, 0.0f);
            }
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

    double span::weight(double shift, int n) const
    {
        if (!interp)
        {
            return n == std::round(shift) ? 1.0 : 0.0;
        }
        const double k = std::floor(shift);
        const double t = shift - k;
        return n == k ? 1.0 - t : n == k + 1.0 ? t : 0.0;
    }

    void render_shifts(const render_args& args, const span& s, const std::function<double(int, int)>& shift)
    {
        const image& dst = args.dst;
        const auto width = static_cast<std::size_t>(dst.bounds.width());
        const auto index = [&](int x, int y) {
            return static_cast<std::size_t>(y - dst.bounds.y0) * width + static_cast<std::size_t>(x - dst.bounds.x0);
        };
        std::vector<double> shifts(width * static_cast<std::size_t>(dst.bounds.height()));
        parallel::for_pixels(dst.bounds, [&](int x, int y) {
            // clamped so rounding can't step outside the frames the host was asked for; NaN would index anywhere, and
            // core::finite, unlike std::isfinite, still catches it in fast-math builds
            const double t = shift(x, y);
            shifts[index(x, y)] = finite(t) ? std::clamp(t, s.lo, s.hi) : s.lo;
            std::fill_n(dst.at(x, y), 4, 0.0f);
        });

        std::vector<char> used(static_cast<std::size_t>(s.last() - s.first() + 1));
        for (const double t : shifts)
        {
            const int k = static_cast<int>(s.interp ? std::floor(t) : std::round(t));
            used[static_cast<std::size_t>(k - s.first())] = 1;
            if (s.interp && t > k)
            {
                used[static_cast<std::size_t>(k + 1 - s.first())] = 1;
            }
        }
        for (int n = s.first(); n <= s.last(); ++n)
        {
            if (used[static_cast<std::size_t>(n - s.first())] == 0)
            {
                continue;
            }
            const buffer fetched = n == 0 ? buffer{} : args.frame_at(n);
            const image& img = n == 0 ? args.src : fetched.view();
            if (img.data == nullptr)
            {
                continue;
            }
            parallel::for_pixels(dst.bounds, [&](int x, int y) {
                const auto w = static_cast<float>(s.weight(shifts[index(x, y)], n));
                if (w > 0.0f && img.bounds.contains(x, y))
                {
                    const float* p = img.at(x, y);
                    float* d = dst.at(x, y);
                    for (int c = 0; c < 4; ++c)
                    {
                        d[c] += w * p[c];
                    }
                }
            });
        }
    }
} // namespace functional_fx_suite::core::retime
