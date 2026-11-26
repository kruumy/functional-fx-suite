#pragma once

#include "core/buffer.hpp"
#include "core/image.hpp"

namespace functional_fx_suite::core::flow
{
    // flow in pixels (y down) over now's bounds, with before(p - flow) matching now(p); empty without both
    [[nodiscard]] buffer measure(const image& now, const image& before, double finest_blur_px);
} // namespace functional_fx_suite::core::flow
