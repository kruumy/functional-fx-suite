#pragma once

#include "core/image.hpp"
#include "core/parallel.hpp"
#include <algorithm>

// passes over whole rows, which unlike per-pixel ones have loops the compiler can vectorize
namespace functional_fx_suite::core::rows
{
    // runs fn(y) over every row of `area` in parallel
    template <std::invocable<int> Fn> void each(const rect& area, Fn&& fn)
    {
        if (area.empty())
        {
            return;
        }
        parallel::for_range(area.y0, area.y1, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                fn(y);
            }
        });
    }

    // makes img transparent outside `area` and returns the part inside
    inline rect clear_outside(const image& img, const rect& area)
    {
        const rect& b = img.bounds;
        const rect in = b.intersected(area);
        if (in.x0 == b.x0 && in.y0 == b.y0 && in.x1 == b.x1 && in.y1 == b.y1)
        {
            return in;
        }
        each(b, [&](int y) {
            float* p = img.at(b.x0, y);
            float* end = p + (static_cast<std::ptrdiff_t>(b.width()) * img.channels);
            if (in.empty() || y < in.y0 || y >= in.y1)
            {
                std::fill(p, end, 0.0f);
                return;
            }
            std::fill(p, img.at(in.x0, y), 0.0f);
            std::fill(img.at(in.x1, y), end, 0.0f);
        });
        return in;
    }
} // namespace functional_fx_suite::core::rows
