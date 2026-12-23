#pragma once

#include "core/cpu.hpp"
#include <array>
#include <cstdint>
#include <cstring>
#include <utility>

// fixed-size vectors that compile to whatever the enclosing function targets: one register, two halves or, on compilers
// without vector types, plain loops. Only for use inside inlined helpers; never pass the 8-wide ones across a call.
#if defined(__GNUC__) || defined(__clang__)
#define FFX_VECTOR_TYPES 1
#pragma GCC diagnostic ignored "-Wpsabi" // about passing them across calls
#else
#define FFX_VECTOR_TYPES 0
#endif

namespace functional_fx_suite::core::simd
{
#if FFX_VECTOR_TYPES
    template <class T, int N> struct vec_type
    {
        using type [[gnu::vector_size(N * sizeof(T))]] = T;
    };
    template <class T, int N> using vec = typename vec_type<T, N>::type;
#else
    template <class T, int N> struct vec
    {
        T v[N];

        T operator[](int i) const
        {
            return v[i];
        }
        T& operator[](int i)
        {
            return v[i];
        }
        template <class F> static vec map(const vec& a, const vec& b, F&& f)
        {
            vec r;
            for (int i = 0; i < N; ++i)
            {
                r.v[i] = f(a.v[i], b.v[i]);
            }
            return r;
        }
        static vec all(T k)
        {
            vec r;
            for (int i = 0; i < N; ++i)
            {
                r.v[i] = k;
            }
            return r;
        }
        friend vec operator+(const vec& a, const vec& b)
        {
            return map(a, b, [](T x, T y) { return x + y; });
        }
        friend vec operator-(const vec& a, const vec& b)
        {
            return map(a, b, [](T x, T y) { return x - y; });
        }
        friend vec operator*(const vec& a, const vec& b)
        {
            return map(a, b, [](T x, T y) { return x * y; });
        }
        friend vec operator/(const vec& a, const vec& b)
        {
            return map(a, b, [](T x, T y) { return x / y; });
        }
        friend vec operator-(T k, const vec& a)
        {
            return all(k) - a;
        }
        friend vec operator*(T k, const vec& a)
        {
            return all(k) * a;
        }
        friend vec operator+(const vec& a, T k)
        {
            return a + all(k);
        }
        friend vec operator+(T k, const vec& a)
        {
            return all(k) + a;
        }
        friend vec operator-(const vec& a, T k)
        {
            return a - all(k);
        }
        friend vec operator*(const vec& a, T k)
        {
            return a * all(k);
        }
        vec& operator+=(const vec& o)
        {
            return *this = *this + o;
        }
        vec& operator+=(T k)
        {
            return *this = *this + k;
        }
    };
#endif

    using f4 = vec<float, 4>;
    using f8 = vec<float, 8>;
    using i8 = vec<std::int32_t, 8>;

    // N vectors, or structs of them. Never put the 8-wide ones in std::array or another standard type: Microsoft's
    // headers pack their members to 8 bytes, but the compiler still reads and writes the vectors as aligned to 32.
    template <class T, int N> struct array
    {
        T v[N];

        FFX_INLINE T& operator[](int i)
        {
            return v[i];
        }
        FFX_INLINE const T& operator[](int i) const
        {
            return v[i];
        }
    };
    static_assert(alignof(array<f8, 2>) == alignof(f8));

    FFX_INLINE f4 load4(const float* p)
    {
        f4 v;
        std::memcpy(&v, p, sizeof(v));
        return v;
    }
    FFX_INLINE void store4(float* p, const f4& v)
    {
        std::memcpy(p, &v, sizeof(v));
    }
    FFX_INLINE f8 load8(const float* p)
    {
        f8 v;
        std::memcpy(&v, p, sizeof(v));
        return v;
    }
    FFX_INLINE void store8(float* p, const f8& v)
    {
        std::memcpy(p, &v, sizeof(v));
    }
    FFX_INLINE void store8(std::int32_t* p, const i8& v)
    {
        std::memcpy(p, &v, sizeof(v));
    }
    FFX_INLINE f8 splat8(float k)
    {
        return f8{} + k;
    }

    FFX_INLINE f4 low(const f8& v)
    {
        f4 r;
        std::memcpy(&r, &v, sizeof(r));
        return r;
    }
    FFX_INLINE f4 high(const f8& v)
    {
        f4 r;
        std::memcpy(&r, reinterpret_cast<const char*>(&v) + sizeof(r), sizeof(r));
        return r;
    }

