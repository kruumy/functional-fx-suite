#include "core/memory.hpp"
#include <algorithm>
#include <mutex>
#include <new>
#include <vector>

#ifdef __linux__
#include <sys/mman.h>
#endif

namespace functional_fx_suite::core::memory
{
    static constexpr std::size_t LINE = 64;
    // blocks from here on are worth keeping
    static constexpr std::size_t LARGE = std::size_t{1} << 21;
    static constexpr std::size_t MAX_KEPT_BYTES = std::size_t{1} << 31;

    struct cache
    {
        std::mutex lock;
        int users = 0;
        std::size_t kept_bytes = 0;
        std::vector<block> kept;
    };

    static cache& shared_cache()
    {
        static cache c;
        return c;
    }

    static std::align_val_t alignment(std::size_t bytes)
    {
#ifdef __linux__
        // lets the system back them with huge pages
        return std::align_val_t{bytes >= LARGE ? LARGE : LINE};
#else
        static_cast<void>(bytes);
        return std::align_val_t{LINE};
#endif
    }

    static void free_block(const block& b) noexcept
    {
        ::operator delete(b.data, alignment(b.bytes));
    }

    // returns every kept block to the system
    static bool drop_kept()
    {
        cache& c = shared_cache();
        std::vector<block> drop;
        {
            const std::lock_guard lock(c.lock);
            drop.swap(c.kept);
            c.kept_bytes = 0;
        }
        std::ranges::for_each(drop, free_block);
        return !drop.empty();
    }

    static void* allocate(std::size_t bytes)
    {
        void* p = ::operator new(bytes, alignment(bytes), std::nothrow);
        // the kept blocks may be what is missing
        return p != nullptr || !drop_kept() ? p : ::operator new(bytes, alignment(bytes), std::nothrow);
    }

    reuse::reuse()
    {
        cache& c = shared_cache();
        const std::lock_guard lock(c.lock);
        ++c.users;
    }

    reuse::~reuse()
    {
        cache& c = shared_cache();
        std::vector<block> drop;
        {
            const std::lock_guard lock(c.lock);
            if (--c.users == 0)
            {
                drop.swap(c.kept);
                c.kept_bytes = 0;
            }
        }
        std::ranges::for_each(drop, free_block);
    }

    block acquire(std::size_t bytes)
    {
        bytes = std::max(bytes, LINE);
        if (bytes >= LARGE)
        {
            bytes = (bytes + LARGE - 1) / LARGE * LARGE;
            cache& c = shared_cache();
            const std::lock_guard lock(c.lock);
            // the most recently freed one that fits without wasting much; its pages are the likeliest to be cached
            const auto it = std::find_if(c.kept.rbegin(), c.kept.rend(), [bytes](const block& b) {
                return b.bytes >= bytes && b.bytes <= bytes + (bytes / 2);
            });
            if (it != c.kept.rend())
            {
                const block b = *it;
                c.kept.erase(std::next(it).base());
                c.kept_bytes -= b.bytes;
                return b;
            }
        }
        const block b{allocate(bytes), bytes};
        if (b.data == nullptr)
        {
            throw std::bad_alloc();
        }
#ifdef __linux__
        if (bytes >= LARGE)
        {
            // best effort: 2 MB pages instead of 512 faults each
            static_cast<void>(madvise(b.data, b.bytes, MADV_HUGEPAGE));
        }
#endif
        return b;
    }

    void release(const block& b) noexcept
    {
        if (b.data == nullptr)
        {
            return;
        }
        if (b.bytes >= LARGE)
        {
            cache& c = shared_cache();
            const std::lock_guard lock(c.lock);
            if (c.users > 0 && c.kept_bytes + b.bytes <= MAX_KEPT_BYTES)
            {
                try
                {
                    c.kept.push_back(b);
                    c.kept_bytes += b.bytes;
                    return;
                }
                catch (const std::bad_alloc&)
                {
                }
            }
        }
        free_block(b);
    }
} // namespace functional_fx_suite::core::memory
