#pragma once

#include "core/image.hpp"
#include <array>
#include <vector>

// smooth images on fewer, wider pixels and back
namespace functional_fx_suite::core::resize
{
    // one side of an image cut into `cells` equal parts, so both have the same edges
    class axis
    {
      public:
        // at least four cells, or as many as pixels, which resizes nothing; `mirrored`: what stretch() sees past the
        // edges, else it carries on as inside
        axis(int pixels, int cells, bool mirrored);

        [[nodiscard]] bool resizes() const
        {
            return cells_ < pixels_;
        }
        [[nodiscard]] int pixels() const
        {
            return pixels_;
        }
        [[nodiscard]] int cells() const
        {
            return cells_;
        }
        // pixels per cell
        [[nodiscard]] double size() const
        {
            return static_cast<double>(pixels_) / cells_;
        }
        // the variance of averaging pixels into a cell, in square pixels
        [[nodiscard]] double spread() const
        {
            return spread_;
        }

        // the pixels that a cell averages: the first one and `stride` weights, zero past the image
        [[nodiscard]] int first(int cell) const
        {
            return first_[static_cast<std::size_t>(cell)];
        }
        [[nodiscard]] const float* weights(int cell) const
        {
            return weights_.data() + (static_cast<std::ptrdiff_t>(cell) * stride_);
        }
        [[nodiscard]] int stride() const
        {
            return stride_;
        }
        // the four cells that a pixel is mixed from: the first one and their shares
        [[nodiscard]] int from(int pixel) const
        {
            return from_[static_cast<std::size_t>(pixel)];
        }
        [[nodiscard]] const std::array<float, 4>& shares(int pixel) const
        {
            return shares_[static_cast<std::size_t>(pixel)];
        }

      private:
        int pixels_;
        int cells_;
        int stride_ = 1;
        double spread_ = 0;
        std::vector<int> first_;
        std::vector<float> weights_;
        std::vector<int> from_;
        std::vector<std::array<float, 4>> shares_;
    };

    // dst = the pixels of `area` of src averaged into cells; dst's first channels where src has more
    void shrink(const image& src, const rect& area, const image& dst, const axis& x, const axis& y);

    // dst's first channels = a smooth curve through the cells of src, which has just these `channels`, or four for
    // three of an RGBA dst
    void stretch(const image& src, const image& dst, const axis& x, const axis& y, int channels);
} // namespace functional_fx_suite::core::resize
