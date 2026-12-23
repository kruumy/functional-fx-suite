#pragma once

#include <cstddef>

// storage of the image buffers
namespace functional_fx_suite::core::memory
{
    // while a render holds one, freed blocks are kept and handed out again: a frame's passes each need buffers of the
    // same few sizes, and getting fresh pages from the system costs more than many of those passes. Everything kept is
    // returned to the system when the last one ends, so an idle plugin holds no memory.
    class reuse
    {
      public:
        reuse();
        reuse(const reuse&) = delete;
        reuse& operator=(const reuse&) = delete;
        ~reuse();
    };

    struct block
    {
        void* data = nullptr;
        std::size_t bytes = 0; // at least what was asked for
    };

    // uninitialized, aligned to cache lines at least; throws std::bad_alloc
    [[nodiscard]] block acquire(std::size_t bytes);
    void release(const block& b) noexcept;

    // uninitialized working storage of a pass
    template <class T> class scratch
    {
      public:
        explicit scratch(std::size_t count) : block_(acquire(count * sizeof(T)))
        {
        }
        scratch(const scratch&) = delete;
        scratch& operator=(const scratch&) = delete;
        ~scratch()
        {
            release(block_);
        }
        [[nodiscard]] T* data() const
        {
            return static_cast<T*>(block_.data);
        }
        [[nodiscard]] T& operator[](std::size_t i) const
        {
            return data()[i];
        }

      private:
        block block_;
    };
} // namespace functional_fx_suite::core::memory