    template <class V> FFX_INLINE V min(const V& a, const V& b)
    {
#if FFX_VECTOR_TYPES
        return a < b ? a : b;
#else
        return V::map(a, b, [](auto x, auto y) { return x < y ? x : y; });
#endif
    }
    template <class V> FFX_INLINE V max(const V& a, const V& b)
    {
#if FFX_VECTOR_TYPES
        return a > b ? a : b;
#else
        return V::map(a, b, [](auto x, auto y) { return x > y ? x : y; });
#endif
    }
    // the first three from `rgb`, the last from `alpha`
    FFX_INLINE f4 with_alpha(const f4& rgb, const f4& alpha)
    {
#if FFX_VECTOR_TYPES
        return __builtin_shufflevector(rgb, alpha, 0, 1, 2, 7);
#else
        return f4{rgb[0], rgb[1], rgb[2], alpha[3]};
#endif
    }

    // turns 8 rows of 8 into 8 columns
    FFX_INLINE void transpose8(array<f8, 8>& r)
    {
#if FFX_VECTOR_TYPES
        const f8 a0 = __builtin_shufflevector(r[0], r[1], 0, 8, 1, 9, 4, 12, 5, 13);
        const f8 a1 = __builtin_shufflevector(r[0], r[1], 2, 10, 3, 11, 6, 14, 7, 15);
        const f8 a2 = __builtin_shufflevector(r[2], r[3], 0, 8, 1, 9, 4, 12, 5, 13);
        const f8 a3 = __builtin_shufflevector(r[2], r[3], 2, 10, 3, 11, 6, 14, 7, 15);
        const f8 a4 = __builtin_shufflevector(r[4], r[5], 0, 8, 1, 9, 4, 12, 5, 13);
        const f8 a5 = __builtin_shufflevector(r[4], r[5], 2, 10, 3, 11, 6, 14, 7, 15);
        const f8 a6 = __builtin_shufflevector(r[6], r[7], 0, 8, 1, 9, 4, 12, 5, 13);
        const f8 a7 = __builtin_shufflevector(r[6], r[7], 2, 10, 3, 11, 6, 14, 7, 15);
        const f8 b0 = __builtin_shufflevector(a0, a2, 0, 1, 8, 9, 4, 5, 12, 13);
        const f8 b1 = __builtin_shufflevector(a0, a2, 2, 3, 10, 11, 6, 7, 14, 15);
        const f8 b2 = __builtin_shufflevector(a1, a3, 0, 1, 8, 9, 4, 5, 12, 13);
        const f8 b3 = __builtin_shufflevector(a1, a3, 2, 3, 10, 11, 6, 7, 14, 15);
        const f8 b4 = __builtin_shufflevector(a4, a6, 0, 1, 8, 9, 4, 5, 12, 13);
        const f8 b5 = __builtin_shufflevector(a4, a6, 2, 3, 10, 11, 6, 7, 14, 15);
        const f8 b6 = __builtin_shufflevector(a5, a7, 0, 1, 8, 9, 4, 5, 12, 13);
        const f8 b7 = __builtin_shufflevector(a5, a7, 2, 3, 10, 11, 6, 7, 14, 15);
        r[0] = __builtin_shufflevector(b0, b4, 0, 1, 2, 3, 8, 9, 10, 11);
        r[1] = __builtin_shufflevector(b1, b5, 0, 1, 2, 3, 8, 9, 10, 11);
        r[2] = __builtin_shufflevector(b2, b6, 0, 1, 2, 3, 8, 9, 10, 11);
        r[3] = __builtin_shufflevector(b3, b7, 0, 1, 2, 3, 8, 9, 10, 11);
        r[4] = __builtin_shufflevector(b0, b4, 4, 5, 6, 7, 12, 13, 14, 15);
        r[5] = __builtin_shufflevector(b1, b5, 4, 5, 6, 7, 12, 13, 14, 15);
        r[6] = __builtin_shufflevector(b2, b6, 4, 5, 6, 7, 12, 13, 14, 15);
        r[7] = __builtin_shufflevector(b3, b7, 4, 5, 6, 7, 12, 13, 14, 15);
#else
        for (int i = 0; i < 8; ++i)
        {
            for (int j = 0; j < i; ++j)
            {
                std::swap(r[i][j], r[j][i]);
            }
        }
#endif
    }

    // towards zero
    FFX_INLINE i8 to_int(const f8& v)
    {
#if FFX_VECTOR_TYPES
        return __builtin_convertvector(v, i8);
#else
        i8 r;
        for (int i = 0; i < 8; ++i)
        {
            r[i] = static_cast<std::int32_t>(v[i]);
        }
        return r;
#endif
    }
    FFX_INLINE f8 to_float(const i8& v)
    {
#if FFX_VECTOR_TYPES
        return __builtin_convertvector(v, f8);
#else
        f8 r;
        for (int i = 0; i < 8; ++i)
        {
            r[i] = static_cast<float>(v[i]);
        }
        return r;
#endif
    }
} // namespace functional_fx_suite::core::simd
