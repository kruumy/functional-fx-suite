#pragma once

#include "core/cpu.hpp"
#include <cstdint>
#include <cstring>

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
        friend vec operator+(const vec& a, T k)
        {
            return a + all(k);
        }
        friend vec operator*(const vec& a, T k)
        {
            return a * all(k);
        }
        vec& operator+=(const vec& o)
        {
            return *this = *this + o;
        }
    };
#endif

    using f4 = vec<float, 4>;
    using f8 = vec<float, 8>;
    using i8 = vec<std::int32_t, 8>;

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
