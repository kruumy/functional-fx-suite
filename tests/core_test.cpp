#include "core/blur.hpp"
#include "core/buffer.hpp"
#include "core/fastmath.hpp"
#include "core/fft.hpp"
#include "core/halftone.hpp"
#include "core/memory.hpp"
#include "core/noise.hpp"
#include "core/parallel.hpp"
#include "core/resize.hpp"
#include "core/rows.hpp"
#include "core/sample.hpp"
#include "hosts/pixel_rows.hpp"
#include "test_support.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include <numbers>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// the fast paths of the core against plain reference versions of the same thing
namespace functional_fx_suite::tests::core_test
{
    // repeatable values in [0, 1) that share no pattern with the code under test
    static core::buffer random_image(const core::rect& r, int channels, std::uint32_t seed)
    {
        core::buffer b(r, channels);
        float* p = b.view().data;
        for (std::ptrdiff_t i = 0; i < static_cast<std::ptrdiff_t>(r.width()) * r.height() * channels; ++i)
        {
            seed = (seed * 1664525U) + 1013904223U;
            p[i] = static_cast<float>(seed >> 8U) / static_cast<float>(1U << 24U);
        }
        return b;
    }

    static double max_diff(const core::image& a, const core::image& b)
    {
        double most = 0;
        for (int y = a.bounds.y0; y < a.bounds.y1; ++y)
        {
            for (int x = a.bounds.x0; x < a.bounds.x1; ++x)
            {
                for (int c = 0; c < a.channels; ++c)
                {
                    most = std::max(most, std::abs(static_cast<double>(a.at(x, y)[c]) - b.at(x, y)[c]));
                }
            }
        }
        return most;
    }

    static void math()
    {
        double log_off = 0;
        double exp_off = 0;
        double sin_off = 0;
        double atan_off = 0;
        for (int i = 1; i < 20000; ++i)
        {
            const float x = static_cast<float>(i) * 0.003f;
            log_off = std::max(log_off, std::abs(core::fastmath::log2(x) - std::log2(static_cast<double>(x))));
            const float e = (static_cast<float>(i) * 0.002f) - 20.0f;
            exp_off = std::max(exp_off, std::abs((core::fastmath::exp2(e) / std::exp2(static_cast<double>(e))) - 1.0));
            const double turns = (i * 0.01) - 100.0;
            const double angle = turns * 2.0 * std::numbers::pi;
            sin_off = std::max({sin_off, std::abs(core::fastmath::sin_turns(turns) - std::sin(angle)),
                                std::abs(core::fastmath::cos_turns(turns) - std::cos(angle))});
            const auto ay = static_cast<float>(std::sin(angle * 0.37));
            const auto ax = static_cast<float>(std::cos(angle * 0.37));
            const double want = std::atan2(static_cast<double>(ay), static_cast<double>(ax)) / (2.0 * std::numbers::pi);
            atan_off = std::max(atan_off, std::abs(core::fastmath::atan2_turns(ay, ax) - want));
        }
        check(log_off < 1e-5, std::format("log2 is accurate (off by {})", log_off));
        check(exp_off < 1e-5, std::format("exp2 is accurate (off by {})", exp_off));
        check(sin_off < 1e-5, std::format("sine and cosine are accurate (off by {})", sin_off));
        check(atan_off < 1e-5, std::format("atan2 is accurate (off by {})", atan_off));
        check(core::fastmath::pow(0.0f, 0.5f) == 0.0f && std::abs(core::fastmath::pow(1.0f, 3.0f) - 1.0f) < 1e-6f,
              "pow keeps 0 and 1");
        check(core::fastmath::atan2_turns(0.0f, 0.0f) == 0.0f, "atan2 of nothing is 0");
    }

