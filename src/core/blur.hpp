#pragma once

#include "core/frame.hpp"
#include "core/image.hpp"
#include "core/resize.hpp"
#include <array>
#include <cstdint>

namespace functional_fx_suite::core::blur
{
    // a "blur width" parameter (frame units) in pixels: width * 0.125 * frame width
    inline constexpr double PIXELS_PER_FRAME_UNIT = 0.125;

    [[nodiscard]] constexpr double amount_px(double width, const frame& f)
    {
        return f.to_px(width) * PIXELS_PER_FRAME_UNIT;
    }

    // what the blur sees past the image edge; order matches the "Edge Mode" popup
    enum class edge : std::uint8_t
    {
        transparent,
        reflect
    };

    using radii = std::array<int, 3>;

    // split of a total reach (pixels) over three box passes
    [[nodiscard]] radii split(int total);

    // pixels a blur of this amount reaches on either side
    [[nodiscard]] int reach(double amount);

    // the variance of a blur of this amount, in square pixels
    [[nodiscard]] double variance(double amount);

    // dst += weight * src blurred along one direction, (1, 0), (0, 1), (1, 1) or (1, -1), by three boxes reaching
    // `total` pixels together, zero outside; both 1-channel with the same bounds
    void streak(const image& src, const image& dst, int dx, int dy, int total, float weight);

    // in-place gaussian blur: amount * 4/3 split over three box passes
    void gaussian(const image& img, double amount_x, double amount_y, edge mode = edge::transparent);

    // the same from src into dst, over dst's bounds, which src has to cover; the first `channels` channels only, and
    // the two may be the same image or start at different channels of one
    void gaussian(const image& src, const image& dst, double amount_x, double amount_y, edge mode, int channels);

    // gaussian() in place on an image shrunk along these axes, the amounts still being pixels of the whole one.
    // `averaged`: its cells are means of pixels, which has blurred it a little already; else values that were computed
    // per cell
    void gaussian_on_cells(const image& cells, double amount_x, double amount_y, const resize::axis& x,
                           const resize::axis& y, bool averaged, edge mode);
} // namespace functional_fx_suite::core::blur
