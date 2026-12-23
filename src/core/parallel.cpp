#include "core/parallel.hpp"
#include <atomic>
#include <exception>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <dispatch/dispatch.h>
#else
#include <condition_variable>
#include <deque>
#include <vector>
#endif

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

// Every plugin is a library of its own, so a pool per plugin would leave a host with hundreds of idle threads, and
// joining threads while a library unloads is unsafe on Windows. Windows and macOS have a pool per process, used here;
// Linux has none, so it gets one per plugin, started by the first render.
namespace functional_fx_suite::core::parallel
{
    // flushes denormals to zero while it lives: the tails of blurs and falloffs are full of them and each one costs
    // over a hundred cycles
    class flush_denormals
    {
      public:
#if defined(__x86_64__) || defined(_M_X64)
        flush_denormals() : saved_(_mm_getcsr())
        {
            constexpr unsigned FLUSH_AND_ZERO = 0x8040;
            _mm_setcsr(saved_ | FLUSH_AND_ZERO);
        }
        ~flush_denormals()
        {
            _mm_setcsr(saved_);
        }
#else
        flush_denormals() = default;
        ~flush_denormals() = default;
#endif
        flush_denormals(const flush_denormals&) = delete;
        flush_denormals& operator=(const flush_denormals&) = delete;

#if defined(__x86_64__) || defined(_M_X64)
      private:
        unsigned saved_;
#endif
    };

    // one run() call; threads take the next index until none are left
    struct job
    {
        int count;
        void (*fn)(void*, int);
        void* context;
        std::atomic<int> next{0};
        std::mutex error_lock{};
        std::exception_ptr error{};

        void work_one(int i)
        {
            try
            {
                fn(context, i);
            }
            catch (...)
            {
                const std::lock_guard lock(error_lock);
                if (!error)
                {
                    error = std::current_exception();
                }
                // the remaining chunks are pointless
                next.store(count, std::memory_order_relaxed);
            }
        }
        void work()
        {
            [[maybe_unused]] const flush_denormals guard;
            for (int i = next.fetch_add(1, std::memory_order_relaxed); i < count;
                 i = next.fetch_add(1, std::memory_order_relaxed))
            {
                work_one(i);
            }
        }
    };

    int threads()
    {
        static const int count = static_cast<int>(std::max(1U, std::thread::hardware_concurrency()));
        return count;
    }

#if defined(_WIN32)
    static void work_on_pool(job& j, int helpers)
    {
        PTP_WORK work = CreateThreadpoolWork(
            [](PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) { static_cast<job*>(context)->work(); }, &j, nullptr);
        for (int i = 0; work != nullptr && i < helpers; ++i)
        {
            SubmitThreadpoolWork(work);
        }
        j.work();
        if (work != nullptr)
        {
            // helpers that haven't started have nothing left to do, so they are cancelled, not waited for
            WaitForThreadpoolWorkCallbacks(work, TRUE);
            CloseThreadpoolWork(work);
        }
    }

    void shutdown()
    {
    }
#elif defined(__APPLE__)
    static void work_on_pool(job& j, int)
    {
        dispatch_apply_f(static_cast<std::size_t>(j.count), DISPATCH_APPLY_AUTO, &j, [](void* context, std::size_t) {
            auto& own = *static_cast<job*>(context);
            const int i = own.next.fetch_add(1, std::memory_order_relaxed);
            if (i < own.count)
            {
                [[maybe_unused]] const flush_denormals guard;
                own.work_one(i);
            }
        });
    }

    void shutdown()
    {
    }
#else
    class pool
    {
      public:
        pool() = default;
        pool(const pool&) = delete;
        pool& operator=(const pool&) = delete;
        // runs when the plugin is unloaded, for hosts that skip the unload action
        ~pool()
        {
            stop();
        }

        void work(job& j, int helpers)
        {
            entry e{&j};
            {
                const std::lock_guard lock(lock_);
                while (static_cast<int>(workers_.size()) < threads() - 1)
                {
                    workers_.emplace_back([this] { serve(); });
                }
                queue_.push_back(&e);
            }
            for (int i = 0; i < helpers; ++i)
            {
                wake_.notify_one();
            }
            j.work();
            std::unique_lock lock(lock_);
            std::erase(queue_, &e);
            // only the threads that joined in are waited for, so a busy pool can't hold this render up
            e.done.wait(lock, [&] { return e.active == 0; });
        }

        void stop()
        {
            std::vector<std::thread> workers;
            {
                const std::lock_guard lock(lock_);
                stopping_ = true;
                workers.swap(workers_);
            }
            wake_.notify_all();
            for (std::thread& t : workers)
            {
                t.join();
            }
            const std::lock_guard lock(lock_);
            stopping_ = false;
        }

      private:
        struct entry
        {
            job* work;
            int active = 0;
            std::condition_variable done{};
        };

        void serve()
        {
            std::unique_lock lock(lock_);
            for (;;)
            {
                wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (stopping_)
                {
                    return;
                }
                entry& e = *queue_.front();
                if (e.work->next.load(std::memory_order_relaxed) >= e.work->count)
                {
                    // all handed out; its owner is about to finish
                    queue_.pop_front();
                    continue;
                }
                ++e.active;
                lock.unlock();
                e.work->work();
                lock.lock();
                if (--e.active == 0)
                {
                    e.done.notify_one();
                }
            }
        }

        std::mutex lock_;
        std::condition_variable wake_;
        std::deque<entry*> queue_;
        std::vector<std::thread> workers_;
        bool stopping_ = false;
    };

    static pool& shared_pool()
    {
        static pool p;
        return p;
    }

    static void work_on_pool(job& j, int helpers)
    {
        shared_pool().work(j, helpers);
    }

    void shutdown()
    {
        shared_pool().stop();
    }
#endif

    void run(int count, void (*fn)(void*, int), void* context)
    {
        if (count <= 0)
        {
            return;
        }
        job j{count, fn, context};
        const int helpers = std::min(count, threads()) - 1;
        if (helpers <= 0)
        {
            j.work();
        }
        else
        {
            work_on_pool(j, helpers);
        }
        if (j.error)
        {
            std::rethrow_exception(j.error);
        }
    }
} // namespace functional_fx_suite::core::parallel