    static void noise_rows()
    {
        constexpr int N = 700;
        constexpr double STEP = 0.0371;
        std::vector<float> flat(N);
        std::vector<float> deep(N);
        core::noise::row_noise rows;
        double off = 0;
        for (int row = 0; row < 40; ++row)
        {
            const double y = -1.7 + (row * 0.23);
            const double x = -9.0 - (row * 3.0);
            rows.fbm_2d(77, x, STEP, y, 3, flat.data(), N);
            rows.fbm_3d(78, x, STEP, y, 0.4, 2, 0.6, deep.data(), N);
            for (int i = 0; i < N; ++i)
            {
                const double at = x + (i * STEP);
                const auto k = static_cast<std::size_t>(i);
                off = std::max({off, std::abs(flat[k] - core::noise::fbm_2d(77, at, y, 3)),
                                std::abs(deep[k] - core::noise::fbm_3d(78, at, y, 0.4, 2, 0.6))});
            }
        }
        check(off < 1e-4, std::format("rows of noise match single samples (off by {})", off));
    }

    // three direct box passes, as the blur is defined
    static core::buffer boxes(const core::image& src, const core::blur::radii& r, bool across)
    {
        core::buffer from = core::buffer::copy_of(src);
        for (const int reach : r)
        {
            core::buffer to(src.bounds, src.channels);
            for (int y = src.bounds.y0; y < src.bounds.y1; ++y)
            {
                for (int x = src.bounds.x0; x < src.bounds.x1; ++x)
                {
                    for (int c = 0; c < src.channels; ++c)
                    {
                        double sum = 0;
                        for (int k = -reach; k <= reach; ++k)
                        {
                            const int sx = x + (across ? k : 0);
                            const int sy = y + (across ? 0 : k);
                            sum += src.bounds.contains(sx, sy) ? from.view().at(sx, sy)[c] : 0.0f;
                        }
                        to.view().at(x, y)[c] = static_cast<float>(sum / ((2 * reach) + 1));
                    }
                }
            }
            from = std::move(to);
        }
        return from;
    }

    static void blurs()
    {
        const core::rect r{-3, 5, 78, 58};
        for (const int channels : {1, 3, 4})
        {
            const core::buffer src = random_image(r, channels, 5);
            core::buffer out = core::buffer::copy_of(src.view());
            constexpr double AMOUNT = 6.0;
            core::blur::gaussian(out.view(), AMOUNT, AMOUNT);
            const auto total = static_cast<int>(std::lround(AMOUNT * 4.0 / 3.0));
            const core::buffer wide = boxes(src.view(), core::blur::split(total), true);
            const core::buffer want = boxes(wide.view(), core::blur::split(total), false);
            const double off = max_diff(out.view(), want.view());
            check(off < 1e-5, std::format("blur of {} channels is three box passes (off by {})", channels, off));
        }

        // colors alone, their alpha staying
        const core::buffer rgba = random_image(r, 4, 9);
        core::buffer all = core::buffer::copy_of(rgba.view());
        for (const double amount : {5.0, 60.0})
        {
            core::blur::gaussian(all.view(), amount, amount, core::blur::edge::reflect);
            core::buffer colors = core::buffer::copy_of(rgba.view());
            core::blur::gaussian(colors.view(), colors.view(), amount, amount, core::blur::edge::reflect, 3);
            double off = 0;
            bool kept = true;
            for (int y = r.y0; y < r.y1; ++y)
            {
                for (int x = r.x0; x < r.x1; ++x)
                {
                    kept = kept && colors.view().at(x, y)[3] == rgba.view().at(x, y)[3];
                    for (int c = 0; c < 3; ++c)
                    {
                        off = std::max(off, std::abs(static_cast<double>(colors.view().at(x, y)[c]) -
                                                     all.view().at(x, y)[c]));
                    }
                }
            }
            check(kept && off < 1e-5, std::format("blur of the colors by {} leaves alpha (off by {})", amount, off));
            all = core::buffer::copy_of(rgba.view());
        }
    }

