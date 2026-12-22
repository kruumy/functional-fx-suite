#pragma once

#include "core/image.hpp"
#include "core/memory.hpp"
#include "core/simd.hpp"
#include <complex>
#include <cstdint>
#include <span>
#include <vector>

namespace functional_fx_suite::core::fft
{
    using complex = std::complex<float>;

    // smallest length >= n with no prime factor above 5
    [[nodiscard]] int good_size(int n);

    // the same element of 8 separate signals
    struct lanes
    {
        simd::f8 re;
        simd::f8 im;
    };

    // mixed-radix (2, 3, 4, 5) transform of one length; forward is exp(-i...), inverse is unscaled
    class plan
    {
      public:
        explicit plan(int n);

        [[nodiscard]] int size() const
        {
            return n_;
        }
        // in / out are size() long and must not overlap
        void run(std::span<const complex> in, std::span<complex> out, bool inverse) const;
        // 8 signals at once, using both blocks of size() elements; returns the one that holds the result
        template <bool INVERSE> FFX_INLINE lanes* run(lanes* data, lanes* work) const;

      private:
        std::vector<int> radices_;
        // for each pass of radix p over sub-transforms of p * m elements: the p - 1 twiddles of each of the m
        // butterflies
        std::vector<complex> twiddles_;
        int n_;
    };

    // what the convolution sees past the image edge; order matches the "Edge Mode" popup
    enum class edge : std::uint8_t
    {
        transparent,
        repeat,
        reflect
    };

    // convolves an image with any number of 1-channel kernels of odd size, each centred on its middle pixel
    class convolver
    {
      public:
        // for kernels reaching at most this far from their middle pixel
        convolver(const image& img, int reach_x, int reach_y, edge mode);

        // rows [y_begin, y_end) of the image under the kernel into `out`, which has the image's bounds and channels
        void run(const image& kernel, const image& out, int y_begin, int y_end) const;

      private:
        void load(const image& img, edge mode);

        rect bounds_;
        int channels_;
        int reach_x_;
        int reach_y_;
        plan rows_;
        plan cols_;
        int row_blocks_; // of 8 rows
        int col_blocks_; // of 8 frequencies and the 8 opposite ones
        memory::scratch<lanes> spectrum_;
    };

    // convolves every channel of img in place
    void convolve(const image& img, const image& kernel, edge mode);
} // namespace functional_fx_suite::core::fft
