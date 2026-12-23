#pragma once

#include "core/image.hpp"
#include "core/memory.hpp"
#include "core/parallel.hpp"
#include <algorithm>
#include <utility>

namespace functional_fx_suite::core
{
    // storage backing an image view, zero-initialized unless made by uninitialized()
    class buffer
    {
      public:
        buffer() = default;
        buffer(rect r, int channels)
        {
            reset(r, channels);
        }
        buffer(const buffer&) = delete;
        buffer& operator=(const buffer&) = delete;
        buffer(buffer&& o) noexcept
            : store_(std::exchange(o.store_, memory::block{})), view_(std::exchange(o.view_, image{}))
        {
        }
        buffer& operator=(buffer&& o) noexcept
        {
            std::swap(store_, o.store_);
            std::swap(view_, o.view_);
            return *this;
        }
        ~buffer()
        {
            memory::release(store_);
        }

        void reset(rect r, int channels)
        {
            allocate(r, channels);
            parallel::for_range(0, r.height(), [&](int begin, int end) {
                std::fill(view_.data + begin * view_.stride, view_.data + end * view_.stride, 0.0f);
            });
        }
        // for callers that write every value before reading any: clearing first costs as much as a light pass
        [[nodiscard]] static buffer uninitialized(rect r, int channels)
        {
            buffer out;
            out.allocate(r, channels);
            return out;
        }
        // a copy of `src`'s pixels with its bounds and channels
        [[nodiscard]] static buffer copy_of(const image& src)
        {
            buffer out = uninitialized(src.bounds, src.channels);
            const auto row = static_cast<std::size_t>(src.bounds.width()) * src.channels;
            parallel::for_range(src.bounds.y0, src.bounds.y1, [&](int y_begin, int y_end) {
                for (int y = y_begin; y < y_end; ++y)
                {
                    std::copy_n(src.at(src.bounds.x0, y), row, out.view_.at(src.bounds.x0, y));
                }
            });
            return out;
        }

        [[nodiscard]] const image& view() const
        {
            return view_;
        }
        // the view, or null when nothing is stored (an unconnected optional input)
        [[nodiscard]] const image* view_if_set() const
        {
            return view_.data != nullptr ? &view_ : nullptr;
        }

      private:
        void allocate(rect r, int channels)
        {
            const auto row_floats = static_cast<std::ptrdiff_t>(r.width()) * channels;
            const std::size_t bytes = static_cast<std::size_t>(row_floats) * r.height() * sizeof(float);
            memory::release(std::exchange(store_, memory::block{}));
            view_ = image{};
            store_ = memory::acquire(bytes);
            view_ = image{static_cast<float*>(store_.data), r, row_floats, channels};
        }

        memory::block store_;
        image view_;
    };
} // namespace functional_fx_suite::core