    // wide blurs run on a coarser grid, which mustn't show
    static void wide_blurs()
    {
        constexpr int W = 900;
        constexpr int H = 260;
        core::buffer img(core::rect{0, 0, W, H}, 1);
        const int middle = W / 2;
        core::rows::each(img.view().bounds,
                         [&](int y) { std::fill(img.view().at(middle, y), img.view().at(W, y), 1.0f); });
        constexpr double AMOUNT = 90.0;
        core::blur::gaussian(img.view(), AMOUNT, 0.0, core::blur::edge::reflect);
        const double sigma = std::sqrt(core::blur::variance(AMOUNT));
        double off = 0;
        double bend = 0;
        const float* row = img.view().at(0, H / 2);
        for (int x = 1; x + 1 < W; ++x)
        {
            const double want = 0.5 * std::erfc((middle - x - 0.5) / (sigma * std::numbers::sqrt2));
            off = std::max(off, std::abs(row[x] - want));
            bend = std::max(bend, std::abs(static_cast<double>(row[x - 1]) - (2.0 * row[x]) + row[x + 1]));
        }
        check(off < 0.01, std::format("a wide blur of an edge is a gaussian's integral (off by {})", off));
        // the steepest a gaussian of this width can curve, with some room
        const double curve = 0.25 / (sigma * sigma);
        check(bend < curve * 1.5, std::format("a wide blur has no facets (bends {} of {})", bend, curve));
    }

    static void streaks()
    {
        const core::rect r{0, 0, 61, 47};
        const core::buffer src = random_image(r, 1, 3);
        constexpr int TOTAL = 11;
        const core::blur::radii reach = core::blur::split(TOTAL);
        for (const auto& [dx, dy] : std::array<std::array<int, 2>, 4>{{{1, 0}, {0, 1}, {1, 1}, {1, -1}}})
        {
            core::buffer out(r, 1);
            std::fill_n(out.view().data, 61 * 47, 0.25f);
            core::blur::streak(src.view(), out.view(), dx, dy, TOTAL, 2.0f);
            core::buffer from = core::buffer::copy_of(src.view());
            for (const int k_max : reach)
            {
                core::buffer to(r, 1);
                for (int y = 0; y < 47; ++y)
                {
                    for (int x = 0; x < 61; ++x)
                    {
                        double sum = 0;
                        for (int k = -k_max; k <= k_max; ++k)
                        {
                            const int sx = x + (k * dx);
                            const int sy = y + (k * dy);
                            sum += r.contains(sx, sy) ? *from.view().at(sx, sy) : 0.0f;
                        }
                        *to.view().at(x, y) = static_cast<float>(sum / ((2 * k_max) + 1));
                    }
                }
                from = std::move(to);
            }
            double off = 0;
            for (int y = 0; y < 47; ++y)
            {
                for (int x = 0; x < 61; ++x)
                {
                    off = std::max(off, std::abs(*out.view().at(x, y) - 0.25 - (2.0 * *from.view().at(x, y))));
                }
            }
            check(off < 1e-5, std::format("streak along ({}, {}) is three boxes (off by {})", dx, dy, off));
        }
    }

    static void resizes()
    {
        const core::rect r{4, -2, 4 + 102, -2 + 71};
        core::buffer ramp(r, 3);
        for (int y = r.y0; y < r.y1; ++y)
        {
            for (int x = r.x0; x < r.x1; ++x)
            {
                float* p = ramp.view().at(x, y);
                p[0] = 0.5f;
                p[1] = static_cast<float>(x) * 0.01f;
                p[2] = static_cast<float>(y) * 0.01f;
            }
        }
        const core::resize::axis ax(102, 17, false);
        const core::resize::axis ay(71, 71, false);
        check(ax.resizes() && !ay.resizes(), "an axis with a cell per pixel resizes nothing");
        const core::buffer small(core::rect{0, 0, 17, 71}, 3);
        core::resize::shrink(ramp.view(), r, small.view(), ax, ay);
        const core::buffer back(r, 3);
        core::resize::stretch(small.view(), back.view(), ax, ay, 3);
        check(max_diff(ramp.view(), back.view()) < 1e-5, "shrinking and stretching keeps a slope");
        bool refused = false;
        try
        {
            const core::resize::axis bad(100, 3, true);
        }
        catch (const std::invalid_argument&)
        {
            refused = true;
        }
        check(refused, "an axis needs four cells");
    }

