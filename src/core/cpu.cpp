#include "core/cpu.hpp"

#if FFX_HAS_WIDE && defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
// after windows.h
#include <intrin.h>
#endif

namespace functional_fx_suite::core::cpu
{
#if FFX_HAS_WIDE
    static bool detect()
    {
#ifdef _WIN32
        // __builtin_cpu_supports needs compiler-rt, which clang-cl doesn't link; the feature test also covers the OS
        constexpr DWORD AVX2 = 40; // PF_AVX2_INSTRUCTIONS_AVAILABLE, missing from older SDKs
        int regs[4]{};
        __cpuid(regs, 1);
        constexpr int FMA = 1 << 12;
        constexpr int F16C = 1 << 29;
        return IsProcessorFeaturePresent(AVX2) != 0 && (regs[2] & FMA) != 0 && (regs[2] & F16C) != 0;
#else
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx2") != 0 && __builtin_cpu_supports("fma") != 0 &&
               __builtin_cpu_supports("f16c") != 0;
#endif
    }

    bool has_avx2()
    {
        static const bool supported = detect();
        return supported;
    }
#endif
} // namespace functional_fx_suite::core::cpu
