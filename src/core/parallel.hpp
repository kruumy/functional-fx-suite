#pragma once

#include "core/cpu.hpp"
#include "core/rect.hpp"
#include <algorithm>
#include <concepts>
#include <type_traits>

namespace functional_fx_suite::core::parallel
{
    // threads a pass is spread over, the calling one included
    [[nodiscard]] int threads();

    // runs fn(context, i) once for each i in [0, count) on this thread and the pool, and returns when all are done,
    // rethrowing the first exception. Re-entrant: renders on several host threads share the pool, and a call from
    // inside fn works too.
    void run(int count, void (*fn)(void* context, int i), void* context);

    // joins the pool's threads, which would otherwise run on into an unloaded plugin; the next run() starts new ones
    void shutdown();

    // runs fn(begin, end) over [first, last) split into chunks across hardware threads, with AVX2 where supported
    template <std::invocable<int, int> Fn> void for_range(int first, int last, Fn&& fn)
    {
        const int count = last - first;
        if (count <= 0)
        {
            return;
        }
        struct job
        {
            std::remove_reference_t<Fn>* fn;
            int first;
            int count;
            int chunks;

            [[nodiscard]] int begin(int c) const
            {
                return first + static_cast<int>(static_cast<long long>(count) * c / chunks);
            }
        };
        // more chunks than threads keeps uneven rows (rays near the centre) balanced
        constexpr int CHUNKS_PER_THREAD = 4;
        const int n = threads();
        job j{&fn, first, count, n == 1 ? 1 : std::min(count, n * CHUNKS_PER_THREAD)};
        run(
            j.chunks,
            [](void* context, int c) {
                const job& own = *static_cast<const job*>(context);
                cpu::wide(*own.fn, own.begin(c), own.begin(c + 1));
            },
            &j);
    }

    // runs fn(x, y) over every pixel of `area`, rows in parallel
    template <std::invocable<int, int> Fn> void for_pixels(const rect& area, Fn&& fn)
    {
        for_range(area.y0, area.y1, [&](int y_begin, int y_end) {
            for (int y = y_begin; y < y_end; ++y)
            {
                for (int x = area.x0; x < area.x1; ++x)
                {
                    FFX_INLINED fn(x, y);
                }
            }
        });
    }
} // namespace functional_fx_suite::core::parallel