    static void sampling()
    {
        const core::rect r{-5, 3, 18, 20};
        const core::buffer img = random_image(r, 4, 21);
        const core::image& v = img.view();
        double off = 0;
        double local = 0;
        for (const auto mode : {core::sample::wrap::none, core::sample::wrap::tile, core::sample::wrap::reflect})
        {
            for (int i = 0; i < 4000; ++i)
            {
                // most of them past the edges, some by several widths
                const double x = r.x0 - 60.0 + (i % 137) + 0.37;
                const double y = r.y0 - 55.0 + (i % 119) + 0.81;
                const auto want = core::sample::bilinear_any(v, x, y, mode);
                const auto near = core::sample::near_edge4(v, static_cast<float>(x - r.x0),
                                                           static_cast<float>(y - r.y0), mode);
                const auto fast = core::sample::bilinear4(v, x, y, mode);
                for (int c = 0; c < 4; ++c)
                {
                    off = std::max(off, std::abs(static_cast<double>(want[static_cast<std::size_t>(c)]) - fast[c]));
                    local = std::max(local, std::abs(static_cast<double>(want[static_cast<std::size_t>(c)]) - near[c]));
                }
            }
        }
        check(off < 1e-5 && local < 2e-5, std::format("samples past the edges wrap (off by {} and {})", off, local));

        constexpr int N = 40;
        std::array<float, static_cast<std::size_t>(N) * 4> row{};
        double shifted = 0;
        for (const double x : {-14.3, -5.0, -4.5, 0.25, 11.7, 40.0})
        {
            for (const double y : {1.9, 2.6, 3.5, 9.1, 19.4, 19.9, 25.0})
            {
                core::sample::shifted_row<4>(v, x, y, row.data(), N);
                for (int i = 0; i < N; ++i)
                {
                    const auto want = core::sample::bilinear_any(v, x + i, y, core::sample::wrap::none);
                    for (std::size_t c = 0; c < 4; ++c)
                    {
                        shifted = std::max(shifted, std::abs(static_cast<double>(want[c]) -
                                                             row[(static_cast<std::size_t>(i) * 4) + c]));
                    }
                }
            }
        }
        check(shifted < 1e-5, std::format("a shifted row is a row of samples (off by {})", shifted));

        double taps = 0;
        for (int n = 1; n <= 40; ++n)
        {
            std::array<float, 40> w{};
            for (int i = 0; i < n; ++i)
            {
                w[static_cast<std::size_t>(i)] = 0.01f * static_cast<float>(i + 1);
            }
            // starts inside and runs out through a corner
            const double dx = 0.61;
            const double dy = 0.47;
            const auto sum = core::sample::line_sum(v, 2.2, 8.4, dx, dy, n, w.data(), core::sample::wrap::reflect);
            std::array<double, 4> want{};
            for (int i = 0; i < n; ++i)
            {
                const auto p =
                    core::sample::bilinear_any(v, 2.2 + (dx * i), 8.4 + (dy * i), core::sample::wrap::reflect);
                for (std::size_t c = 0; c < 4; ++c)
                {
                    want[c] += p[c] * w[static_cast<std::size_t>(i)];
                }
            }
            for (int c = 0; c < 4; ++c)
            {
                taps = std::max(taps, std::abs(want[static_cast<std::size_t>(c)] - sum[c]));
            }
        }
        check(taps < 1e-4, std::format("a line of taps is a sum of samples (off by {})", taps));
    }

