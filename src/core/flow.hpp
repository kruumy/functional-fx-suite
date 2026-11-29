#pragma once

#include "core/buffer.hpp"
#include "core/image.hpp"
#include "core/render_args.hpp"

namespace functional_fx_suite::core::flow
{
    // flow in pixels (y down) over now's bounds, with before(p - flow) matching now(p); empty without both
    [[nodiscard]] buffer measure(const image& now, const image& before, double finest_blur_px);

    // measure() of the source against the frame `delay` frames back, Smoothness a blur width; empty at delay 0
    [[nodiscard]] buffer measure_since(const render_args& args, int delay, double smoothness);
} // namespace functional_fx_suite::core::flow
