#pragma once

#include "core/cpu.hpp"
#include <cstring>

// fixed-size float vectors that compile to whatever the enclosing function targets: one register, two halves or, on
// compilers without vector types, plain loops. Only for use inside inlined helpers; never pass them across a call.
#if defined(__GNUC__) || defined(__clang__)
#define FFX_VECTOR_TYPES 1
#pragma GCC diagnostic ignored "-Wpsabi" // about passing them across calls
#else
#define FFX_VECTOR_TYPES 0
#endif

namespace functional_fx_suite::core::simd
{
#if FFX_VECTOR_TYPES
    template <int N> struct vec_type
    {
        using type [[gnu::vector_size(N * sizeof(float))]] = float;
    };
    template <int N> using vec = typename vec_type<N>::type;
#else
    template <int N> struct vec
    {
        float v[N];

        float operator[](int i) const
        {
            return v[i];
        }
        float& operator[](int i)
        {
            return v[i];
        }
        vec& operator+=(const vec& o)
        {
            return *this = *this + o;
        }
        vec& operator-=(const vec& o)
        {
            return *this = *this - o;
        }
        vec& operator*=(const vec& o)
        {
            return *this = *this * o;
        }
        friend vec operator+(vec a, const vec& b)
        {
            for (int i = 0; i < N; ++i)
            {
                a.v[i] += b.v[i];
            }
            return a;
        }
        friend vec operator-(vec a, const vec& b)
        {
            for (int i = 0; i < N; ++i)
            {
                a.v[i] -= b.v[i];
            }
            return a;
        }
        friend vec operator*(vec a, const vec& b)
        {
            for (int i = 0; i < N; ++i)
            {
                a.v[i] *= b.v[i];
            }
            return a;
        }
        friend vec operator*(vec a, float k)
        {
            for (int i = 0; i < N; ++i)
            {
                a.v[i] *= k;
            }
            return a;
        }
        friend vec operator*(float k, const vec& a)
        {
            return a * k;
        }
    };
#endif

    using f4 = vec<4>;
    using f8 = vec<8>;

    template <int N> FFX_INLINE vec<N> load(const float* p)
    {
        vec<N> v;
        std::memcpy(&v, p, sizeof(v));
        return v;
    }

    template <int N> FFX_INLINE void store(float* p, const vec<N>& v)
    {
        std::memcpy(p, &v, sizeof(v));
    }

    template <int N> FFX_INLINE vec<N> splat(float k)
    {
        vec<N> v;
        for (int i = 0; i < N; ++i)
        {
            v[i] = k;
        }
        return v;
    }

    FFX_INLINE f4 load4(const float* p)
    {
        return load<4>(p);
    }
    FFX_INLINE void store4(float* p, const f4& v)
    {
        store<4>(p, v);
    }
    FFX_INLINE f8 load8(const float* p)
    {
        return load<8>(p);
    }
    FFX_INLINE void store8(float* p, const f8& v)
    {
        store<8>(p, v);
    }
} // namespace functional_fx_suite::core::simd
