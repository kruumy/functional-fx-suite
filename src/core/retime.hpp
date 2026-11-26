#pragma once

#include "core/mask.hpp"
#include "core/render_args.hpp"
#include <functional>
#include <vector>

namespace functional_fx_suite::core::retime
{
    // first frame of the `length`-frame block holding `frame`, blocks counted from `start`
    [[nodiscard]] int block_start(int frame, int length, int start);

    // frame_offsets for an effect that reads one other frame: `offset`, or none when it is the current one
    [[nodiscard]] inline std::vector<int> offsets(int offset)
    {
        return offset != 0 ? std::vector<int>{offset} : std::vector<int>{};
    }

    // dst = the source `offset` frames from now, transparent where the host has none; then the auto mask dissolves it
    // back to the source
    void render(const render_args& args, int offset, mask::source mask_use, double blur_mask, bool invert_mask);

    // every frame across a span is requested from the host, so spans are capped
    inline constexpr double MAX_SPAN = 1000;

    // the frames from now, lo to hi, that pixels can read: the nearest one, or with interp the two around a shift
    struct span
    {
        double lo = 0;
        double hi = 0;
        bool interp = false;

        // the whole frames it touches
        [[nodiscard]] int first() const;
        [[nodiscard]] int last() const;
        // frame_offsets for it: first() to last() but the current frame
        [[nodiscard]] std::vector<int> offsets() const;
        // how much of frame `n` a pixel `shift` frames from now gets
        [[nodiscard]] double weight(double shift, int n) const;
    };

    // dst = each pixel the clip shift(x, y) frames from now, clamped into s; missing frames are transparent
    void render_shifts(const render_args& args, const span& s, const std::function<double(int, int)>& shift);
} // namespace functional_fx_suite::core::retime
