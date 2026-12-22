#pragma once

#include "core/buffer.hpp"
#include "core/frame.hpp"
#include "core/image.hpp"
#include <algorithm>
#include <array>

namespace functional_fx_suite::core::edges
{
    // edge strength unit: scale * 0.05 * frame width
    inline constexpr double SCALE_PER_FRAME_UNIT = 0.05;

    // straight (unpremultiplied) rgb of `src` over its bounds; effects that leave alpha alone work on this
    [[nodiscard]] buffer straight_rgb(const image& src);
    // the input of edge detection: every channel gaussian-blurred by `smooth` (frame units,
    // reflected edges) and times scale * 0.05 * frame width
    void prepare(const image& img, double smooth, double scale, const frame& f);

    // channel c's neighbour differences two pixels apart (one-sided and doubled at the border), y up
    [[nodiscard]] std::array<float, 2> gradient(const image& img, int x, int y, int c);
    // the same for a whole row, `img` having CHANNELS channels
    template <int CHANNELS> FFX_INLINE void gradient_row(const image& img, int y, int c, float* gx, float* gy)
    {
        const rect& b = img.bounds;
        const int n = b.width();
        const float* row = img.at(b.x0, y) + c;
        const int above = std::max(y - 1, b.y0);
        const int below = std::min(y + 1, b.y1 - 1);
        const float* up = img.at(b.x0, above) + c;
        const float* down = img.at(b.x0, below) + c;
        const float ky = below - above == 1 ? 2.0f : 1.0f;
        for (int x = 0; x < n; ++x)
        {
            gy[x] = (up[x * CHANNELS] - down[x * CHANNELS]) * ky;
        }
        for (int x = 1; x < n - 1; ++x)
        {
            gx[x] = row[(x + 1) * CHANNELS] - row[(x - 1) * CHANNELS];
        }
        for (const int x : {0, n - 1})
        {
            const int left = std::max(x - 1, 0);
            const int right = std::min(x + 1, n - 1);
            gx[x] = (row[right * CHANNELS] - row[left * CHANNELS]) * (right - left == 1 ? 2.0f : 1.0f);
        }
    }

    // edge detection after prepare(): the gradient magnitude of every channel
    [[nodiscard]] buffer magnitude(const image& img);
} // namespace functional_fx_suite::core::edges
