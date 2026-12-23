#pragma once

#include <algorithm>

namespace functional_fx_suite::core
{
    // half-open pixel rectangle, y down
    struct rect
    {
        int x0 = 0;
        int y0 = 0;
        int x1 = 0;
        int y1 = 0;

        [[nodiscard]] constexpr bool operator==(const rect&) const = default;
        [[nodiscard]] constexpr int width() const
        {
            return x1 - x0;
        }
        [[nodiscard]] constexpr int height() const
        {
            return y1 - y0;
        }
        [[nodiscard]] constexpr bool empty() const
        {
            return x1 <= x0 || y1 <= y0;
        }
        [[nodiscard]] constexpr bool contains(int x, int y) const
        {
            return x >= x0 && x < x1 && y >= y0 && y < y1;
        }
        // the smallest rect holding both
        [[nodiscard]] constexpr rect united(const rect& o) const
        {
            return {std::min(x0, o.x0), std::min(y0, o.y0), std::max(x1, o.x1), std::max(y1, o.y1)};
        }
        // the overlap of both; empty() when they don't meet
        [[nodiscard]] constexpr rect intersected(const rect& o) const
        {
            return {
                .x0 = std::max(x0, o.x0), .y0 = std::max(y0, o.y0), .x1 = std::min(x1, o.x1), .y1 = std::min(y1, o.y1)};
        }
        // grown by n pixels on every side
        [[nodiscard]] constexpr rect grown(int n) const
        {
            return {.x0 = x0 - n, .y0 = y0 - n, .x1 = x1 + n, .y1 = y1 + n};
        }
    };
} // namespace functional_fx_suite::core