    static void convolutions()
    {
        const core::rect r{2, 1, 2 + 37, 1 + 29};
        const core::buffer img = random_image(r, 4, 8);
        const core::buffer kernel = random_image(core::rect{0, 0, 9, 7}, 1, 4);
        core::buffer out = core::buffer::copy_of(img.view());
        core::fft::convolve(out.view(), kernel.view(), core::fft::edge::transparent);
        double off = 0;
        for (int y = r.y0; y < r.y1; ++y)
        {
            for (int x = r.x0; x < r.x1; ++x)
            {
                for (int c = 0; c < 4; ++c)
                {
                    double want = 0;
                    for (int j = -3; j <= 3; ++j)
                    {
                        for (int i = -4; i <= 4; ++i)
                        {
                            want += r.contains(x - i, y - j)
                                        ? static_cast<double>(img.view().at(x - i, y - j)[c]) *
                                              *kernel.view().at(i + 4, j + 3)
                                        : 0.0;
                        }
                    }
                    off = std::max(off, std::abs(want - out.view().at(x, y)[c]));
                }
            }
        }
        check(off < 1e-4, std::format("convolution matches the direct sum (off by {})", off));
    }

    static void halftones()
    {
        check(core::halftone::bounce(0.0) == 0.0f && core::halftone::bounce(1.0) == 1.0f &&
                  std::abs(core::halftone::bounce(-1.25) - 0.75f) < 1e-6f &&
                  std::abs(core::halftone::bounce(6.5) - 0.5f) < 1e-6f,
              "bounce folds into 0..1");
    }

    static void rows()
    {
        core::buffer img(core::rect{0, 0, 10, 8}, 2);
        const auto refill = [&] { std::fill_n(img.view().data, 10 * 8 * 2, 7.0f); };
        refill();
        const core::rect in = core::rows::clear_outside(img.view(), core::rect{3, -2, 20, 5});
        bool right = in == core::rect{3, 0, 10, 5};
        for (int y = 0; y < 8; ++y)
        {
            for (int x = 0; x < 10; ++x)
            {
                right = right && img.view().at(x, y)[1] == (in.contains(x, y) ? 7.0f : 0.0f);
            }
        }
        check(right, "clear_outside clears just the outside");
        refill();
        const core::rect none = core::rows::clear_outside(img.view(), core::rect{30, 2, 40, 6});
        check(none.width() == 0 && none.height() == 0 && *std::max_element(img.view().data, img.view().data + 160) == 0,
              "clear_outside clears everything beside the area");
    }

    static void threads()
    {
        std::vector<std::atomic<int>> seen(1000);
        core::parallel::for_range(0, 1000, [&](int begin, int end) {
            for (int i = begin; i < end; ++i)
            {
                // a pass inside a pass
                core::parallel::for_range(0, 3, [&](int b, int e) { seen[static_cast<std::size_t>(i)] += e - b; });
            }
        });
        check(std::ranges::all_of(seen, [](const std::atomic<int>& n) { return n == 3; }),
              "every index runs once, nested passes included");

        std::string caught;
        try
        {
            core::parallel::for_range(0, 64, [](int begin, int) {
                if (begin >= 0)
                {
                    throw std::runtime_error("from a pass");
                }
            });
        }
        catch (const std::runtime_error& e)
        {
            caught = e.what();
        }
        check(caught == "from a pass", "an exception in a pass reaches the caller");

        // renders on several host threads, with the pool stopped now and then
        std::atomic<long long> total = 0;
        std::vector<std::thread> hosts;
        for (int t = 0; t < 4; ++t)
        {
            hosts.emplace_back([&total] {
                for (int i = 0; i < 200; ++i)
                {
                    core::parallel::for_range(0, 50, [&](int begin, int end) { total += end - begin; });
                }
            });
        }
        for (std::thread& h : hosts)
        {
            h.join();
        }
        check(total == 4LL * 200 * 50, "passes from several threads share the pool");
        core::parallel::shutdown();
        std::atomic<int> after = 0;
        core::parallel::for_range(0, 50, [&](int begin, int end) { after += end - begin; });
        check(after == 50, "the pool starts again after a shutdown");
    }

