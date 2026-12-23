#pragma once

#include <utility>

// FFX_INLINE: for small helpers of hot loops. Inlined into a wide() call they are compiled for its instruction set; as
// a separate function they would run with the baseline one.
#if defined(__GNUC__) || defined(__clang__)
#define FFX_INLINE [[gnu::always_inline]] inline
#else
#define FFX_INLINE inline
#endif

// FFX_INLINE_LAMBDA goes after the parameters of a lambda that hot loops call: [&](int x) FFX_INLINE_LAMBDA { ... }
#if defined(__GNUC__) || defined(__clang__)
#define FFX_INLINE_LAMBDA __attribute__((always_inline))
#else
#define FFX_INLINE_LAMBDA
#endif

// FFX_INLINED fn(x); inlines that one call, for the loop bodies that templates here are handed. gnu::flatten below does
// so by itself on GCC, however deep the calls go, but on Clang only for the outermost.
#if defined(__clang__) && defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::always_inline)
#define FFX_INLINED [[clang::always_inline]]
#endif
#endif
#ifndef FFX_INLINED
#define FFX_INLINED
#endif

#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) || defined(__clang__))
#define FFX_HAS_WIDE 1
#else
#define FFX_HAS_WIDE 0
#endif

namespace functional_fx_suite::core::cpu
{
#if FFX_HAS_WIDE
    // whether the processor and the OS support AVX2, FMA and F16C
    [[nodiscard]] bool has_avx2();

    template <class Fn, class... Args>
    [[gnu::target("avx2,fma,f16c"), gnu::flatten]] void call_avx2(Fn& fn, Args... args)
    {
        FFX_INLINED fn(args...);
    }
#endif

    // fn(args...), compiled a second time with everything inlined into it for AVX2 and run that way where supported, so
    // the binaries keep working on any x86-64. arm64 builds always have NEON and compile fn once.
    template <class Fn, class... Args> void wide(Fn&& fn, Args... args)
    {
#if FFX_HAS_WIDE
        if (has_avx2())
        {
            call_avx2(fn, args...);
            return;
        }
#endif
        fn(args...);
    }
} // namespace functional_fx_suite::core::cpu
