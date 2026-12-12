#pragma once

#include <bit>
#include <cstdint>

namespace functional_fx_suite::core
{
    // std::isfinite that fast-math builds keep: /fp:fast and -ffast-math let the compiler assume no NaN or infinity
    // exists, so std::isfinite folds to true and even a plain bit test on the value can fold away. Reading the bits
    // back through a volatile hides the value's origin, so the exponent test always runs.
    [[nodiscard]] inline bool finite(double v)
    {
        const volatile std::uint64_t bits = std::bit_cast<std::uint64_t>(v);
        constexpr std::uint64_t EXPONENT = 0x7ff0000000000000ULL;
        return (bits & EXPONENT) != EXPONENT;
    }

    [[nodiscard]] inline bool finite(float v)
    {
        const volatile std::uint32_t bits = std::bit_cast<std::uint32_t>(v);
        constexpr std::uint32_t EXPONENT = 0x7f800000U;
        return (bits & EXPONENT) != EXPONENT;
    }
} // namespace functional_fx_suite::core