    static void storage()
    {
        constexpr std::size_t BIG = std::size_t{5} << 20U;
        const core::memory::reuse keep;
        const core::memory::block a = core::memory::acquire(BIG);
        core::memory::release(a);
        const core::memory::block b = core::memory::acquire(BIG);
        check(a.data == b.data && b.bytes >= BIG, "a freed block is handed out again during a render");
        const core::memory::block c = core::memory::acquire(BIG);
        check(c.data != b.data, "a block in use isn't handed out twice");
        core::memory::release(b);
        core::memory::release(c);
        const core::buffer zero(core::rect{0, 0, 1100, 700}, 2);
        check(std::all_of(zero.view().data, zero.view().data + (1100 * 700 * 2), [](float v) { return v == 0.0f; }),
              "a buffer is cleared even in a used block");
    }

    template <hosts::pixel_rows::order O, class Channel> static void pixel_rows(std::string_view what, float white)
    {
        constexpr int N = 256;
        std::vector<Channel> host(static_cast<std::size_t>(N) * 4);
        std::vector<Channel> back(host.size());
        std::vector<float> rgba(host.size());
        for (std::size_t i = 0; i < host.size(); ++i)
        {
            const float v = static_cast<float>((i * 7919U) % 256U) / 255.0f;
            host[i] = hosts::pixel_rows::to_channel<Channel>(v, white);
        }
        for (const bool premultiplied : {true, false})
        {
            hosts::pixel_rows::read<O>(host.data(), rgba.data(), N, 1.0f / white, premultiplied);
            hosts::pixel_rows::write<O>(rgba.data(), back.data(), N, white, premultiplied);
            double off = 0;
            for (std::size_t i = 0; i < host.size(); i += 4)
            {
                for (std::size_t c = 0; c < 4; ++c)
                {
                    // color without alpha is lost when it is stored multiplied
                    const bool known = premultiplied || host[i + static_cast<std::size_t>(O.a)] > Channel{0};
                    off = std::max(off, known ? std::abs(static_cast<double>(host[i + c]) - back[i + c]) : 0.0);
                }
            }
            check(off <= (white == 1.0f ? 1e-6 : 0.0),
                  std::format("{} pixels survive the way in and out (off by {})", what, off));
        }
        const std::array<float, 4> bright{3.0f, -1.0f, 1.5f, 1.5f};
        std::array<Channel, 4> out{};
        hosts::pixel_rows::write<O>(bright.data(), out.data(), 1, white, false);
        if (white != 1.0f)
        {
            check(out[static_cast<std::size_t>(O.r)] == static_cast<Channel>(white) &&
                      out[static_cast<std::size_t>(O.g)] == Channel{0} &&
                      out[static_cast<std::size_t>(O.b)] == static_cast<Channel>(white),
                  std::format("{} pixels clamp to their range", what));
        }
    }

    static void pixels()
    {
        using hosts::pixel_rows::ARGB;
        using hosts::pixel_rows::RGBA;
        pixel_rows<RGBA, std::uint8_t>("8-bit RGBA", 255.0f);
        pixel_rows<ARGB, std::uint8_t>("8-bit ARGB", 255.0f);
        pixel_rows<RGBA, std::uint16_t>("16-bit RGBA", 65535.0f);
        pixel_rows<ARGB, std::uint16_t>("15-bit ARGB", 32768.0f);
        pixel_rows<RGBA, float>("float RGBA", 1.0f);
        pixel_rows<ARGB, float>("float ARGB", 1.0f);
    }
} // namespace functional_fx_suite::tests::core_test

int main()
{
    functional_fx_suite::tests::core_test::math();
    functional_fx_suite::tests::core_test::noise_rows();
    functional_fx_suite::tests::core_test::blurs();
    functional_fx_suite::tests::core_test::wide_blurs();
    functional_fx_suite::tests::core_test::streaks();
    functional_fx_suite::tests::core_test::resizes();
    functional_fx_suite::tests::core_test::sampling();
    functional_fx_suite::tests::core_test::convolutions();
    functional_fx_suite::tests::core_test::halftones();
    functional_fx_suite::tests::core_test::rows();
    functional_fx_suite::tests::core_test::threads();
    functional_fx_suite::tests::core_test::storage();
    functional_fx_suite::tests::core_test::pixels();
    return functional_fx_suite::tests::finish("core ");
}
